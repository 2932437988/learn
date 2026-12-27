// W08-D2 发布端自检：把打卡表 D2 三条任务变成可证伪判据
// 判据：RESULT: alloc_ok=1 recycle_ok=1 backpressure_ok=1 nonblock_ok=1 relocate_ok=1 exit=0
// 编译运行（Ubuntu 22.04）：
//   g++ -std=c++17 -O2 -Wall -Wextra publisher_check.cpp -o publisher_check -lrt
#include "publisher.hpp"

#include <sys/wait.h>
#include <time.h>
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
static std::uint64_t now_ns() {
  struct timespec ts{};
  ::clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<std::uint64_t>(ts.tv_sec) * 1000000000ull + ts.tv_nsec;
}

int main() {
  char buf[kMaxPayload];

  // ---------- 任务①：分配 slot、写入载荷、发布 handle ----------
  int alloc_ok = 1;
  int relocate_ok = 0;
  {
    const char* name = "/w08d2_alloc";
    Publisher pub;
    if (!pub.create(name)) return 1;
    pub.set_subscriber_count(0);
    const std::uint64_t sizes[] = {1, 7, 8, 9, 13, 64, 255, 1023, kMaxPayload};
    std::uint64_t seq = 0;
    for (std::uint64_t sz : sizes) {
      fill_pattern(buf, sz, seq);
      const std::uint64_t h = pub.publish(buf, sz);
      const std::uint64_t expect = pub.layout().slots_offset + (seq % kSlotCount) * sizeof(Slot);
      Slot* s = pub.slot_of_handle(h);
      const char* payload = reinterpret_cast<const char*>(pub.base()) + s->payload_offset;
      if (h != expect ||
          __atomic_load_n(&s->state, __ATOMIC_ACQUIRE) !=
              static_cast<std::uint32_t>(SlotState::kPublished) ||
          s->seq != seq || s->payload_size != sz ||
          s->alloc_size != align_up(sz, kAlign) ||
          (s->payload_offset % kAlign) != 0 ||
          !check_pattern(payload, sz, seq)) {
        alloc_ok = 0;
        break;
      }
      ++seq;
    }
    if (pub.header()->publish_seq != seq) alloc_ok = 0;

    // 子进程映射不同基址，仅凭 first_handle（偏移）还原最新一条 payload
    std::fflush(stdout);
    const pid_t pid = ::fork();
    if (pid < 0) { std::perror("fork"); return 1; }
    if (pid == 0) {
      Publisher sub;
      if (!sub.attach(name)) _exit(2);
      const std::uint64_t h = __atomic_load_n(&sub.header()->first_handle, __ATOMIC_ACQUIRE);
      Slot* s = sub.slot_of_handle(h);
      const char* payload = reinterpret_cast<const char*>(sub.base()) + s->payload_offset;
      const std::uint64_t last = seq - 1;
      const bool ok = (h == pub.layout().slots_offset + (last % kSlotCount) * sizeof(Slot)) &&
                      (s->seq == last) &&
                      check_pattern(payload, s->payload_size, last);
      std::printf("child: relocate_ok=%d seq=%llu payload_size=%llu\n",
                  ok ? 1 : 0, static_cast<unsigned long long>(s->seq),
                  static_cast<unsigned long long>(s->payload_size));
      std::fflush(stdout);
      _exit(ok ? 0 : 3);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    relocate_ok = (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 1 : 0;
  }

  // ---------- 任务②：超容量回收最旧 + 数据区环形回绕 ----------
  int recycle_ok = 1;
  {
    Publisher pub;
    if (!pub.create("/w08d2_recycle")) return 1;
    pub.set_subscriber_count(0);  // 无订阅者 → 最旧 refs 恒为 0，可回收
    const std::uint64_t total = 400;             // 400 * 4000 = 1.6 MiB > 1 MiB，必回绕
    const std::uint64_t sz = 4000;
    for (std::uint64_t seq = 0; seq < total; ++seq) {
      fill_pattern(buf, sz, seq);
      if (pub.publish(buf, sz) == kInvalidHandle) { recycle_ok = 0; break; }
    }
    const std::uint64_t expect_reclaim = total - kSlotCount;
    if (pub.header()->publish_seq != total ||
        pub.header()->reclaim_seq != expect_reclaim) recycle_ok = 0;
    // 被回收的旧槽已 kFree；仍存活的 kSlotCount 条内容完好、序号连续
    for (std::uint64_t live_seq = expect_reclaim; live_seq < total; ++live_seq) {
      Slot* s = pub.slot_at(live_seq % kSlotCount);
      if (s->seq != live_seq ||
          __atomic_load_n(&s->state, __ATOMIC_ACQUIRE) !=
              static_cast<std::uint32_t>(SlotState::kPublished) ||
          !check_pattern(reinterpret_cast<const char*>(pub.base()) + s->payload_offset,
                         s->payload_size, live_seq)) {
        recycle_ok = 0;
        break;
      }
    }
    // 所有存活 payload 偏移落在数据区内且 8 对齐
    for (std::uint64_t live_seq = expect_reclaim; live_seq < total; ++live_seq) {
      Slot* s = pub.slot_at(live_seq % kSlotCount);
      if (s->payload_offset < pub.layout().data_offset ||
          s->payload_offset + s->alloc_size > pub.layout().data_offset + kDataCapacity ||
          (s->payload_offset % kAlign) != 0) {
        recycle_ok = 0;
        break;
      }
    }
  }

  // ---------- 任务③：有界队列 + 满且被引用立即背压（不阻塞） ----------
  int backpressure_ok = 1;
  int nonblock_ok = 1;
  {
    Publisher pub;
    if (!pub.create("/w08d2_backpressure")) return 1;
    pub.set_subscriber_count(1);  // 模拟 1 个存活但迟迟不归还的订阅者
    for (std::uint64_t seq = 0; seq < kSlotCount; ++seq) {
      fill_pattern(buf, 64, seq);
      if (pub.publish(buf, 64) == kInvalidHandle) { backpressure_ok = 0; break; }
    }
    const std::uint64_t seq_before = pub.header()->publish_seq;
    const std::uint64_t t0 = now_ns();
    fill_pattern(buf, 64, 999);
    const std::uint64_t rejected = pub.publish(buf, 64);  // 最旧 refs=1 → 必须立即拒绝
    const std::uint64_t elapsed_ns = now_ns() - t0;
    if (rejected != kInvalidHandle || pub.header()->publish_seq != seq_before) {
      backpressure_ok = 0;
    }
    // 1 ms 宽松阈值：只证明「没有 sleep / 等锁」，不卡硬件抖动
    if (elapsed_ns >= 1000000ull) nonblock_ok = 0;

    // 模拟该订阅者归还最旧一条，随后发布应成功并推进 reclaim_seq
    const std::uint64_t oldest = pub.layout().slots_offset;  // seq=0 落在槽 0
    pub.simulate_release(oldest);
    fill_pattern(buf, 64, 1000);
    const std::uint64_t ok_handle = pub.publish(buf, 64);
    if (ok_handle == kInvalidHandle || pub.header()->reclaim_seq != 1 ||
        pub.header()->publish_seq != seq_before + 1) backpressure_ok = 0;
    std::printf("backpressure: rejected=%llu elapsed_ns=%llu recovered=%d\n",
                static_cast<unsigned long long>(rejected),
                static_cast<unsigned long long>(elapsed_ns),
                ok_handle != kInvalidHandle ? 1 : 0);
  }

  const int all_ok = alloc_ok && recycle_ok && backpressure_ok && nonblock_ok && relocate_ok;
  std::printf("RESULT: alloc_ok=%d recycle_ok=%d backpressure_ok=%d nonblock_ok=%d relocate_ok=%d exit=%d\n",
              alloc_ok, recycle_ok, backpressure_ok, nonblock_ok, relocate_ok, all_ok ? 0 : 1);
  return all_ok ? 0 : 1;
}