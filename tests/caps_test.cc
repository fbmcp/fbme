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

}  // namespace
}  // namespace fbme::internal
