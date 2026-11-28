// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include <algorithm>

#include "fbme/fbme.h"
#include "src/core/caps.h"
#include "src/engine/context_impl.h"
#include "src/platform/cpu.h"

namespace fbme {

namespace {

constexpr uint64_t kMaxDefaultBudget = uint64_t{16} << 30;
constexpr uint64_t kFallbackBudget = uint64_t{1} << 30;

Context::Effective Resolve(const ContextOptions& options) {
  const internal::CpuInfo& cpu = internal::GetCpuInfo();
  const internal::Caps caps = internal::ResolveCaps(
      options.threads, options.max_open_archives, options.max_active_archives,
      options.max_inner_archives, cpu);
  const internal::CpuLimit cpu_limit =
      internal::ApplyCpuLimit(caps.threads, options.max_cpu_percent, cpu);
  Context::Effective e;
  e.threads = cpu_limit.threads;
  e.max_cpu_percent = cpu_limit.percent;
  e.busy_cores = cpu_limit.busy_cores;
  e.max_open_archives = caps.open_archives;
  e.max_active_archives = caps.active_archives;
  e.max_inner_archives = caps.inner_archives;
  e.clamped = caps.clamped;
  if (options.memory_budget != 0) {
    e.memory_budget = options.memory_budget;
  } else if (cpu.physical_memory != 0) {
    e.memory_budget = std::min(cpu.physical_memory / 4, kMaxDefaultBudget);
  } else {
    e.memory_budget = kFallbackBudget;
  }
  return e;
}

}  // namespace

Context::Impl::Impl(const ContextOptions& options)
    : effective(Resolve(options)),
      pool(effective.threads, effective.busy_cores),
      open_archives(effective.max_open_archives),
      active_archives(effective.max_active_archives),
      inner_archives(effective.max_inner_archives),
      // Room for one whole file and its compressed bytes, plus buffers;
      // only address space, pages are committed as they are used.
      scratch(static_cast<size_t>(
          std::min<uint64_t>(2 * (effective.memory_budget /
                                  static_cast<uint64_t>(effective.threads)) +
                                 (uint64_t{256} << 20),
                             uint64_t{64} << 30))) {}

Context::Context(const ContextOptions& options)
    : impl_(std::make_unique<Impl>(options)) {}

Context::~Context() = default;

const Context::Effective& Context::effective() const {
  return impl_->effective;
}

}  // namespace fbme
