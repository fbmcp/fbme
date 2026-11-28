// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/platform/thread_pool.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <numeric>
#include <set>
#include <thread>
#include <vector>

#include "gtest/gtest.h"

#include "src/platform/cpu.h"

#if !defined(_WIN32)
#include <sys/resource.h>
#endif

namespace fbme::internal {
namespace {

TEST(ThreadPoolTest, RunsEveryJobExactlyOnce) {
  ThreadPool pool(4);
  EXPECT_EQ(pool.parallelism(), 4);
  std::vector<std::atomic<int>> hits(10000);
  pool.ParallelFor(hits.size(), [&](size_t i) { hits[i].fetch_add(1); });
  for (auto& h : hits) EXPECT_EQ(h.load(), 1);
}

TEST(ThreadPoolTest, ParallelismOneRunsOnCaller) {
  ThreadPool pool(1);
  EXPECT_EQ(pool.parallelism(), 1);
  const auto caller = std::this_thread::get_id();
  bool all_on_caller = true;
  pool.ParallelFor(100, [&](size_t) {
    if (std::this_thread::get_id() != caller) all_on_caller = false;
  });
  EXPECT_TRUE(all_on_caller);
}

TEST(ThreadPoolTest, ClampsToHardMaximum) {
  ThreadPool pool(100);
  EXPECT_EQ(pool.parallelism(), 16);
  ThreadPool tiny(-3);
  EXPECT_EQ(tiny.parallelism(), 1);
}

TEST(ThreadPoolTest, UsesWorkerThreads) {
  ThreadPool pool(4);
  std::mutex mu;
  std::set<int> indices;
  pool.ParallelFor(2000, [&](size_t) {
    std::this_thread::sleep_for(std::chrono::microseconds(50));
    std::lock_guard<std::mutex> lock(mu);
    indices.insert(ThreadPool::CurrentWorkerIndex());
  });
  EXPECT_GT(indices.size(), 1u);
  for (int i : indices) {
    EXPECT_GE(i, 0);
    EXPECT_LT(i, 4);
  }
}

// Many client threads share one pool, as they share one Context.
TEST(ThreadPoolTest, ConcurrentCallersShareThePool) {
  ThreadPool pool(4);
  constexpr int kCallers = 16;
  std::vector<uint64_t> sums(kCallers, 0);
  std::vector<std::thread> callers;
  callers.reserve(kCallers);
  for (int c = 0; c < kCallers; ++c) {
    callers.emplace_back([&, c] {
      for (int round = 0; round < 50; ++round) {
        std::atomic<uint64_t> sum{0};
        pool.ParallelFor(1000, [&](size_t i) { sum.fetch_add(i); });
        sums[c] += sum.load();
      }
    });
  }
  for (auto& t : callers) t.join();
  for (uint64_t s : sums) EXPECT_EQ(s, 50u * 999u * 1000u / 2u);
}

TEST(ThreadPoolTest, NestedParallelForDoesNotDeadlock) {
  ThreadPool pool(4);
  std::atomic<int> total{0};
  pool.ParallelFor(8, [&](size_t) {
    pool.ParallelFor(100, [&](size_t) { total.fetch_add(1); });
  });
  EXPECT_EQ(total.load(), 800);
}

TEST(ThreadPoolTest, ManyTinyBatches) {
  ThreadPool pool(8);
  std::atomic<int> total{0};
  for (int i = 0; i < 20000; ++i) {
    pool.ParallelFor(3, [&](size_t) { total.fetch_add(1); });
  }
  EXPECT_EQ(total.load(), 60000);
}

TEST(ThreadPoolTest, GovernedOnlyWhenCapIsBelowThreads) {
  EXPECT_FALSE(ThreadPool(4).governed());
  EXPECT_FALSE(ThreadPool(4, 4.0).governed());
  EXPECT_FALSE(ThreadPool(2, 3.6).governed());
  EXPECT_TRUE(ThreadPool(4, 3.6).governed());
}

#if !defined(_WIN32)
double ProcessCpuSeconds() {
  rusage u{};
  getrusage(RUSAGE_SELF, &u);
  return static_cast<double>(u.ru_utime.tv_sec + u.ru_stime.tv_sec) +
         static_cast<double>(u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e6;
}

// Four threads capped at 1.5 cores: the measured CPU use stays near 1.5,
// and every job still runs once.
TEST(ThreadPoolTest, GovernorCapsMeasuredCpu) {
  if (GetCpuInfo().logical_cpus < 4) GTEST_SKIP();
  constexpr double kCores = 1.5;
  ThreadPool pool(4, kCores);
  ASSERT_TRUE(pool.governed());
  std::vector<std::atomic<int>> hits(400);
  auto spin = [&](size_t i) {
    // About 2 ms of work, like one file group.
    const auto end =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
    while (std::chrono::steady_clock::now() < end) {
    }
    hits[i].fetch_add(1);
  };
  const double cpu0 = ProcessCpuSeconds();
  const auto wall0 = std::chrono::steady_clock::now();
  pool.ParallelFor(hits.size(), spin);
  const double wall =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0)
          .count();
  const double busy = (ProcessCpuSeconds() - cpu0) / wall;
  EXPECT_LE(busy, kCores * 1.1) << "wall " << wall;
  EXPECT_GE(busy, kCores * 0.7) << "wall " << wall;
  for (auto& h : hits) EXPECT_EQ(h.load(), 1);
}
#endif

}  // namespace
}  // namespace fbme::internal
