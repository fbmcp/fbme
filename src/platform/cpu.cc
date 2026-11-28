// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/platform/cpu.h"

#include <algorithm>
#include <cstdint>
#include <thread>

#include "src/core/compiler.h"

#if defined(__APPLE__)
#include <sys/sysctl.h>
#elif defined(_WIN32)
#include <intrin.h>
#include <windows.h>

#include <memory>
#elif defined(__unix__)
#include <unistd.h>
#endif

#if defined(FBME_ARCH_X64) && !defined(_MSC_VER)
#include <cpuid.h>
#endif

namespace fbme::internal {

namespace {

#if defined(FBME_ARCH_X64)

void Cpuid(uint32_t leaf, uint32_t subleaf, uint32_t regs[4]) {
#if defined(_MSC_VER)
  int r[4];
  __cpuidex(r, static_cast<int>(leaf), static_cast<int>(subleaf));
  for (int i = 0; i < 4; ++i) regs[i] = static_cast<uint32_t>(r[i]);
#else
  __cpuid_count(leaf, subleaf, regs[0], regs[1], regs[2], regs[3]);
#endif
}

uint64_t ReadXcr0() {
#if defined(_MSC_VER)
  return _xgetbv(0);
#else
  uint32_t lo, hi;
  __asm__("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
  return (uint64_t{hi} << 32) | lo;
#endif
}

void DetectX64Features(CpuInfo& info) {
  uint32_t r[4];
  Cpuid(0, 0, r);
  const uint32_t max_leaf = r[0];
  Cpuid(1, 0, r);
  const uint32_t ecx1 = r[2];
  info.has_sse42 = (ecx1 >> 20) & 1;
  info.has_pclmul = (ecx1 >> 1) & 1;
  const bool osxsave = (ecx1 >> 27) & 1;
  const uint64_t xcr0 = osxsave ? ReadXcr0() : 0;
  // The OS must save YMM (bits 1-2) and, for AVX-512, opmask/ZMM (5-7).
  const bool os_avx = (xcr0 & 0x6) == 0x6;
  const bool os_avx512 = (xcr0 & 0xE6) == 0xE6;
  if (max_leaf >= 7) {
    Cpuid(7, 0, r);
    const uint32_t ebx7 = r[1];
    const uint32_t ecx7 = r[2];
    info.has_avx2 = os_avx && ((ebx7 >> 5) & 1);
    info.has_bmi2 = (ebx7 >> 8) & 1;
    info.has_vpclmulqdq = os_avx && ((ecx7 >> 10) & 1);
    const bool avx512f = (ebx7 >> 16) & 1;
    const bool avx512bw = (ebx7 >> 30) & 1;
    const bool avx512vl = (ebx7 >> 31) & 1;
    info.has_avx512 = os_avx512 && avx512f && avx512bw && avx512vl;
  }
}

#endif  // FBME_ARCH_X64

#if defined(__APPLE__)

int SysctlInt(const char* name, int fallback) {
  int value = 0;
  size_t size = sizeof(value);
  if (sysctlbyname(name, &value, &size, nullptr, 0) != 0) return fallback;
  return value;
}

void DetectCores(CpuInfo& info) {
  info.logical_cpus = SysctlInt("hw.logicalcpu", 1);
  const int physical = SysctlInt("hw.physicalcpu", info.logical_cpus);
  // perflevel0 is the fastest core type on Apple Silicon.
  info.performance_cores = SysctlInt("hw.perflevel0.physicalcpu", physical);
  info.efficiency_cores = SysctlInt("hw.perflevel1.physicalcpu", 0);
  uint64_t memory = 0;
  size_t size = sizeof(memory);
  if (sysctlbyname("hw.memsize", &memory, &size, nullptr, 0) == 0) {
    info.physical_memory = memory;
  }
}

#elif defined(_WIN32)

void DetectCores(CpuInfo& info) {
  DWORD length = 0;
  GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &length);
  auto buffer = std::make_unique<uint8_t[]>(length);
  auto* records =
      reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.get());
  int cores = 0;
  int logical = 0;
  int fast = 0;
  BYTE best_class = 0;
  if (GetLogicalProcessorInformationEx(RelationProcessorCore, records,
                                       &length)) {
    // First pass: the highest efficiency class marks the performance cores.
    for (DWORD offset = 0; offset < length;) {
      auto* r = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(
          buffer.get() + offset);
      best_class = std::max(best_class, r->Processor.EfficiencyClass);
      offset += r->Size;
    }
    for (DWORD offset = 0; offset < length;) {
      auto* r = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(
          buffer.get() + offset);
      ++cores;
      if (r->Processor.EfficiencyClass == best_class) ++fast;
      for (WORD g = 0; g < r->Processor.GroupCount; ++g) {
        logical += static_cast<int>(__popcnt64(r->Processor.GroupMask[g].Mask));
      }
      offset += r->Size;
    }
  }
  info.logical_cpus = std::max(logical, 1);
  info.performance_cores = std::max(fast, 1);
  info.efficiency_cores = std::max(cores - fast, 0);
  MEMORYSTATUSEX memory = {};
  memory.dwLength = sizeof(memory);
  if (GlobalMemoryStatusEx(&memory)) info.physical_memory = memory.ullTotalPhys;
}

#else

void DetectCores(CpuInfo& info) {
  const unsigned n = std::thread::hardware_concurrency();
  info.logical_cpus = n == 0 ? 1 : static_cast<int>(n);
  info.performance_cores = info.logical_cpus;
#if defined(_SC_PHYS_PAGES)
  const long pages = sysconf(_SC_PHYS_PAGES);
  const long page_size = sysconf(_SC_PAGESIZE);
  if (pages > 0 && page_size > 0) {
    info.physical_memory =
        static_cast<uint64_t>(pages) * static_cast<uint64_t>(page_size);
  }
#endif
}

#endif

CpuInfo Detect() {
  CpuInfo info;
#if defined(FBME_ARCH_ARM64)
  // NEON is part of the ARM64 baseline. CRC32 and PMULL are present on every
  // Apple Silicon CPU; elsewhere trust what the compiler was told.
  info.has_neon = true;
#if defined(__APPLE__) || defined(__ARM_FEATURE_CRC32)
  info.has_crc32 = true;
#endif
#if defined(__APPLE__) || defined(__ARM_FEATURE_CRYPTO) || \
    defined(__ARM_FEATURE_AES)
  info.has_pmull = true;
#endif
#elif defined(FBME_ARCH_X64)
  DetectX64Features(info);
#endif
  DetectCores(info);
  info.performance_cores = std::max(info.performance_cores, 1);
  return info;
}

}  // namespace

const CpuInfo& GetCpuInfo() {
  static const CpuInfo kInfo = Detect();
  return kInfo;
}

}  // namespace fbme::internal
