// W08-D5 gtest 单元测试：覆盖「分配 / 释放 / 超时 / 回收」四类，对齐打卡表 D5 任务①
// 编译运行（Ubuntu 22.04，需先装 libgtest-dev，见教程 §4.1）：
//   cd ~/yyx/W08-D5 && g++ -std=c++17 -O2 -Wall -Wextra w08_tests.cpp -o w08_tests -lgtest -lgtest_main -pthread -lrt
//   ./w08_tests
#include "publisher.hpp"
#include "subscriber.hpp"

#include <gtest/gtest.h>

#include <cstdio>
#include <cstring>
#include <string>

namespace {

void fill_pattern(char* p, std::uint64_t n, std::uint64_t tag) {
  for (std::uint64_t i = 0; i < n; ++i) {
    p[i] = static_cast<char>((tag * 131 + i * 17 + 7) & 0x7f);
  }
}
bool check_pattern(const char* p, std::uint64_t n, std::uint64_t tag) {
  for (std::uint64_t i = 0; i < n; ++i) {
    if (p[i] != static_cast<char>((tag * 131 + i * 17 + 7) & 0x7f)) return false;
  }
  return true;
}
std::uint64_t payload_size_of(std::uint64_t seq) { return 1 + (seq * 37) % kMaxPayload; }
std::uint64_t elapsed_ms(std::uint64_t t0) { return w08::now_ms() - t0; }

// ---------- ① 分配 ----------
TEST(W08Alloc, BasicAndAlignment) {
  Publisher pub;
  ASSERT_TRUE(pub.create("/w08d5_alloc"));
  char buf[kMaxPayload];
  for (std::uint64_t seq = 0; seq < 12; ++seq) {
    const std::uint64_t sz = payload_size_of(seq);
    fill_pattern(buf, sz, seq);
    const std::uint64_t h = pub.publish(buf, sz);
    ASSERT_NE(h, kInvalidHandle) << "seq=" << seq;
    Slot* s = pub.slot_at(seq % kSlotCount);
    EXPECT_EQ(s->seq, seq);
    EXPECT_EQ(s->payload_size, sz);
    EXPECT_EQ(s->alloc_size, align_up(sz, kAlign));
    EXPECT_EQ(s->payload_offset % kAlign, 0u);
    EXPECT_GE(s->payload_offset, pub.layout().data_offset);
    EXPECT_LE(s->payload_offset + s->alloc_size,
              pub.layout().data_offset + kDataCapacity);
    EXPECT_TRUE(check_pattern(static_cast<const char*>(pub.base()) + s->payload_offset,
                              sz, seq));
  }
  EXPECT_EQ(__atomic_load_n(&pub.header()->publish_seq, __ATOMIC_ACQUIRE), 12u);
}

TEST(W08Alloc, RejectsInvalidArgs) {
  Publisher pub;
  ASSERT_TRUE(pub.create("/w08d5_alloc_bad"));
  char buf[kMaxPayload + 1];
  std::memset(buf, 0, sizeof(buf));
  EXPECT_EQ(pub.publish(nullptr, 16), kInvalidHandle);
  EXPECT_EQ(pub.publish(buf, 0), kInvalidHandle);
  EXPECT_EQ(pub.publish(buf, kMaxPayload + 1), kInvalidHandle);
  EXPECT_EQ(__atomic_load_n(&pub.header()->publish_seq, __ATOMIC_ACQUIRE), 0u);
}

// ---------- ② 释放 ----------
TEST(W08Release, ClearsRefsAndHolderMask) {
  Publisher pub;
  ASSERT_TRUE(pub.create("/w08d5_release"));
  pub.set_subscriber_count(1);
  char buf[128];
  fill_pattern(buf, sizeof(buf), 7);
  const std::uint64_t h = pub.publish(buf, sizeof(buf));
  ASSERT_NE(h, kInvalidHandle);
  Slot* s = pub.slot_at(0);
  EXPECT_EQ(__atomic_load_n(&s->refs, __ATOMIC_ACQUIRE), 1u);

  Subscriber sub;
  ASSERT_TRUE(sub.attach("/w08d5_release"));
  const void* data = nullptr;
  std::uint64_t sz = 0;
  ASSERT_TRUE(sub.take(h, &data, &sz));
  EXPECT_EQ(sz, sizeof(buf));
  EXPECT_EQ(data, static_cast<const void*>(static_cast<const char*>(sub.base()) +
                                          s->payload_offset));  // 零拷贝：相对本进程映射基址
  EXPECT_TRUE(check_pattern(static_cast<const char*>(data), sz, 7));
  EXPECT_EQ(__atomic_load_n(&s->holders_mask, __ATOMIC_ACQUIRE), 1u << sub.sub_index());
  EXPECT_EQ(__atomic_load_n(&s->refs, __ATOMIC_ACQUIRE), 1u);  // take 不增 refs

  sub.release(h);
  EXPECT_EQ(__atomic_load_n(&s->holders_mask, __ATOMIC_ACQUIRE), 0u);
  EXPECT_EQ(__atomic_load_n(&s->refs, __ATOMIC_ACQUIRE), 0u);
  sub.commit_read();
}

// ---------- ③ 超时 ----------
TEST(W08Timeout, AttachWaitReturnsFalseOnMissingSegment) {
  Subscriber sub;
  const std::uint64_t t0 = w08::now_ms();
  EXPECT_FALSE(sub.attach_wait("/w08d5_no_such_segment", 60));
  EXPECT_GE(elapsed_ms(t0), 55u) << "attach_wait must wait near timeout_ms";
}

TEST(W08Timeout, AttachWaitSucceedsWhenSegmentAppearsLater) {
  const char* name = "/w08d5_late_seg";
  Publisher pub;
  const std::uint64_t t0 = w08::now_ms();
  struct timespec ts{0, 80000000};  // 80 ms 后建段
  ::nanosleep(&ts, nullptr);
  ASSERT_TRUE(pub.create(name));
  Subscriber sub;
  EXPECT_TRUE(sub.attach_wait(name, 1000));
  EXPECT_LE(elapsed_ms(t0), 500u);
}

TEST(W08Timeout, TakeRetriesTwiceThenFailsOnFreeSlot) {
  Publisher pub;
  ASSERT_TRUE(pub.create("/w08d5_take_free"));
  Subscriber sub;
  ASSERT_TRUE(sub.attach("/w08d5_take_free"));
  const std::uint64_t h = handle_of_index(0, pub.layout().slots_offset);
  const void* data = nullptr;
  std::uint64_t sz = 0;
  EXPECT_FALSE(sub.take(h, &data, &sz));  // 槽未发布，2 次重试后拒绝
}

// ---------- ④ 回收 ----------
TEST(W08Reclaim, ReclaimsOldestWhenUnreferenced) {
  Publisher pub;
  ASSERT_TRUE(pub.create("/w08d5_reclaim"));
  pub.set_subscriber_count(0);  // 无订阅者，回收最旧不背压
  char buf[kMaxPayload];
  const std::uint64_t total = kSlotCount + 50;  // 必然回绕并多次回收
  for (std::uint64_t seq = 0; seq < total; ++seq) {
    const std::uint64_t sz = payload_size_of(seq);
    fill_pattern(buf, sz, seq);
    ASSERT_NE(pub.publish(buf, sz), kInvalidHandle) << "seq=" << seq;
  }
  EXPECT_EQ(__atomic_load_n(&pub.header()->publish_seq, __ATOMIC_ACQUIRE), total);
  EXPECT_EQ(__atomic_load_n(&pub.header()->reclaim_seq, __ATOMIC_ACQUIRE), total - kSlotCount);
  // 存活 kSlotCount 条内容完好、序号连续、8 对齐且不越界
  // 注意：环形槽按 idx = seq % kSlotCount 回绕，不能按物理下标推 live_seq
  const std::uint64_t rec = __atomic_load_n(&pub.header()->reclaim_seq, __ATOMIC_ACQUIRE);
  for (std::uint64_t live_seq = rec; live_seq < total; ++live_seq) {
    Slot* s = pub.slot_at(live_seq % kSlotCount);
    EXPECT_EQ(s->seq, live_seq);
    EXPECT_EQ(s->payload_offset % kAlign, 0u);
    EXPECT_LE(s->payload_offset + s->alloc_size,
              pub.layout().data_offset + kDataCapacity);
    EXPECT_TRUE(check_pattern(static_cast<const char*>(pub.base()) + s->payload_offset,
                              s->payload_size, live_seq));
  }
}

TEST(W08Reclaim, BackpressureWhenOldestHeldThenRecovers) {
  Publisher pub;
  ASSERT_TRUE(pub.create("/w08d5_backpressure"));
  pub.set_subscriber_count(1);
  char buf[256];
  fill_pattern(buf, sizeof(buf), 3);
  const std::uint64_t first = pub.publish(buf, sizeof(buf));
  ASSERT_NE(first, kInvalidHandle);

  Subscriber sub;
  ASSERT_TRUE(sub.attach("/w08d5_backpressure"));
  const void* data = nullptr;
  std::uint64_t sz = 0;
  ASSERT_TRUE(sub.take(first, &data, &sz));  // 持住第 0 条不释放

  for (std::uint64_t seq = 1; seq < kSlotCount; ++seq) {
    fill_pattern(buf, sizeof(buf), seq);
    ASSERT_NE(pub.publish(buf, sizeof(buf)), kInvalidHandle) << "seq=" << seq;
  }
  const std::uint64_t t0 = w08::now_ms();
  EXPECT_EQ(pub.publish(buf, sizeof(buf)), kInvalidHandle);  // 第 65 条背压立即拒绝
  EXPECT_LT(elapsed_ms(t0), 5u) << "backpressure must not block";

  sub.release(first);
  EXPECT_EQ(__atomic_load_n(&pub.slot_at(0)->refs, __ATOMIC_ACQUIRE), 0u);
  EXPECT_NE(pub.publish(buf, sizeof(buf)), kInvalidHandle);  // 归还后恢复
}

}  // namespace
