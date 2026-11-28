// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/platform/fair_semaphore.h"

#include <algorithm>

namespace fbme::internal {

void FairSemaphore::Acquire(int n) {
  std::unique_lock<std::mutex> lock(mutex_);
  // A caller owns tickets [first, first + n) and runs once all are below
  // the limit. Releases raise the limit in order, so callers still run in
  // the order they arrived.
  const uint64_t first = next_ticket_;
  next_ticket_ += static_cast<uint64_t>(n);
  cv_.wait(lock, [&] { return first + static_cast<uint64_t>(n) <= limit_; });
  in_use_ += n;
  peak_ = std::max(peak_, in_use_);
}

bool FairSemaphore::TryAcquire() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (next_ticket_ >= limit_) return false;
  ++next_ticket_;
  ++in_use_;
  peak_ = std::max(peak_, in_use_);
  return true;
}

void FairSemaphore::Release(int n) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    in_use_ -= n;
    limit_ += static_cast<uint64_t>(n);
  }
  cv_.notify_all();
}

int FairSemaphore::in_use() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return in_use_;
}

int FairSemaphore::peak() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return peak_;
}

}  // namespace fbme::internal
