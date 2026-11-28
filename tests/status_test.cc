// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "fbme/status.h"

#include <memory>
#include <string>

#include "gtest/gtest.h"

#include "fbme/fbme.h"

namespace fbme {
namespace {

TEST(StatusTest, DefaultIsOk) {
  Status s;
  EXPECT_TRUE(s.ok());
  EXPECT_EQ(s.code(), StatusCode::kOk);
  EXPECT_EQ(StatusCodeName(s.code()), "Ok");
}

TEST(StatusTest, CarriesCodeAndDetail) {
  Status s(StatusCode::kIo, 2);
  EXPECT_FALSE(s.ok());
  EXPECT_EQ(s.detail(), 2);
  EXPECT_EQ(StatusCodeName(StatusCode::kCrcMismatch), "CrcMismatch");
  EXPECT_EQ(StatusCodeName(StatusCode::kDirectoryMismatch),
            "DirectoryMismatch");
}

TEST(ResultTest, HoldsValueOrStatus) {
  Result<std::string> good = std::string("abc");
  ASSERT_TRUE(good.ok());
  EXPECT_EQ(*good, "abc");
  EXPECT_EQ(good->size(), 3u);

  Result<std::string> bad = Status(StatusCode::kTruncated);
  EXPECT_FALSE(bad.ok());
  EXPECT_EQ(bad.status().code(), StatusCode::kTruncated);
}

TEST(ResultTest, WorksWithMoveOnlyTypes) {
  Result<std::unique_ptr<int>> r = std::make_unique<int>(7);
  std::unique_ptr<int> p = std::move(r).value();
  EXPECT_EQ(*p, 7);
}

TEST(VersionTest, MatchesConstants) {
  EXPECT_EQ(Version(), std::to_string(kVersionMajor) + "." +
                           std::to_string(kVersionMinor) + "." +
                           std::to_string(kVersionPatch));
}

}  // namespace
}  // namespace fbme
