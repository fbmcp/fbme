// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Output path checks for folder mode: unsafe names, cleaning, the request
// folder prefix, archive folder names and numbered names.

#include "src/engine/out_path.h"

#include <string>

#include "gtest/gtest.h"

namespace fbme::internal {
namespace {

TEST(OutPathTest, UnsafeComponentsAreRejectedEverywhere) {
  for (const bool windows : {false, true}) {
    EXPECT_FALSE(IsSafeComponent("", windows));
    EXPECT_FALSE(IsSafeComponent(".", windows));
    EXPECT_FALSE(IsSafeComponent("..", windows));
    EXPECT_FALSE(IsSafeComponent("a/b", windows));
    EXPECT_FALSE(IsSafeComponent("a\\b", windows));
    EXPECT_FALSE(IsSafeComponent(std::string("a\0b", 3), windows));
    EXPECT_FALSE(IsSafeComponent(std::string(256, 'x'), windows));
    EXPECT_TRUE(IsSafeComponent(std::string(255, 'x'), windows));
    EXPECT_TRUE(IsSafeComponent("net.sys", windows));
    EXPECT_TRUE(IsSafeComponent("...a", windows));
    EXPECT_TRUE(IsSafeComponent("\xC3\xA9t\xC3\xA9.txt", windows));
  }
}

TEST(OutPathTest, WindowsRulesRejectDevicesAndReservedCharacters) {
  for (const char* name :
       {"CON", "con", "Nul.txt", "aux.tar.gz", "COM1", "lpt9.log",
        "com\xC2\xB9", "CON .txt", "a:b", "a<b", "a>b", "a\"b", "a|b", "a?b",
        "a*b", "a\x01", "trailing.", "trailing "}) {
    EXPECT_FALSE(IsSafeComponent(name, true)) << name;
    // POSIX only rejects what can escape the folder.
    if (std::string(name) != "a\x01") {
      EXPECT_TRUE(IsSafeComponent(name, false)) << name;
    }
  }
  for (const char* name :
       {"CONSOLE", "con1", "COM", "COM10", "lpt", "nul_", "x.con", "a.b"}) {
    EXPECT_TRUE(IsSafeComponent(name, true)) << name;
  }
}

TEST(OutPathTest, CleanDropsEmptyAndDotParts) {
  std::string out;
  ASSERT_TRUE(CleanOutputPath("a//./b/c.sys", false, out));
  EXPECT_EQ(out, "a/b/c.sys");
  ASSERT_TRUE(CleanOutputPath("./x", false, out));
  EXPECT_EQ(out, "x");
  EXPECT_FALSE(CleanOutputPath("a/../b", false, out));
  EXPECT_FALSE(CleanOutputPath("..", false, out));
  EXPECT_FALSE(CleanOutputPath("./", false, out));
  EXPECT_FALSE(CleanOutputPath("", false, out));
  EXPECT_FALSE(CleanOutputPath("c:/x", true, out));
  ASSERT_TRUE(CleanOutputPath("c:/x", false, out));
  EXPECT_EQ(out, "c:/x");
}

TEST(OutPathTest, PathBelowFolder) {
  EXPECT_EQ(PathBelowFolder("Drivers/x64/net.sys", "drivers/"), "x64/net.sys");
  EXPECT_EQ(PathBelowFolder("drivers/net.sys", ""), "drivers/net.sys");
  EXPECT_EQ(PathBelowFolder("other/net.sys", "drivers/"), "other/net.sys");
  EXPECT_EQ(PathBelowFolder("dri", "drivers/"), "dri");
}

TEST(OutPathTest, ArchiveFolderName) {
  EXPECT_EQ(ArchiveFolderName("/data/in/setup.zip", false), "setup");
  EXPECT_EQ(ArchiveFolderName("C:\\in\\pkg.v2.zip", false), "pkg.v2");
  EXPECT_EQ(ArchiveFolderName("noext", false), "noext");
  EXPECT_EQ(ArchiveFolderName(".hidden", false), ".hidden");
  EXPECT_EQ(ArchiveFolderName("/x/...zip", false), "archive");
  EXPECT_EQ(ArchiveFolderName("/x/..zip", false), "archive");
  EXPECT_EQ(ArchiveFolderName("/x/CON.zip", true), "archive");
  EXPECT_EQ(ArchiveFolderName("/x/", false), "archive");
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
