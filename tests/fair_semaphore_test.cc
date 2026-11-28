// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// The fair semaphore that caps open and active archives.

#include "src/platform/fair_semaphore.h"

#include <atomic>
#include <thread>
#include <vector>

#include "gtest/gtest.h"

namespace fbme::internal {
namespace {

TEST(FairSemaphoreTest, MultiSlotAcquireNeverExceedsTheCount) {
  FairSemaphore s(8);
  std::atomic<int> held{0};
  std::atomic<int> worst{0};
  std::vector<std::thread> threads;
  threads.reserve(16);
  for (int t = 0; t < 16; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 200; ++i) {
        const int n = 1 + (t + i) % 8;
        SemaphoreSlot slot(s, n);
        const int now = held.fetch_add(n) + n;
        int w = worst.load();
        while (now > w && !worst.compare_exchange_weak(w, now)) {
        }
        held.fetch_sub(n);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  EXPECT_LE(worst.load(), 8);
  EXPECT_LE(s.peak(), 8);
  EXPECT_EQ(s.in_use(), 0);
}

TEST(FairSemaphoreTest, TryAcquireRespectsWaiters) {
  FairSemaphore s(2);
  s.Acquire(2);
  EXPECT_FALSE(s.TryAcquire());
  s.Release(2);
  EXPECT_TRUE(s.TryAcquire());
  s.Release();
}

}  // namespace
}  // namespace fbme::internal
