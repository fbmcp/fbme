// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Planned scratch memory layout (like ggml's graph allocator).
//
// A job type knows up front every temporary buffer it needs and during which
// steps each one is alive. The planner gives each buffer a fixed offset in
// one scratch region, letting buffers whose lifetimes do not overlap share
// the same bytes. The plan is built once per job type and reused.

#ifndef FBME_SRC_CORE_SCRATCH_PLAN_H_
#define FBME_SRC_CORE_SCRATCH_PLAN_H_

#include <cstddef>
#include <cstdint>
#include <span>

#include "fbme/status.h"

namespace fbme::internal {

struct ScratchBuffer {
  size_t size = 0;
  size_t alignment = 64;  // Power of two.
  int first_step = 0;     // First step that uses the buffer.
  int last_step = 0;      // Last step that uses the buffer (inclusive).
};

class ScratchPlan {
 public:
  static constexpr int kMaxBuffers = 32;

  // Places every buffer. Fails on invalid input or more than kMaxBuffers.
  static Result<ScratchPlan> Build(std::span<const ScratchBuffer> buffers);

  // Byte offset of buffer `i` (in the order given to Build).
  size_t offset(int i) const { return offsets_[i]; }

  // Total bytes needed; the region must be aligned to `alignment()`.
  size_t total_size() const { return total_size_; }
  size_t alignment() const { return alignment_; }
  int size() const { return count_; }

 private:
  size_t offsets_[kMaxBuffers] = {};
  size_t total_size_ = 0;
  size_t alignment_ = 1;
  int count_ = 0;
};

}  // namespace fbme::internal

#endif  // FBME_SRC_CORE_SCRATCH_PLAN_H_
