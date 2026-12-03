// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Hard caps on threads and archives (docs/features/context.md).
//
// More threads or more open archives do not make extraction faster past a
// small number; they only cost memory, handles and disk contention. The
// Context applies these limits across all requests and client threads.
// Values above a hard maximum are clamped, never rejected.

#ifndef FBME_SRC_CORE_CAPS_H_
#define FBME_SRC_CORE_CAPS_H_

#include "src/platform/cpu.h"

namespace fbme::internal {

inline constexpr int kDefaultMaxThreads = 8;
inline constexpr int kHardMaxThreads = 16;

inline constexpr int kDefaultMaxOpenArchives = 8;
inline constexpr int kHardMaxOpenArchives = 16;

inline constexpr int kDefaultMaxActiveArchives = 4;
inline constexpr int kHardMaxActiveArchives = 8;

inline constexpr int kDefaultMaxInnerArchives = 4;
inline constexpr int kHardMaxInnerArchives = 8;

struct Caps {
  int threads = 1;
  int open_archives = kDefaultMaxOpenArchives;
  int active_archives = kDefaultMaxActiveArchives;
  int inner_archives = kDefaultMaxInnerArchives;
  bool clamped = false;  // True if any requested value was lowered.
};

// Requested values of 0 mean "use the default". The default thread count is
// the number of performance cores, at most kDefaultMaxThreads.
Caps ResolveCaps(int threads, int open_archives, int active_archives,
                 int inner_archives, const CpuInfo& cpu);

// A CPU limit: the share of all logical cores a Context may keep busy.
struct CpuLimit {
  int threads = 1;
  int percent = 100;
  // Average busy threads allowed (logical cores × percent / 100); 0 when
  // there is no limit.
  double busy_cores = 0;
};

// `percent` <= 0 means 100; larger values are clamped to 100. Below 100 the
// thread count is lowered to ceil(logical cores × percent / 100); the pool
// paces the threads for the fraction.
CpuLimit ApplyCpuLimit(int threads, int percent, const CpuInfo& cpu);

}  // namespace fbme::internal

#endif  // FBME_SRC_CORE_CAPS_H_
