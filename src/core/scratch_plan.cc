// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/core/scratch_plan.h"

#include <algorithm>

#include "src/core/compiler.h"

namespace fbme::internal {

namespace {

bool LifetimesOverlap(const ScratchBuffer& a, const ScratchBuffer& b) {
  return a.first_step <= b.last_step && b.first_step <= a.last_step;
}

}  // namespace

Result<ScratchPlan> ScratchPlan::Build(std::span<const ScratchBuffer> buffers) {
  if (buffers.size() > static_cast<size_t>(kMaxBuffers)) {
    return Status(StatusCode::kInvalidArgument);
  }
  const int n = static_cast<int>(buffers.size());
  ScratchPlan plan;
  plan.count_ = n;
  for (const ScratchBuffer& b : buffers) {
    if (!IsPowerOfTwo(b.alignment) || b.first_step > b.last_step) {
      return Status(StatusCode::kInvalidArgument);
    }
    plan.alignment_ = std::max(plan.alignment_, b.alignment);
  }

  // Greedy by size: place the biggest buffers first, each at the lowest
  // offset that does not collide with an already placed buffer that is
  // alive at the same time. This is the classic heuristic used by ggml and
  // TFLite; it is near optimal for the handful of buffers a job has.
  int order[kMaxBuffers];
  for (int i = 0; i < n; ++i) order[i] = i;
  std::sort(order, order + n, [&](int a, int b) {
    if (buffers[a].size != buffers[b].size) {
      return buffers[a].size > buffers[b].size;
    }
    return a < b;
  });

  bool placed[kMaxBuffers] = {};
  for (int k = 0; k < n; ++k) {
    const int i = order[k];
    const ScratchBuffer& buf = buffers[i];

    // Live neighbours, sorted by offset.
    int live[kMaxBuffers];
    int num_live = 0;
    for (int j = 0; j < n; ++j) {
      if (placed[j] && LifetimesOverlap(buf, buffers[j])) live[num_live++] = j;
    }
    std::sort(live, live + num_live, [&](int a, int b) {
      return plan.offsets_[a] < plan.offsets_[b];
    });

    size_t candidate = 0;
    for (int m = 0; m < num_live; ++m) {
      const int j = live[m];
      const size_t start = AlignUp(candidate, buf.alignment);
      if (start + buf.size <= plan.offsets_[j]) break;  // Fits in the gap.
      candidate = std::max(candidate, plan.offsets_[j] + buffers[j].size);
    }
    const size_t offset = AlignUp(candidate, buf.alignment);
    if (offset + buf.size < offset) {
      return Status(StatusCode::kInvalidArgument);  // Overflow.
    }
    plan.offsets_[i] = offset;
    placed[i] = true;
    plan.total_size_ = std::max(plan.total_size_, offset + buf.size);
  }
  return plan;
}

}  // namespace fbme::internal
