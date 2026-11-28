// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/core/caps.h"

#include "gtest/gtest.h"

namespace fbme::internal {
namespace {

CpuInfo Cpu(int performance_cores) {
  CpuInfo cpu;
  cpu.performance_cores = performance_cores;
  return cpu;
}

TEST(CapsTest, DefaultsFollowPerformanceCoresUpToEight) {
  EXPECT_EQ(ResolveCaps(0, 0, 0, 0, Cpu(4)).threads, 4);  // Apple M4.
  EXPECT_EQ(ResolveCaps(0, 0, 0, 0, Cpu(24)).threads, 8);
  const Caps caps = ResolveCaps(0, 0, 0, 0, Cpu(4));
  EXPECT_EQ(caps.open_archives, 8);
  EXPECT_EQ(caps.active_archives, 4);
  EXPECT_EQ(caps.inner_archives, 4);
  EXPECT_FALSE(caps.clamped);
}

TEST(CapsTest, ClampsToHardMaximums) {
  const Caps caps = ResolveCaps(100, 100, 100, 100, Cpu(4));
  EXPECT_EQ(caps.threads, 16);
  EXPECT_EQ(caps.open_archives, 16);
  EXPECT_EQ(caps.active_archives, 8);
  EXPECT_EQ(caps.inner_archives, 8);
  EXPECT_TRUE(caps.clamped);
}

TEST(CapsTest, ExplicitValuesWithinLimitsAreKept) {
  const Caps caps = ResolveCaps(16, 12, 6, 2, Cpu(4));
  EXPECT_EQ(caps.threads, 16);
  EXPECT_EQ(caps.open_archives, 12);
  EXPECT_EQ(caps.active_archives, 6);
  EXPECT_EQ(caps.inner_archives, 2);
  EXPECT_FALSE(caps.clamped);
}

TEST(CapsTest, ActiveNeverExceedsOpen) {
  Caps caps = ResolveCaps(0, 2, 0, 0, Cpu(4));
  EXPECT_EQ(caps.active_archives, 2);
  EXPECT_FALSE(caps.clamped);  // Only a default was lowered.
  caps = ResolveCaps(0, 2, 6, 0, Cpu(4));
  EXPECT_EQ(caps.active_archives, 2);
  EXPECT_TRUE(caps.clamped);
}

TEST(CapsTest, DetectedCpuHasAtLeastOneCore) {
  const CpuInfo& cpu = GetCpuInfo();
  EXPECT_GE(cpu.performance_cores, 1);
  EXPECT_GE(cpu.logical_cpus, cpu.performance_cores);
#if defined(__aarch64__) && defined(__APPLE__)
  EXPECT_TRUE(cpu.has_neon);
  EXPECT_TRUE(cpu.has_crc32);
  EXPECT_TRUE(cpu.has_pmull);
#endif
}

TEST(CapsTest, CpuLimitLowersThreads) {
  CpuInfo cpu = Cpu(4);
  cpu.logical_cpus = 4;
  // No limit: threads as given, no pacing.
  CpuLimit l = ApplyCpuLimit(8, 100, cpu);
  EXPECT_EQ(l.threads, 8);
  EXPECT_EQ(l.busy_cores, 0.0);
  // 90% of 4 cores is 3.6: 4 threads, paced.
  l = ApplyCpuLimit(4, 90, cpu);
  EXPECT_EQ(l.threads, 4);
  EXPECT_EQ(l.percent, 90);
  EXPECT_DOUBLE_EQ(l.busy_cores, 3.6);
  l = ApplyCpuLimit(8, 50, cpu);
  EXPECT_EQ(l.threads, 2);
  EXPECT_DOUBLE_EQ(l.busy_cores, 2.0);
  EXPECT_EQ(ApplyCpuLimit(4, 1, cpu).threads, 1);
  // Fewer threads than the limit allows: kept.
  EXPECT_EQ(ApplyCpuLimit(2, 75, cpu).threads, 2);
  // 0 and negative mean 100; above 100 is clamped.
  EXPECT_EQ(ApplyCpuLimit(4, 0, cpu).percent, 100);
  EXPECT_EQ(ApplyCpuLimit(4, -1, cpu).percent, 100);
  EXPECT_EQ(ApplyCpuLimit(4, 300, cpu).percent, 100);
}

}  // namespace
}  // namespace fbme::internal
