// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// A counting semaphore that serves waiters strictly in arrival order. The
// Context uses it to cap open archives across all requests
// (docs/performance/scheduling.md).

#ifndef FBME_SRC_PLATFORM_FAIR_SEMAPHORE_H_
#define FBME_SRC_PLATFORM_FAIR_SEMAPHORE_H_

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace fbme::internal {

class FairSemaphore {
 public:
  explicit FairSemaphore(int count) : limit_(static_cast<uint64_t>(count)) {}
  FairSemaphore(const FairSemaphore&) = delete;
  FairSemaphore& operator=(const FairSemaphore&) = delete;

  // Waits for `n` slots, taken all at once, so two callers that each need
  // several slots can never block each other halfway. Callers get slots in
  // the order they arrived. `n` must not exceed the semaphore's count.
  void Acquire(int n = 1);

  // Takes a slot only if one is free and nobody is waiting.
  bool TryAcquire();

  void Release(int n = 1);

  // Slots in use now, and the most ever in use at once (for tests).
  int in_use() const;
  int peak() const;

 private:
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  uint64_t next_ticket_ = 0;  // Ticket for the next caller.
  uint64_t limit_;            // Tickets below this may run.
  int in_use_ = 0;
  int peak_ = 0;
};

// Holds `n` slots for its lifetime.
class SemaphoreSlot {
 public:
  explicit SemaphoreSlot(FairSemaphore& s, int n = 1) : s_(s), n_(n) {
    s_.Acquire(n_);
  }
  SemaphoreSlot(const SemaphoreSlot&) = delete;
  SemaphoreSlot& operator=(const SemaphoreSlot&) = delete;
  ~SemaphoreSlot() { s_.Release(n_); }

 private:
  FairSemaphore& s_;
  int n_;
};

}  // namespace fbme::internal

#endif  // FBME_SRC_PLATFORM_FAIR_SEMAPHORE_H_
