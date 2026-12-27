// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Output path checks for folder mode: unsafe names, cleaning, the request
// folder prefix, archive folder names and numbered names.

#include "src/engine/out_path.h"

#include <string>

#include "gtest/gtest.h"

namespace fbme::internal {
namespace {

TEST(OutPathTest, UnsafeComponentsAreRejected) {
  EXPECT_FALSE(IsSafeComponent(""));
  EXPECT_FALSE(IsSafeComponent("."));
  EXPECT_FALSE(IsSafeComponent(".."));
  EXPECT_FALSE(IsSafeComponent("a/b"));
  EXPECT_FALSE(IsSafeComponent("a\\b"));
  EXPECT_FALSE(IsSafeComponent(std::string("a\0b", 3)));
  EXPECT_FALSE(IsSafeComponent(std::string(256, 'x')));
  EXPECT_TRUE(IsSafeComponent(std::string(255, 'x')));
  EXPECT_TRUE(IsSafeComponent("net.sys"));
  EXPECT_TRUE(IsSafeComponent("...a"));
  EXPECT_TRUE(IsSafeComponent("\xC3\xA9t\xC3\xA9.txt"));
}

// Only what can escape the folder is rejected: names that other systems
// reserve are ordinary file names here.
TEST(OutPathTest, OrdinaryNamesAreAccepted) {
  for (const char* name : {"CON", "Nul.txt", "COM1", "a:b", "a?b", "a*b",
                           "trailing.", "trailing "}) {
    EXPECT_TRUE(IsSafeComponent(name)) << name;
  }
}

TEST(OutPathTest, CleanDropsEmptyAndDotParts) {
  std::string out;
  ASSERT_TRUE(CleanOutputPath("a//./b/c.sys", out));
  EXPECT_EQ(out, "a/b/c.sys");
  ASSERT_TRUE(CleanOutputPath("./x", out));
  EXPECT_EQ(out, "x");
  EXPECT_FALSE(CleanOutputPath("a/../b", out));
  EXPECT_FALSE(CleanOutputPath("..", out));
  EXPECT_FALSE(CleanOutputPath("./", out));
  EXPECT_FALSE(CleanOutputPath("", out));
  ASSERT_TRUE(CleanOutputPath("c:/x", out));
  EXPECT_EQ(out, "c:/x");
}

TEST(OutPathTest, PathBelowFolder) {
  EXPECT_EQ(PathBelowFolder("Drivers/x64/net.sys", "drivers/"), "x64/net.sys");
  EXPECT_EQ(PathBelowFolder("drivers/net.sys", ""), "drivers/net.sys");
  EXPECT_EQ(PathBelowFolder("other/net.sys", "drivers/"), "other/net.sys");
  EXPECT_EQ(PathBelowFolder("dri", "drivers/"), "dri");
}

TEST(OutPathTest, ArchiveFolderName) {
  EXPECT_EQ(ArchiveFolderName("/data/in/setup.zip"), "setup");
  EXPECT_EQ(ArchiveFolderName("C:\\in\\pkg.v2.zip"), "pkg.v2");
  EXPECT_EQ(ArchiveFolderName("noext"), "noext");
  EXPECT_EQ(ArchiveFolderName(".hidden"), ".hidden");
  EXPECT_EQ(ArchiveFolderName("/x/...zip"), "archive");
  EXPECT_EQ(ArchiveFolderName("/x/..zip"), "archive");
  EXPECT_EQ(ArchiveFolderName("/x/"), "archive");
}

TEST(OutPathTest, NumberedName) {
  EXPECT_EQ(NumberedName("net.sys", 1), "net (1).sys");
  EXPECT_EQ(NumberedName("a.tar.gz", 2), "a.tar (2).gz");
  EXPECT_EQ(NumberedName("README", 3), "README (3)");
  EXPECT_EQ(NumberedName(".profile", 1), ".profile (1)");
}

TEST(OutPathTest, PathKeyFoldsAsciiOnly) {
  EXPECT_EQ(PathKey("A/B.SYS"), "a/b.sys");
  EXPECT_EQ(PathKey("\xC3\x89"), "\xC3\x89");
}

}  // namespace
}  // namespace fbme::internal
