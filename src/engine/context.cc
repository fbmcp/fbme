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
// Big files are decoded whole into this budget (split across the threads),
// and a quarter made 400 MB files fail on 12 GB.
constexpr int kDefaultBudgetPercent = 75;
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
    const uint64_t percent = static_cast<uint64_t>(
        options.memory_budget_percent <= 0
            ? kDefaultBudgetPercent
            : std::min(options.memory_budget_percent, 100));
    const uint64_t cap = options.max_memory_budget != 0
                             ? options.max_memory_budget
                             : kMaxDefaultBudget;
    // Divide first, so RAM * percent cannot overflow.
    e.memory_budget = std::min(cpu.physical_memory / 100 * percent, cap);
  } else {
    e.memory_budget = kFallbackBudget;
  }
  return e;
}

}  // namespace

Context::Impl::Impl(const ContextOptions& options)
    : effective(Resolve(options)),
      license(license::ResolveAndVerify(options.license_text,
                                        options.license_path)),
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

LicenseInfo Context::license_info() const {
  LicenseInfo info = impl_->license.info;
  const Status current = license::CheckCachedLicense(impl_->license);
  if (!current.ok() && info.usable) {
    info.state = LicenseState::kExpired;
    info.usable = false;
    info.in_grace = false;
    info.expiring_soon = false;
    info.status = current;
  }
  return info;
}

Status Context::license_status() const {
  return license::CheckCachedLicense(impl_->license);
}

LicenseInfo VerifyLicense(std::string_view token) {
  const std::vector<license::PublicKeyEntry> keys =
      license::DefaultPublicKeys();
  return license::VerifyToken(token, "fbme", kVersionMajor, keys,
                              license::CurrentUnixSeconds(),
                              license::BuildEpochUnix(), license::RevokedJtis())
      .info;
}

}  // namespace fbme
