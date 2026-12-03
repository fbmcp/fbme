// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// A fixed thread pool with "caller runs" batches
// (docs/performance/scheduling.md).
//
// One pool lives in each Context and is shared by every request. A batch is
// a list of jobs [0, count). Jobs are handed out with one atomic counter, so
// there is no locked queue on the hot path. The thread that submits a batch
// runs jobs of that batch too and returns when all of them are done. Several
// client threads may submit batches at the same time; workers serve the
// oldest batch first.
//
// Idle workers spin briefly before sleeping, so streams of short batches do
// not pay a thread wake-up each time (like llama.cpp's pool).

#ifndef FBME_SRC_PLATFORM_THREAD_POOL_H_
#define FBME_SRC_PLATFORM_THREAD_POOL_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "src/platform/cpu_governor.h"

namespace fbme::internal {

class ThreadPool {
 public:
  // `parallelism` is the number of threads that work on one batch,
  // including the caller. The pool starts parallelism - 1 worker threads, so
  // 1 means "no pool, run on the caller". Values are clamped to [1, 16].
  //
  // `max_busy_cores` > 0 caps the average number of busy threads (for a CPU
  // limit such as 3.6 of 4 cores). Threads then pause between jobs; jobs
  // should be short (milliseconds) for this to be smooth. 0: no cap.
  explicit ThreadPool(int parallelism, double max_busy_cores = 0);
  ThreadPool(const ThreadPool&) = delete;
  ThreadPool& operator=(const ThreadPool&) = delete;
  ~ThreadPool();

  int parallelism() const { return static_cast<int>(workers_.size()) + 1; }
  bool governed() const { return governor_ != nullptr; }

  // Runs fn(i) for every i in [0, count) and returns when all calls have
  // finished. `fn` must be safe to call from several threads at once.
  template <typename Fn>
  void ParallelFor(size_t count, Fn&& fn) {
    using F = std::remove_reference_t<Fn>;
    if (count == 0) return;
    if (count == 1 || workers_.empty()) {
      for (size_t i = 0; i < count; ++i) fn(i);
      return;
    }
    Run(
        count, [](void* context, size_t i) { (*static_cast<F*>(context))(i); },
        const_cast<void*>(static_cast<const void*>(&fn)));
  }

  // Index of the calling thread inside this pool: 1..parallelism()-1 for
  // workers, 0 for any other thread. Used to pick per-thread scratch memory.
  static int CurrentWorkerIndex();

 private:
  using InvokeFn = void (*)(void* context, size_t index);

  struct Batch {
    std::atomic<size_t> next{0};
    size_t count = 0;
    InvokeFn invoke = nullptr;
    void* context = nullptr;
    // Workers that took this batch and have not let go of it yet.
    std::atomic<int> refs{0};
    Batch* prev = nullptr;
    Batch* next_batch = nullptr;
  };

  void Run(size_t count, InvokeFn invoke, void* context);
  void RunJobs(Batch& batch);
  Batch* AcquireBatch();
  void ReleaseBatch(Batch& batch);
  void WorkerLoop(int index);

  std::vector<std::thread> workers_;
  // Set only when the CPU cap is below the thread count.
  std::unique_ptr<CpuGovernor> governor_;

  std::mutex mutex_;  // Guards the batch list.
  Batch* head_ = nullptr;
  Batch* tail_ = nullptr;

  // Bumped when a batch is added (workers wait on it) and when a worker
  // lets go of a batch (submitters wait on it). Waiting on members of the
  // pool, not of the batch, means a worker never touches a batch after its
  // final release, even though the batch lives on the submitter's stack.
  std::atomic<uint32_t> work_epoch_{0};
  std::atomic<uint32_t> done_epoch_{0};
  std::atomic<bool> stop_{false};
};

}  // namespace fbme::internal

#endif  // FBME_SRC_PLATFORM_THREAD_POOL_H_
