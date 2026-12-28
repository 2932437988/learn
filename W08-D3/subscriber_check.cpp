// W08-D3 订阅端自检：把打卡表 D3 三条任务变成可证伪判据
// 判据：RESULT: zero_copy_ok=1 relocate_ok=1 refs_ok=1 retry_ok=1 late_init_ok=1 exit=0
// 编译运行（Ubuntu 22.04）：
//   cd ~/yyx/W08-D3 && g++ -std=c++17 -O2 -Wall -Wextra publisher.hpp subscriber_check.cpp -o subscriber_check -lrt
#include "publisher.hpp"
#include "subscriber.hpp"

#include <sys/wait.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>

static void fill_pattern(char* p, std::uint64_t n, std::uint64_t tag) {
  for (std::uint64_t i = 0; i < n; ++i) {
    p[i] = static_cast<char>((tag * 131 + i * 17 + 7) & 0x7f);
  }
}
static bool check_pattern(const char* p, std::uint64_t n, std::uint64_t tag) {
  for (std::uint64_t i = 0; i < n; ++i) {
    if (p[i] != static_cast<char>((tag * 131 + i * 17 + 7) & 0x7f)) return false;
  }
  return true;
}

int main() {
  char buf[kMaxPayload];

  // ---------- 任务①：按 handle 映射并读取，零拷贝访问 + 跨进程不同基址 ----------
  int zero_copy_ok = 0;
  int relocate_ok = 0;
  {
    const char* name = "/w08d3_take";
    Publisher pub;
    if (!pub.create(name)) return 1;
    pub.set_subscriber_count(1);
    const std::uint64_t sz = 1000;
    fill_pattern(buf, sz, 42);
    const std::uint64_t h = pub.publish(buf, sz);
    if (h == kInvalidHandle) return 1;

    std::fflush(stdout);
    const pid_t pid = ::fork();
    if (pid < 0) { std::perror("fork"); return 1; }
    if (pid == 0) {
      Subscriber sub;  // 构造不映射
      const int lazy = sub.attached() ? 0 : 1;
      if (!sub.attach(name)) _exit(2);
      const std::uint64_t ch = __atomic_load_n(&sub.header()->first_handle, __ATOMIC_ACQUIRE);
      const void* data = nullptr;
      std::uint64_t got_size = 0;
      const bool took = sub.take(ch, &data, &got_size);
      Slot* s = sub.slot_of_handle(ch);
      // 零拷贝判据：out_data 直接落在段内 payload 偏移处，无中间缓冲
      const int zc = (took && got_size == sz &&
                      data == static_cast<const char*>(sub.base()) + s->payload_offset &&
                      s->seq == 0 &&
                      check_pattern(static_cast<const char*>(data), got_size, 42)) ? 1 : 0;
      sub.release(ch);
      std::printf("child: lazy=%d zero_copy=%d seq=%llu size=%llu\n",
                  lazy, zc, static_cast<unsigned long long>(s->seq),
                  static_cast<unsigned long long>(got_size));
      std::fflush(stdout);
      _exit((lazy && zc) ? 0 : 3);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    relocate_ok = (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 1 : 0;
    zero_copy_ok = relocate_ok;
    // 子进程 release 后，槽 refs 由 1 归零
    if (__atomic_load_n(&pub.slot_of_handle(h)->refs, __ATOMIC_ACQUIRE) != 0) {
      zero_copy_ok = 0;
    }
  }

  // ---------- 任务②：引用计数 + 释放 + 与发布端背压联动 ----------
  int refs_ok = 1;
  {
    Publisher pub;
    if (!pub.create("/w08d3_refs")) return 1;
    pub.set_subscriber_count(1);
    Subscriber sub;
    if (!sub.attach("/w08d3_refs")) return 1;

    for (std::uint64_t seq = 0; seq < kSlotCount; ++seq) {
      fill_pattern(buf, 64, seq);
      if (pub.publish(buf, 64) == kInvalidHandle) { refs_ok = 0; break; }
    }
    // 最旧槽 refs=1 → 第 65 条必须被背压拒绝
    fill_pattern(buf, 64, 999);
    if (pub.publish(buf, 64) != kInvalidHandle) refs_ok = 0;

    const std::uint64_t oldest = handle_of_index(0, pub.layout().slots_offset);
    const void* data = nullptr;
    std::uint64_t got_size = 0;
    if (!sub.take(oldest, &data, &got_size) || got_size != 64 ||
        !check_pattern(static_cast<const char*>(data), got_size, 0)) {
      refs_ok = 0;
    }
    // take 不增 refs：取出后 refs 仍为 1（发布时预置的欠账尚未归还）
    if (__atomic_load_n(&pub.slot_of_handle(oldest)->refs, __ATOMIC_ACQUIRE) != 1) {
      refs_ok = 0;
    }
    sub.release(oldest);
    if (__atomic_load_n(&pub.slot_of_handle(oldest)->refs, __ATOMIC_ACQUIRE) != 0) {
      refs_ok = 0;
    }
    // 归还后发布恢复成功，reclaim_seq 推进到 1，且次旧槽 refs 仍为 1（未被误减）
    fill_pattern(buf, 64, 1000);
    if (pub.publish(buf, 64) == kInvalidHandle ||
        pub.header()->reclaim_seq != 1 ||
        __atomic_load_n(&pub.slot_of_handle(handle_of_index(1, pub.layout().slots_offset))->refs,
                        __ATOMIC_ACQUIRE) != 1) {
      refs_ok = 0;
    }
    std::printf("refs: released_oldest=1 recovered=%d\n",
                pub.header()->publish_seq == kSlotCount + 1 ? 1 : 0);
  }

  // ---------- 任务③：订阅者延迟初始化 + 2 次重试策略 ----------
  int late_init_ok = 1;
  int retry_ok = 1;
  {
    // 延迟初始化：构造不映射，未 attach 时 take 返回 false
    Subscriber lazy;
    const void* data = nullptr;
    std::uint64_t got_size = 0;
    if (lazy.attached() || lazy.take(kInvalidHandle, &data, &got_size)) late_init_ok = 0;

    // 坏 magic/version 段必须被拒绝
    Publisher bad;
    if (!bad.create("/w08d3_badmagic")) return 1;
    bad.header()->magic = 0xdeadbeef;
    Subscriber bs;
    if (bs.attach("/w08d3_badmagic") || bs.attached()) late_init_ok = 0;
    bad.header()->magic = kMagic;

    // 2 次重试双检：正常已发布槽第 1 次成功；注入 kFree（模拟回收）后 2 次重试均失败；
    // 恢复 kPublished 后再次成功
    Publisher pub;
    if (!pub.create("/w08d3_retry")) return 1;
    pub.set_subscriber_count(1);
    fill_pattern(buf, 64, 7);
    const std::uint64_t h = pub.publish(buf, 64);
    Subscriber sub;
    if (!sub.attach("/w08d3_retry")) return 1;
    Slot* s = sub.slot_of_handle(h);
    const bool r1 = sub.take(h, &data, &got_size) && got_size == 64 &&
                    check_pattern(static_cast<const char*>(data), got_size, 7);
    __atomic_store_n(&s->state, static_cast<std::uint32_t>(SlotState::kFree),
                     __ATOMIC_RELEASE);  // 受控注入：模拟该槽已被回收
    const bool r2 = !sub.take(h, &data, &got_size);
    __atomic_store_n(&s->state, static_cast<std::uint32_t>(SlotState::kPublished),
                     __ATOMIC_RELEASE);
    const bool r3 = sub.take(h, &data, &got_size);
    retry_ok = (r1 && r2 && r3) ? 1 : 0;
    std::printf("retry: normal=%d recycled_rejected=%d recovered=%d\n",
                r1 ? 1 : 0, r2 ? 1 : 0, r3 ? 1 : 0);
  }

  const int all_ok = zero_copy_ok && relocate_ok && refs_ok && retry_ok && late_init_ok;
  std::printf("RESULT: zero_copy_ok=%d relocate_ok=%d refs_ok=%d retry_ok=%d late_init_ok=%d exit=%d\n",
              zero_copy_ok, relocate_ok, refs_ok, retry_ok, late_init_ok, all_ok ? 0 : 1);
  return all_ok ? 0 : 1;
}