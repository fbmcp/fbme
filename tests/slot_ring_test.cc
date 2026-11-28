// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/core/slot_ring.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#include "gtest/gtest.h"

namespace fbme::internal {
namespace {

TEST(SlotRingTest, SlotsAreAlignedWithSlack) {
  Result<Arena> arena = Arena::Create(16 << 20);
  ASSERT_TRUE(arena.ok());
  SlotRing ring;
  ASSERT_TRUE(ring.Init(*arena, 3, 1000).ok());
  for (int i = 0; i < ring.count(); ++i) {
    SlotRing::Slot& s = ring.slot(i);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(s.data) % kCacheLine, 0u);
    EXPECT_EQ(s.capacity, 1024u);
    // The slack before and after each slot is writable.
    std::memset(s.data - kBufferSlack, 0xEE, s.capacity + 2 * kBufferSlack);
  }
}

TEST(SlotRingTest, RotatesInOrderAndBlocksWhenFull) {
  Result<Arena> arena = Arena::Create(1 << 20);
  ASSERT_TRUE(arena.ok());
  SlotRing ring;
  ASSERT_TRUE(ring.Init(*arena, 3, 4096).ok());
  SlotRing::Slot* a = ring.TryAcquire();
  ring.Submit(a);
  SlotRing::Slot* b = ring.TryAcquire();
  ring.Submit(b);
  SlotRing::Slot* c = ring.TryAcquire();
  ASSERT_NE(c, nullptr);
  EXPECT_EQ(a->index, 0u);
  EXPECT_EQ(b->index, 1u);
  EXPECT_EQ(c->index, 2u);
  ring.Submit(c);
  EXPECT_EQ(ring.TryAcquire(), nullptr);  // All slots handed off.

  // Help instead of wait: the producer claims the oldest slot itself.
  SlotRing::Slot* oldest = ring.ClaimOldest();
  EXPECT_EQ(oldest, a);
  EXPECT_FALSE(SlotRing::TryClaim(a));  // Already claimed.
  SlotRing::Release(oldest);
  EXPECT_EQ(ring.TryAcquire(), a);
}

TEST(SlotRingTest, RejectsBadArguments) {
  Result<Arena> arena = Arena::Create(1 << 20);
  ASSERT_TRUE(arena.ok());
  SlotRing ring;
  EXPECT_FALSE(ring.Init(*arena, 0, 100).ok());
  EXPECT_FALSE(ring.Init(*arena, SlotRing::kMaxSlots + 1, 100).ok());
  EXPECT_FALSE(ring.Init(*arena, 2, 0).ok());
}

// A producer fills slots with a running counter; a consumer thread checks
// the bytes. Any reuse of a slot before it is released would break the
// sequence. Run under TSan to check the memory ordering.
TEST(SlotRingTest, ProducerAndConsumerThreads) {
  Result<Arena> arena = Arena::Create(4 << 20);
  ASSERT_TRUE(arena.ok());
  SlotRing ring;
  ASSERT_TRUE(ring.Init(*arena, 3, 64 << 10).ok());
  constexpr int kChunks = 2000;
  std::atomic<bool> failed{false};
  std::atomic<int> consumed{0};

  std::thread consumer([&] {
    uint32_t expected = 0;
    int i = 0;
    while (consumed.load() < kChunks) {
      SlotRing::Slot* s = &ring.slot(i);
      if (!SlotRing::TryClaim(s)) {
        std::this_thread::yield();
        continue;
      }
      uint32_t value;
      for (size_t off = 0; off + 4 <= s->size; off += 4) {
        std::memcpy(&value, s->data + off, 4);
        if (value != expected++) failed = true;
      }
      SlotRing::Release(s);
      consumed.fetch_add(1);
      i = (i + 1) % ring.count();
    }
  });

  uint32_t counter = 0;
  for (int chunk = 0; chunk < kChunks; ++chunk) {
    SlotRing::Slot* s;
    while ((s = ring.TryAcquire()) == nullptr) std::this_thread::yield();
    const size_t words = 1 + static_cast<size_t>(chunk % 1000);
    for (size_t w = 0; w < words; ++w, ++counter) {
      std::memcpy(s->data + 4 * w, &counter, 4);
    }
    s->size = 4 * words;
    ring.Submit(s);
  }
  consumer.join();
  EXPECT_FALSE(failed.load());
}

}  // namespace
}  // namespace fbme::internal
