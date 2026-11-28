// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/core/caps.h"

#include <algorithm>

namespace fbme::internal {

namespace {

int Resolve(int requested, int default_value, int hard_max, bool& clamped) {
  if (requested <= 0) return default_value;
  if (requested > hard_max) {
    clamped = true;
    return hard_max;
  }
  return requested;
}

}  // namespace

Caps ResolveCaps(int threads, int open_archives, int active_archives,
                 int inner_archives, const CpuInfo& cpu) {
  Caps caps;
  const int default_threads =
      std::clamp(cpu.performance_cores, 1, kDefaultMaxThreads);
  caps.threads =
      Resolve(threads, default_threads, kHardMaxThreads, caps.clamped);
  caps.open_archives = Resolve(open_archives, kDefaultMaxOpenArchives,
                               kHardMaxOpenArchives, caps.clamped);
  caps.active_archives = Resolve(active_archives, kDefaultMaxActiveArchives,
                                 kHardMaxActiveArchives, caps.clamped);
  if (caps.active_archives > caps.open_archives) {
    // Lowering the default to fit is expected and not reported.
    if (active_archives > 0) caps.clamped = true;
    caps.active_archives = caps.open_archives;
  }
  caps.inner_archives = Resolve(inner_archives, kDefaultMaxInnerArchives,
                                kHardMaxInnerArchives, caps.clamped);
  return caps;
}

CpuLimit ApplyCpuLimit(int threads, int percent, const CpuInfo& cpu) {
  CpuLimit l;
  l.percent = percent <= 0 ? 100 : std::min(percent, 100);
  l.threads = std::max(threads, 1);
  if (l.percent < 100) {
    const int logical = std::max(cpu.logical_cpus, 1);
    l.threads = std::clamp((logical * l.percent + 99) / 100, 1, l.threads);
    l.busy_cores = logical * l.percent / 100.0;
  }
  return l;
}

}  // namespace fbme::internal
