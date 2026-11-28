// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/platform/cpu_governor.h"

#include <algorithm>
#include <thread>

namespace fbme::internal {

CpuGovernor::CpuGovernor(double cores, Clock::duration window)
    : cores_(std::max(cores, 0.01)),
      max_credit_ns_(cores_ * static_cast<double>(
                                  std::chrono::nanoseconds(window).count())),
      credit_ns_(0),  // No saved-up burst at the start.
      last_(Clock::now()) {}

void CpuGovernor::Refill(Clock::time_point now) {
  if (now <= last_) return;
  const double elapsed =
      static_cast<double>(std::chrono::nanoseconds(now - last_).count());
  credit_ns_ = std::min(credit_ns_ + elapsed * cores_, max_credit_ns_);
  last_ = now;
}

void CpuGovernor::Wait() {
  Clock::time_point until;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const Clock::time_point now = Clock::now();
    Refill(now);
    if (credit_ns_ >= 0) return;
    // The time at which the credit is back at zero.
    until = now + std::chrono::nanoseconds(
                      static_cast<int64_t>(-credit_ns_ / cores_) + 1);
  }
  std::this_thread::sleep_until(until);
}

void CpuGovernor::Charge(Clock::duration busy) {
  std::lock_guard<std::mutex> lock(mutex_);
  Refill(Clock::now());
  credit_ns_ -= static_cast<double>(std::chrono::nanoseconds(busy).count());
}

}  // namespace fbme::internal
