// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Keeps a thread pool's average CPU use at or below a number of cores.
//
// The pool may run more threads than the cores it is allowed: 90% of 4
// cores is 3.6 cores, but only 3 or 4 threads can run. The governor is a
// shared credit of CPU time. Credit grows with wall time at `cores` per
// second, up to one window's worth (so idle time can't be saved up for long).
// Each job's busy time is taken from it. A thread that finds the credit
// below zero sleeps until it would be back at zero; all threads wake about
// then, so the average over a window stays at the limit.
//
// Busy time is wall time around each job, measured with a steady clock: the
// same on every OS, with no per-thread CPU-time calls. A job that waits
// (I/O, page faults) is counted as busy, so the real CPU use is at most the
// limit.

#ifndef FBME_SRC_PLATFORM_CPU_GOVERNOR_H_
#define FBME_SRC_PLATFORM_CPU_GOVERNOR_H_

#include <chrono>
#include <mutex>

namespace fbme::internal {

class CpuGovernor {
 public:
  using Clock = std::chrono::steady_clock;

  // `cores`: average busy threads allowed (> 0). `window`: how much unused
  // credit may be saved, which is also the longest burst above the limit.
  explicit CpuGovernor(double cores,
                       Clock::duration window = std::chrono::milliseconds(100));
  CpuGovernor(const CpuGovernor&) = delete;
  CpuGovernor& operator=(const CpuGovernor&) = delete;

  double cores() const { return cores_; }

  // Call before a job: sleeps while the credit is used up.
  void Wait();
  // Call after a job with the time it ran.
  void Charge(Clock::duration busy);

 private:
  // Adds credit for the wall time since the last refill. Needs mutex_.
  void Refill(Clock::time_point now);

  const double cores_;
  const double max_credit_ns_;  // cores × window.
  std::mutex mutex_;
  double credit_ns_;  // Busy-thread nanoseconds still allowed; may be < 0.
  Clock::time_point last_;
};

}  // namespace fbme::internal

#endif  // FBME_SRC_PLATFORM_CPU_GOVERNOR_H_
