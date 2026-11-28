// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/platform/thread_pool.h"

#include <algorithm>

#include "src/core/caps.h"
#include "src/core/compiler.h"

#if defined(FBME_ARCH_X64)
#include <immintrin.h>
#endif

namespace fbme::internal {

namespace {

// About 20-50 microseconds of spinning before an idle thread sleeps.
constexpr int kSpinIterations = 2000;

thread_local int current_worker_index = 0;

FBME_ALWAYS_INLINE void CpuRelax() {
#if defined(FBME_ARCH_X64)
  _mm_pause();
#elif defined(FBME_ARCH_ARM64) && defined(_MSC_VER)
  __yield();
#elif defined(FBME_ARCH_ARM64)
  __asm__ __volatile__("yield");
#else
  std::this_thread::yield();
#endif
}

// Waits until `epoch` differs from `seen`: spin first, then sleep.
void WaitForChange(const std::atomic<uint32_t>& epoch, uint32_t seen) {
  for (int i = 0; i < kSpinIterations; ++i) {
    if (epoch.load(std::memory_order_acquire) != seen) return;
    CpuRelax();
  }
  epoch.wait(seen, std::memory_order_acquire);
}

}  // namespace

ThreadPool::ThreadPool(int parallelism, double max_busy_cores) {
  const int n = std::clamp(parallelism, 1, kHardMaxThreads);
  if (max_busy_cores > 0 && max_busy_cores < n) {
    governor_ = std::make_unique<CpuGovernor>(max_busy_cores);
  }
  workers_.reserve(static_cast<size_t>(n - 1));
  for (int i = 1; i < n; ++i) {
    workers_.emplace_back([this, i] { WorkerLoop(i); });
  }
}

ThreadPool::~ThreadPool() {
  stop_.store(true, std::memory_order_release);
  work_epoch_.fetch_add(1, std::memory_order_acq_rel);
  work_epoch_.notify_all();
  for (std::thread& t : workers_) t.join();
}

int ThreadPool::CurrentWorkerIndex() { return current_worker_index; }

void ThreadPool::RunJobs(Batch& batch) {
  if (governor_ == nullptr) {
    for (;;) {
      const size_t i = batch.next.fetch_add(1, std::memory_order_relaxed);
      if (i >= batch.count) return;
      batch.invoke(batch.context, i);
    }
  }
  for (;;) {
    const size_t i = batch.next.fetch_add(1, std::memory_order_relaxed);
    if (i >= batch.count) return;
    governor_->Wait();
    const CpuGovernor::Clock::time_point start = CpuGovernor::Clock::now();
    batch.invoke(batch.context, i);
    governor_->Charge(CpuGovernor::Clock::now() - start);
  }
}

ThreadPool::Batch* ThreadPool::AcquireBatch() {
  std::lock_guard<std::mutex> lock(mutex_);
  for (Batch* b = head_; b != nullptr; b = b->next_batch) {
    if (b->next.load(std::memory_order_relaxed) < b->count) {
      b->refs.fetch_add(1, std::memory_order_relaxed);
      return b;
    }
  }
  return nullptr;
}

void ThreadPool::ReleaseBatch(Batch& batch) {
  // After this decrement the batch may be gone; only pool members are
  // touched below.
  batch.refs.fetch_sub(1, std::memory_order_acq_rel);
  done_epoch_.fetch_add(1, std::memory_order_acq_rel);
  done_epoch_.notify_all();
}

void ThreadPool::Run(size_t count, InvokeFn invoke, void* context) {
  Batch batch;
  batch.count = count;
  batch.invoke = invoke;
  batch.context = context;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    batch.prev = tail_;
    if (tail_ != nullptr) {
      tail_->next_batch = &batch;
    } else {
      head_ = &batch;
    }
    tail_ = &batch;
  }
  work_epoch_.fetch_add(1, std::memory_order_acq_rel);
  work_epoch_.notify_all();

  RunJobs(batch);  // Caller runs.

  {
    // Unlink so no worker can pick the batch up any more.
    std::lock_guard<std::mutex> lock(mutex_);
    if (batch.prev != nullptr) {
      batch.prev->next_batch = batch.next_batch;
    } else {
      head_ = batch.next_batch;
    }
    if (batch.next_batch != nullptr) {
      batch.next_batch->prev = batch.prev;
    } else {
      tail_ = batch.prev;
    }
  }
  // Wait for workers still running jobs of this batch.
  for (;;) {
    const uint32_t seen = done_epoch_.load(std::memory_order_acquire);
    if (batch.refs.load(std::memory_order_acquire) == 0) break;
    WaitForChange(done_epoch_, seen);
  }
}

void ThreadPool::WorkerLoop(int index) {
  current_worker_index = index;
  for (;;) {
    const uint32_t seen = work_epoch_.load(std::memory_order_acquire);
    if (stop_.load(std::memory_order_acquire)) return;
    if (Batch* batch = AcquireBatch()) {
      RunJobs(*batch);
      ReleaseBatch(*batch);
      continue;
    }
    WaitForChange(work_epoch_, seen);
  }
}

}  // namespace fbme::internal
