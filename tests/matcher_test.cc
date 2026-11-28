// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/engine/matcher.h"

#include <random>
#include <string>

#include "gtest/gtest.h"

namespace fbme::internal {
namespace {

Matcher Make(std::string_view folder, const Match& match,
             bool recursive = true) {
  Result<Matcher> m = Matcher::Create(folder, match, recursive);
  EXPECT_TRUE(m.ok());
  return std::move(m).value();
}

TEST(MatcherTest, FolderPrefixRejectsSiblingFolder) {
  const Matcher m = Make("drivers/", Match::Ext({".sys"}));
  EXPECT_TRUE(m.Matches("drivers/a.sys"));
  EXPECT_FALSE(m.Matches("drivers_old/a.sys"));
  EXPECT_FALSE(m.Matches("other/drivers/a.sys"));
}

TEST(MatcherTest, FolderNormalisation) {
  for (const char* folder : {"drivers/x64", "drivers/x64/", "/drivers//x64/",
                             "drivers\\x64", "./drivers/x64"}) {
    const Matcher m = Make(folder, Match());
    EXPECT_EQ(m.folder(), "drivers/x64/") << folder;
    EXPECT_TRUE(m.Matches("drivers/x64/net.sys")) << folder;
    EXPECT_TRUE(m.Matches("drivers\\x64\\net.sys")) << folder;
    EXPECT_TRUE(m.Matches("/drivers/x64/net.sys")) << folder;
  }
  for (const char* root : {"", "/", ".", "./"}) {
    EXPECT_TRUE(Make(root, Match()).Matches("a/b.txt")) << root;
  }
}

TEST(MatcherTest, CaseInsensitiveByDefault) {
  const Matcher m = Make("Drivers/X64", Match::Ext({".SYS"}));
  EXPECT_TRUE(m.Matches("drivers/x64/net.sys"));
  EXPECT_TRUE(m.Matches("DRIVERS/x64/Net.Sys"));
  const Matcher exact =
      Make("Drivers/X64", Match::Ext({".SYS"}).CaseSensitive());
  EXPECT_FALSE(exact.Matches("drivers/x64/net.sys"));
  EXPECT_TRUE(exact.Matches("Drivers/X64/net.SYS"));
}

TEST(MatcherTest, Extensions) {
  const Matcher m =
      Make("", Match::Ext({"sys", ".inf", ".tar.gz", ".manifestfile"}));
  EXPECT_TRUE(m.Matches("a.sys"));
  EXPECT_TRUE(m.Matches("a.INF"));
  EXPECT_TRUE(m.Matches("x.tar.gz"));
  EXPECT_FALSE(m.Matches("x.gz"));
  EXPECT_TRUE(m.Matches("app.manifestfile"));  // Longer than 8 bytes.
  EXPECT_TRUE(m.Matches("APP.MANIFESTFILE"));
  EXPECT_FALSE(m.Matches("app.xmanifestfil"));
  EXPECT_FALSE(m.Matches("a.sysx"));
  EXPECT_FALSE(m.Matches(".sys"));      // Only an extension, no name.
  EXPECT_FALSE(m.Matches("dir/.sys"));  // Same, inside a folder.
  EXPECT_TRUE(m.Matches("s.sys"));      // Shorter than 8 bytes in total.
}

TEST(MatcherTest, DirectoriesNeverMatch) {
  const Matcher m = Make("", Match());
  EXPECT_FALSE(m.Matches("drivers/"));
  EXPECT_FALSE(m.Matches("drivers\\"));
  EXPECT_FALSE(m.Matches(""));
  EXPECT_FALSE(Make("drivers", Match()).Matches("drivers/"));
}

TEST(MatcherTest, Recursion) {
  const Matcher deep = Make("drivers", Match::Ext({".sys"}), true);
  const Matcher flat = Make("drivers", Match::Ext({".sys"}), false);
  EXPECT_TRUE(deep.Matches("drivers/x64/a.sys"));
  EXPECT_FALSE(flat.Matches("drivers/x64/a.sys"));
  EXPECT_TRUE(flat.Matches("drivers/a.sys"));
  EXPECT_FALSE(Make("", Match(), false).Matches("a/b.txt"));
  EXPECT_TRUE(Make("", Match(), false).Matches("b.txt"));
}

TEST(MatcherTest, ExtensionAndGlobMustBothMatch) {
  const Matcher m = Make("drivers", Match::Ext({".sys"}).Glob({"net*"}));
  EXPECT_TRUE(m.Matches("drivers/x64/net_x64.sys"));
  EXPECT_FALSE(m.Matches("drivers/x64/disk.sys"));
  EXPECT_FALSE(m.Matches("drivers/x64/net.inf"));
  const Matcher p = Make("drivers", Match().PathGlob({"x64/**"}));
  EXPECT_TRUE(p.Matches("drivers/x64/a/b.txt"));
  EXPECT_FALSE(p.Matches("drivers/arm64/b.txt"));
}

TEST(MatcherTest, NonAsciiPatternsNeedUtf8) {
  EXPECT_FALSE(Make("drivers", Match::Ext({".sys"})).needs_utf8());
  const Matcher m = Make(
      "\xC3\x9C"
      "ber",
      Match());  // "Über".
  EXPECT_TRUE(m.needs_utf8());
  EXPECT_TRUE(
      m.Matches("\xC3\x9C"
                "ber/a.txt"));
  // ASCII folding leaves non-ASCII letters alone.
  EXPECT_FALSE(
      m.Matches("\xC3\xBC"
                "ber/a.txt"));
}

TEST(MatcherTest, RejectsInvalidExtensions) {
  EXPECT_FALSE(Matcher::Create("", Match::Ext({""}), true).ok());
  EXPECT_FALSE(Matcher::Create("", Match::Ext({"."}), true).ok());
  EXPECT_FALSE(Matcher::Create("", Match::Ext({".a/b"}), true).ok());
}

// The 64-bit pre-filter must agree with a plain suffix compare on random
// and adversarial names.
TEST(MatcherTest, ExtensionPrefilterAgreesWithReference) {
  const std::vector<std::string> exts = {".sys", ".inf", ".x_y", ".a@[",
                                         ".dll"};
  const Matcher m =
      Make("", Match::Ext({".sys", ".inf", ".x_y", ".a@[", ".dll"}));
  const std::string alphabet = "sySYiInNfFdDlL._@[`{xX_~/\x80\xC3";
  std::mt19937 rng(7);
  auto fold = [](std::string s) {
    for (char& c : s) {
      if (c >= 'A' && c <= 'Z') c = static_cast<char>(c | 0x20);
    }
    return s;
  };
  for (int i = 0; i < 200000; ++i) {
    std::string name;
    const size_t len = rng() % 12;
    for (size_t k = 0; k < len; ++k) name += alphabet[rng() % alphabet.size()];
    bool expected = false;
    const bool dir = !name.empty() && name.back() == '/';
    for (const std::string& e : exts) {
      if (name.size() > e.size() &&
          fold(name.substr(name.size() - e.size())) == e &&
          name[name.size() - e.size() - 1] != '/' &&
          name[name.size() - e.size() - 1] != '\\') {
        expected = true;
      }
    }
    std::string trimmed = name;
    while (!trimmed.empty() && (trimmed[0] == '/' || trimmed[0] == '\\')) {
      trimmed.erase(0, 1);
    }
    if (dir || trimmed.empty()) expected = false;
    ASSERT_EQ(m.Matches(name), expected) << name;
  }
}

}  // namespace
}  // namespace fbme::internal
