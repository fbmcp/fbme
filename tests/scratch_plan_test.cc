// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/core/scratch_plan.h"

#include <random>
#include <vector>

#include "gtest/gtest.h"

namespace fbme::internal {
namespace {

// Two buffers that are alive at the same time must not share bytes.
void ExpectNoLiveOverlap(const std::vector<ScratchBuffer>& buffers,
                         const ScratchPlan& plan) {
  for (size_t i = 0; i < buffers.size(); ++i) {
    const size_t a = plan.offset(static_cast<int>(i));
    EXPECT_EQ(a % buffers[i].alignment, 0u);
    EXPECT_LE(a + buffers[i].size, plan.total_size());
    for (size_t j = i + 1; j < buffers.size(); ++j) {
      const bool live_together =
          buffers[i].first_step <= buffers[j].last_step &&
          buffers[j].first_step <= buffers[i].last_step;
      if (!live_together) continue;
      const size_t b = plan.offset(static_cast<int>(j));
      const bool disjoint =
          a + buffers[i].size <= b || b + buffers[j].size <= a;
      EXPECT_TRUE(disjoint) << "buffers " << i << " and " << j;
    }
  }
}

TEST(ScratchPlanTest, DisjointLifetimesShareMemory) {
  // Like an LZX job: the pre-tree lives only while reading a block header,
  // the path buffer only while opening the output file.
  const std::vector<ScratchBuffer> buffers = {
      {.size = 4096, .alignment = 64, .first_step = 0, .last_step = 0},
      {.size = 1024, .alignment = 64, .first_step = 2, .last_step = 2},
      {.size = 30000, .alignment = 64, .first_step = 0, .last_step = 1},
  };
  Result<ScratchPlan> plan = ScratchPlan::Build(buffers);
  ASSERT_TRUE(plan.ok());
  ExpectNoLiveOverlap(buffers, *plan);
  EXPECT_EQ(plan->offset(1), 0u);  // Reuses memory nobody else needs then.
  EXPECT_LT(plan->total_size(), 4096u + 1024u + 30000u);
}

TEST(ScratchPlanTest, AllLiveMeansSumOfSizes) {
  const std::vector<ScratchBuffer> buffers = {
      {.size = 100, .alignment = 1, .first_step = 0, .last_step = 5},
      {.size = 200, .alignment = 1, .first_step = 0, .last_step = 5},
      {.size = 300, .alignment = 1, .first_step = 0, .last_step = 5},
  };
  Result<ScratchPlan> plan = ScratchPlan::Build(buffers);
  ASSERT_TRUE(plan.ok());
  EXPECT_EQ(plan->total_size(), 600u);
  ExpectNoLiveOverlap(buffers, *plan);
}

TEST(ScratchPlanTest, RandomPlansAreValid) {
  std::mt19937 rng(42);
  for (int round = 0; round < 500; ++round) {
    std::vector<ScratchBuffer> buffers(1 + rng() % ScratchPlan::kMaxBuffers);
    for (auto& b : buffers) {
      b.size = 1 + rng() % 5000;
      b.alignment = size_t{1} << (rng() % 8);
      b.first_step = static_cast<int>(rng() % 10);
      b.last_step = b.first_step + static_cast<int>(rng() % 4);
    }
    Result<ScratchPlan> plan = ScratchPlan::Build(buffers);
    ASSERT_TRUE(plan.ok());
    ExpectNoLiveOverlap(buffers, *plan);
  }
}

TEST(ScratchPlanTest, RejectsInvalidInput) {
  std::vector<ScratchBuffer> buffers = {
      {.size = 1, .alignment = 3, .first_step = 0, .last_step = 0}};
  EXPECT_FALSE(ScratchPlan::Build(buffers).ok());
  buffers = {{.size = 1, .alignment = 8, .first_step = 2, .last_step = 1}};
  EXPECT_FALSE(ScratchPlan::Build(buffers).ok());
  buffers.assign(ScratchPlan::kMaxBuffers + 1, ScratchBuffer{.size = 1});
  EXPECT_FALSE(ScratchPlan::Build(buffers).ok());
}

}  // namespace
}  // namespace fbme::internal
