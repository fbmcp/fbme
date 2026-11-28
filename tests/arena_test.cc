// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/core/arena.h"

#include <cstdint>
#include <cstring>
#include <vector>

#include "gtest/gtest.h"

#include "src/platform/virtual_memory.h"

namespace fbme::internal {
namespace {

TEST(ArenaTest, AllocatesAlignedMemory) {
  Result<Arena> arena = Arena::Create(1 << 20);
  ASSERT_TRUE(arena.ok());
  for (size_t alignment : {1, 2, 8, 16, 64, 4096}) {
    void* p = arena->Allocate(3, alignment);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(p) % alignment, 0u) << alignment;
  }
}

TEST(ArenaTest, FreshMemoryIsZeroAndWritable) {
  Result<Arena> arena = Arena::Create(8 << 20);
  ASSERT_TRUE(arena.ok());
  auto* p = arena->AllocateArray<uint8_t>(3 << 20);
  ASSERT_NE(p, nullptr);
  for (size_t i = 0; i < (3u << 20); i += 4096) EXPECT_EQ(p[i], 0);
  std::memset(p, 0xAB, 3 << 20);
  EXPECT_EQ(p[(3 << 20) - 1], 0xAB);
}

TEST(ArenaTest, CommitsLazily) {
  Result<Arena> arena = Arena::Create(256 << 20);
  ASSERT_TRUE(arena.ok());
  EXPECT_GE(arena->stats().reserved_bytes, 256u << 20);
  EXPECT_EQ(arena->stats().committed_bytes, 0u);
  ASSERT_NE(arena->Allocate(100), nullptr);
  EXPECT_GT(arena->stats().committed_bytes, 0u);
  EXPECT_LE(arena->stats().committed_bytes, 1u << 20);
}

TEST(ArenaTest, MarkAndRewindReuseMemory) {
  Result<Arena> arena = Arena::Create(1 << 20);
  ASSERT_TRUE(arena.ok());
  ASSERT_NE(arena->Allocate(1000), nullptr);
  const Arena::Mark mark = arena->GetMark();
  void* first = arena->Allocate(5000);
  arena->Allocate(7000);
  arena->Rewind(mark);
  EXPECT_EQ(arena->Allocate(5000), first);
  arena->Reset();
  EXPECT_EQ(arena->stats().used_bytes, 0u);
  EXPECT_GE(arena->stats().peak_used_bytes, 13000u);
}

TEST(ArenaTest, ChainsBlocksWhenReservationRunsOut) {
  Result<Arena> arena = Arena::Create(1 << 20);
  ASSERT_TRUE(arena.ok());
  std::vector<uint8_t*> blocks;
  for (int i = 0; i < 10; ++i) {
    auto* p = arena->AllocateArray<uint8_t>(700 << 10);
    ASSERT_NE(p, nullptr);
    std::memset(p, i, 700 << 10);
    blocks.push_back(p);
  }
  EXPECT_GT(arena->stats().chained_blocks, 0u);
  // Earlier allocations never move or get overwritten.
  for (int i = 0; i < 10; ++i) {
    EXPECT_EQ(blocks[i][0], i);
    EXPECT_EQ(blocks[i][(700 << 10) - 1], i);
  }
}

TEST(ArenaTest, RewindAcrossBlocksReusesLaterBlocks) {
  Result<Arena> arena = Arena::Create(1 << 20);
  ASSERT_TRUE(arena.ok());
  const Arena::Mark start = arena->GetMark();
  arena->Allocate(900 << 10);
  arena->Allocate(900 << 10);  // Forces a second block.
  const uint32_t blocks = arena->stats().blocks;
  arena->Rewind(start);
  arena->Allocate(900 << 10);
  arena->Allocate(900 << 10);
  EXPECT_EQ(arena->stats().blocks, blocks);
}

TEST(ArenaTest, LargeAllocationGetsOwnBlock) {
  Result<Arena> arena = Arena::Create(1 << 20);
  ASSERT_TRUE(arena.ok());
  auto* p = arena->AllocateArray<uint8_t>(size_t{64} << 20);
  ASSERT_NE(p, nullptr);
  p[(size_t{64} << 20) - 1] = 1;
}

TEST(ArenaTest, TrimReturnsCommittedMemory) {
  Result<Arena> arena = Arena::Create(64 << 20);
  ASSERT_TRUE(arena.ok());
  auto* p = arena->AllocateArray<uint8_t>(32 << 20);
  std::memset(p, 1, 32 << 20);
  arena->Reset();
  arena->Trim();
  EXPECT_EQ(arena->stats().committed_bytes, 0u);
  // After a trim the pages come back zeroed.
  auto* q = arena->AllocateArray<uint8_t>(32 << 20);
  ASSERT_EQ(q, p);
  EXPECT_EQ(q[12345], 0);
}

TEST(ArenaTest, RejectsBadAlignmentAndOverflow) {
  Result<Arena> arena = Arena::Create(1 << 20);
  ASSERT_TRUE(arena.ok());
  EXPECT_EQ(arena->Allocate(10, PageSize() * 2), nullptr);
  EXPECT_EQ(arena->AllocateArray<uint64_t>(SIZE_MAX / 4), nullptr);
}

TEST(ArenaTest, MoveTransfersOwnership) {
  Result<Arena> created = Arena::Create(1 << 20);
  ASSERT_TRUE(created.ok());
  Arena a = std::move(created).value();
  auto* p = static_cast<int*>(a.Allocate(sizeof(int)));
  *p = 42;
  Arena b = std::move(a);
  EXPECT_FALSE(a.is_valid());  // NOLINT(bugprone-use-after-move)
  EXPECT_TRUE(b.is_valid());
  EXPECT_EQ(*p, 42);
}

}  // namespace
}  // namespace fbme::internal
