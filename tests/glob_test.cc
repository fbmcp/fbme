// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/engine/glob.h"

#include "gtest/gtest.h"

namespace fbme::internal {
namespace {

TEST(GlobTest, NameWildcards) {
  EXPECT_TRUE(GlobMatch("net*", "net.sys", true));
  EXPECT_TRUE(GlobMatch("*.sys", "net.sys", true));
  EXPECT_TRUE(GlobMatch("n?t.*", "net.sys", true));
  EXPECT_TRUE(GlobMatch("*", "", true));
  EXPECT_TRUE(GlobMatch("*x*y*z*", "axbyczd", true));
  EXPECT_FALSE(GlobMatch("*x*y*z*", "axbycd", true));
  EXPECT_FALSE(GlobMatch("net", "net.sys", true));
  EXPECT_FALSE(GlobMatch("?", "", true));
}

TEST(GlobTest, NameClasses) {
  EXPECT_TRUE(GlobMatch("[nm]et.sys", "met.sys", true));
  EXPECT_TRUE(GlobMatch("[a-z]et.sys", "net.sys", true));
  EXPECT_FALSE(GlobMatch("[!n]et.sys", "net.sys", true));
  EXPECT_TRUE(GlobMatch("[^n]et.sys", "pet.sys", true));
  EXPECT_TRUE(GlobMatch("[]]x", "]x", true));
  EXPECT_TRUE(GlobMatch("[x", "[x", true));  // Unterminated: literal '['.
}

TEST(GlobTest, CaseFolding) {
  EXPECT_TRUE(GlobMatch("NET*.SYS", "net_x64.sys", false));
  EXPECT_FALSE(GlobMatch("NET*.SYS", "net_x64.sys", true));
  EXPECT_TRUE(GlobMatch("[A-Z]et", "net", false));
}

TEST(GlobTest, PathMode) {
  EXPECT_TRUE(PathGlobMatch("x64/*.sys", "x64/net.sys", true));
  EXPECT_FALSE(PathGlobMatch("*.sys", "x64/net.sys", true));
  EXPECT_TRUE(PathGlobMatch("**/*.sys", "x64/sub/net.sys", true));
  EXPECT_TRUE(PathGlobMatch("**/*.sys", "net.sys", true));  // Zero folders.
  EXPECT_TRUE(PathGlobMatch("x64/**/net.sys", "x64/net.sys", true));
  EXPECT_TRUE(PathGlobMatch("x64/**/net.sys", "x64/a/b/net.sys", true));
  EXPECT_FALSE(PathGlobMatch("x64/?et.sys", "x64/a/et.sys", true));
  EXPECT_TRUE(PathGlobMatch("**", "a/b/c", true));
  EXPECT_TRUE(PathGlobMatch("x64/*.sys", "x64\\net.sys", true));
  EXPECT_TRUE(PathGlobMatch("X64/**", "x64/a/b", false));
}

TEST(GlobTest, PathModeHasNoExponentialBlowUp) {
  const std::string text(4000, 'a');
  EXPECT_FALSE(PathGlobMatch("**a**a**a**a**a**a**a**b", text, true));
  EXPECT_FALSE(GlobMatch("*a*a*a*a*a*a*a*b", text, true));
}

}  // namespace
}  // namespace fbme::internal
