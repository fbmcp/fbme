// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// A bump allocator over reserved address space (llama.cpp style).
//
// The arena reserves a large range of virtual addresses once and commits
// real memory only as it is used. Pointers never move, so tables can grow
// without copying. Freeing is done in bulk: Rewind() to a saved Mark, or
// Reset() to the start. If the reservation runs out, the arena chains another
// block and counts it, so callers can tell when a size hint was too small.
//
// Not thread-safe: each arena belongs to one archive or one worker thread.

#ifndef FBME_SRC_CORE_ARENA_H_
#define FBME_SRC_CORE_ARENA_H_

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "fbme/status.h"
#include "src/core/compiler.h"

namespace fbme::internal {

class Arena {
 public:
  // Position in the arena, used to free everything allocated after it.
  struct Mark {
    uint32_t block = 0;
    size_t offset = 0;
  };

  struct Stats {
    size_t reserved_bytes = 0;    // Address space held by all blocks.
    size_t committed_bytes = 0;   // Memory backed by real pages.
    size_t used_bytes = 0;        // Bytes handed out since the last reset.
    size_t peak_used_bytes = 0;   // Highest used_bytes ever seen.
    uint32_t blocks = 0;          // Number of reserved blocks.
    uint32_t chained_blocks = 0;  // Blocks added because the first was full.
  };

  // The most blocks one arena can chain. Each new block is at least as big
  // as all earlier ones together, so 32 blocks cover any realistic size.
  static constexpr uint32_t kMaxBlocks = 32;

  // Reserves `reserve_bytes` (rounded up) of address space. Nothing is
  // committed until the first allocation.
  static Result<Arena> Create(size_t reserve_bytes);

  Arena() = default;
  Arena(const Arena&) = delete;
  Arena& operator=(const Arena&) = delete;
  Arena(Arena&& other) noexcept;
  Arena& operator=(Arena&& other) noexcept;
  ~Arena();

  // Returns `size` bytes aligned to `alignment` (a power of two, at most the
  // page size), or nullptr if the OS refuses more memory. The memory is not
  // initialised. Fresh pages from the OS are zero, reused ones are not.
  FBME_ALWAYS_INLINE void* Allocate(size_t size, size_t alignment = 16) {
    const size_t begin = AlignUp(offset_, alignment);
    const size_t end = begin + size;
    if (FBME_LIKELY(end <= current_committed_ && end >= begin)) {
      offset_ = end;
      return current_base_ + begin;
    }
    return AllocateSlow(size, alignment);
  }

  // Allocates an uninitialised array of `count` objects of a trivially
  // copyable type; the caller sets every field before reading it.
  template <typename T>
  T* AllocateArray(size_t count, size_t alignment = alignof(T)) {
    static_assert(std::is_trivially_copyable_v<T> &&
                  std::is_trivially_destructible_v<T>);
    if (count > SIZE_MAX / sizeof(T)) return nullptr;
    return static_cast<T*>(Allocate(count * sizeof(T), alignment));
  }

  Mark GetMark() const { return Mark{current_, offset_}; }

  // Frees everything allocated after `mark`. Committed memory is kept for
  // reuse; call Trim() to give it back.
  void Rewind(Mark mark);

  // Frees everything. Same as Rewind() to the very first position.
  void Reset() { Rewind(Mark{}); }

  // Returns committed memory beyond the current position to the OS.
  void Trim();

  Stats stats() const;
  bool is_valid() const { return num_blocks_ != 0; }

 private:
  struct Block {
    uint8_t* base = nullptr;
    size_t reserved = 0;
    size_t committed = 0;
    size_t used = 0;  // Bytes in use when a later block became current.
  };

  void* AllocateSlow(size_t size, size_t alignment);
  bool CommitUpTo(Block& block, size_t end);
  bool AddBlock(size_t min_size);
  void ReleaseAll();
  void SelectBlock(uint32_t index, size_t offset);
  size_t UsedBytes() const;

  Block blocks_[kMaxBlocks];
  uint32_t num_blocks_ = 0;
  uint32_t current_ = 0;
  // Cached copies of the current block's fields for the fast path.
  uint8_t* current_base_ = nullptr;
  size_t current_committed_ = 0;
  size_t offset_ = 0;
  size_t peak_used_ = 0;
};

}  // namespace fbme::internal

#endif  // FBME_SRC_CORE_ARENA_H_
