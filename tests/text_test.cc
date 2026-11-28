// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/core/text.h"

#include <string>

#include "gtest/gtest.h"

namespace fbme::internal {
namespace {

std::string Cp437(const std::string& in) {
  std::string out(MaxUtf8Size(in.size()), '\0');
  out.resize(Cp437ToUtf8(reinterpret_cast<const uint8_t*>(in.data()), in.size(),
                         out.data()));
  return out;
}

std::string Sanitize(const std::string& in) {
  std::string out(MaxUtf8Size(in.size()), '\0');
  out.resize(SanitizeUtf8(reinterpret_cast<const uint8_t*>(in.data()),
                          in.size(), out.data()));
  return out;
}

TEST(TextTest, Cp437ToUtf8) {
  EXPECT_EQ(Cp437("abc/D.txt"), "abc/D.txt");
  EXPECT_EQ(Cp437("\x81"), "\xC3\xBC");      // u with diaeresis.
  EXPECT_EQ(Cp437("\x9A"), "\xC3\x9C");      // U with diaeresis.
  EXPECT_EQ(Cp437("\xE1"), "\xC3\x9F");      // Sharp s.
  EXPECT_EQ(Cp437("\xB0"), "\xE2\x96\x91");  // Light shade, 3 bytes.
}

TEST(TextTest, Cp1252ToUtf8) {
  const std::string in = "\x80\xE9";
  std::string out(MaxUtf8Size(in.size()), '\0');
  out.resize(Cp1252ToUtf8(reinterpret_cast<const uint8_t*>(in.data()),
                          in.size(), out.data()));
  EXPECT_EQ(out, "\xE2\x82\xAC\xC3\xA9");  // Euro sign, e acute.
}

TEST(TextTest, SanitizeUtf8KeepsValidAndReplacesInvalid) {
  EXPECT_EQ(Sanitize("caf\xC3\xA9"), "caf\xC3\xA9");
  EXPECT_EQ(Sanitize("\xF0\x9F\x98\x80"), "\xF0\x9F\x98\x80");
  EXPECT_EQ(Sanitize("a\xFF"
                     "b"),
            "a\xEF\xBF\xBD"
            "b");
  EXPECT_EQ(Sanitize("\xC0\xAF"), "\xEF\xBF\xBD\xEF\xBF\xBD");  // Over-long.
  EXPECT_EQ(Sanitize("\xED\xA0\x80"),
            "\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD");            // Surrogate.
  EXPECT_EQ(Sanitize("\xE2\x82"), "\xEF\xBF\xBD\xEF\xBF\xBD");  // Cut short.
}

TEST(TextTest, IsAscii) {
  const std::string a = "plain ascii text, longer than eight bytes";
  EXPECT_TRUE(IsAscii(reinterpret_cast<const uint8_t*>(a.data()), a.size()));
  const std::string b = a + "\x80";
  EXPECT_FALSE(IsAscii(reinterpret_cast<const uint8_t*>(b.data()), b.size()));
}

TEST(TextTest, DosTime) {
  // 2025-06-15 12:30:10.
  const uint16_t date = (45 << 9) | (6 << 5) | 15;
  const uint16_t time = (12 << 11) | (30 << 5) | 5;
  EXPECT_EQ(DosToUnixTime(date, time), 1749990610);
  EXPECT_EQ(DosToUnixTime(0, 0), 0);  // Unset.
}

TEST(TextTest, FileTime) {
  EXPECT_EQ(FileTimeToUnixTime(116444736000000000ull), 0);
  EXPECT_EQ(FileTimeToUnixTime(116444736000000000ull + 10000000ull * 60), 60);
}

}  // namespace
}  // namespace fbme::internal
