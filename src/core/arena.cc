// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/core/arena.h"

#include <algorithm>
#include <utility>

#include "src/platform/virtual_memory.h"

namespace fbme::internal {

namespace {

// Memory is committed in steps of at least this size, so the slow path runs
// rarely even for many small allocations.
constexpr size_t kCommitStep = size_t{256} << 10;

constexpr size_t kMinReserve = size_t{1} << 20;

}  // namespace

Result<Arena> Arena::Create(size_t reserve_bytes) {
  Arena arena;
  if (!arena.AddBlock(std::max(reserve_bytes, kMinReserve))) {
    return Status(StatusCode::kOutOfMemory);
  }
  arena.SelectBlock(0, 0);
  return arena;
}

Arena::Arena(Arena&& other) noexcept { *this = std::move(other); }

Arena& Arena::operator=(Arena&& other) noexcept {
  if (this == &other) return *this;
  ReleaseAll();
  std::copy(std::begin(other.blocks_), std::end(other.blocks_), blocks_);
  num_blocks_ = std::exchange(other.num_blocks_, 0);
  current_ = std::exchange(other.current_, 0);
  current_base_ = std::exchange(other.current_base_, nullptr);
  current_committed_ = std::exchange(other.current_committed_, 0);
  offset_ = std::exchange(other.offset_, 0);
  peak_used_ = std::exchange(other.peak_used_, 0);
  return *this;
}

Arena::~Arena() { ReleaseAll(); }

void Arena::ReleaseAll() {
  for (uint32_t i = 0; i < num_blocks_; ++i) {
    ReleaseAddressSpace(blocks_[i].base, blocks_[i].reserved);
    blocks_[i] = Block{};
  }
  num_blocks_ = 0;
  current_ = 0;
  current_base_ = nullptr;
  current_committed_ = 0;
  offset_ = 0;
}

void Arena::SelectBlock(uint32_t index, size_t offset) {
  current_ = index;
  current_base_ = blocks_[index].base;
  current_committed_ = blocks_[index].committed;
  offset_ = offset;
}

bool Arena::AddBlock(size_t min_size) {
  if (num_blocks_ == kMaxBlocks) return false;
  // Each new block is at least as large as all previous blocks together,
  // so the number of blocks grows only logarithmically.
  size_t total = 0;
  for (uint32_t i = 0; i < num_blocks_; ++i) total += blocks_[i].reserved;
  const size_t wanted = std::max(min_size, total);
  const size_t size = AlignUp(wanted, ReserveGranularity());
  if (size < wanted) return false;  // Overflow.
  void* base = ReserveAddressSpace(size);
  if (base == nullptr) return false;
  blocks_[num_blocks_++] = Block{static_cast<uint8_t*>(base), size, 0, 0};
  return true;
}

bool Arena::CommitUpTo(Block& block, size_t end) {
  if (end <= block.committed) return true;
  if (end > block.reserved) return false;
  size_t target = std::max(end, block.committed + kCommitStep);
  target = std::min(AlignUp(target, PageSize()), block.reserved);
  if (!CommitMemory(block.base + block.committed, target - block.committed)) {
    return false;
  }
  block.committed = target;
  return true;
}

void* Arena::AllocateSlow(size_t size, size_t alignment) {
  if (num_blocks_ == 0 || !IsPowerOfTwo(alignment) || alignment > PageSize()) {
    return nullptr;
  }
  // Try the current block, then any later blocks kept from before a
  // Rewind(), and finally a new block.
  for (uint32_t index = current_;; ++index) {
    if (index == num_blocks_) {
      if (size > SIZE_MAX - alignment || !AddBlock(size + alignment)) {
        return nullptr;
      }
    }
    Block& block = blocks_[index];
    const size_t begin = index == current_ ? AlignUp(offset_, alignment) : 0;
    const size_t end = begin + size;
    if (end >= begin && end <= block.reserved && CommitUpTo(block, end)) {
      if (index != current_) blocks_[current_].used = offset_;
      SelectBlock(index, end);
      peak_used_ = std::max(peak_used_, UsedBytes());
      return block.base + begin;
    }
    if (end >= begin && end <= block.reserved) {
      return nullptr;  // The OS refused to commit memory.
    }
  }
}

void Arena::Rewind(Mark mark) {
  if (num_blocks_ == 0) return;
  peak_used_ = std::max(peak_used_, UsedBytes());
  SelectBlock(mark.block, mark.offset);
}

void Arena::Trim() {
  if (num_blocks_ == 0) return;
  for (uint32_t i = current_; i < num_blocks_; ++i) {
    Block& block = blocks_[i];
    const size_t keep = i == current_ ? AlignUp(offset_, PageSize()) : 0;
    if (block.committed > keep) {
      DecommitMemory(block.base + keep, block.committed - keep);
      block.committed = keep;
    }
  }
  current_committed_ = blocks_[current_].committed;
}

size_t Arena::UsedBytes() const {
  size_t used = offset_;
  for (uint32_t i = 0; i < current_; ++i) used += blocks_[i].used;
  return used;
}

Arena::Stats Arena::stats() const {
  Stats s;
  for (uint32_t i = 0; i < num_blocks_; ++i) {
    s.reserved_bytes += blocks_[i].reserved;
    s.committed_bytes += blocks_[i].committed;
  }
  s.used_bytes = num_blocks_ == 0 ? 0 : UsedBytes();
  s.peak_used_bytes = std::max(peak_used_, s.used_bytes);
  s.blocks = num_blocks_;
  s.chained_blocks = num_blocks_ == 0 ? 0 : num_blocks_ - 1;
  return s;
}

}  // namespace fbme::internal
