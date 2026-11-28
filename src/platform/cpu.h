// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// CPU features and core counts, detected once per process.

#ifndef FBME_SRC_PLATFORM_CPU_H_
#define FBME_SRC_PLATFORM_CPU_H_

#include <cstdint>

namespace fbme::internal {

struct CpuInfo {
  // ARM64.
  bool has_neon = false;
  bool has_crc32 = false;
  bool has_pmull = false;
  // x86-64.
  bool has_sse42 = false;
  bool has_pclmul = false;
  bool has_avx2 = false;
  bool has_bmi2 = false;
  bool has_vpclmulqdq = false;
  bool has_avx512 = false;  // F + BW + VL, usable by the OS.

  // Fast cores. On hybrid CPUs (Apple M-series, Intel 12th gen and later)
  // only the performance cores; otherwise all physical cores.
  int performance_cores = 1;
  int efficiency_cores = 0;
  int logical_cpus = 1;

  uint64_t physical_memory = 0;  // Bytes of RAM; 0 if unknown.
};

// Detected on first call; safe to call from any thread.
const CpuInfo& GetCpuInfo();

}  // namespace fbme::internal

#endif  // FBME_SRC_PLATFORM_CPU_H_
