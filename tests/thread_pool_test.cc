#include "src/platform/thread_pool.h"

#include <atomic>
#include <cstdint>
#include <numeric>
#include <set>
#include <thread>
#include <vector>

#include "gtest/gtest.h"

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

}  // namespace
}  // namespace fbme::internal
