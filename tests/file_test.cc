// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/platform/file.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "gtest/gtest.h"

namespace fbme::internal {
namespace {

class FileTest : public ::testing::Test {
 protected:
  void SetUp() override {
    path_ =
        std::filesystem::temp_directory_path() /
        ("fbme_file_test_" +
         std::string(
             ::testing::UnitTest::GetInstance()->current_test_info()->name()) +
         ".bin");
    data_.resize(100000);
    for (size_t i = 0; i < data_.size(); ++i) {
      data_[i] = static_cast<uint8_t>(i * 31 + 7);
    }
    std::ofstream out(path_, std::ios::binary);
    out.write(reinterpret_cast<const char*>(data_.data()),
              static_cast<std::streamsize>(data_.size()));
  }

  void TearDown() override { std::filesystem::remove(path_); }

  std::filesystem::path path_;
  std::vector<uint8_t> data_;
};

TEST_F(FileTest, ReadsAtOffsets) {
  Result<File> file = File::Open(path_.string());
  ASSERT_TRUE(file.ok());
  EXPECT_EQ(file->size(), data_.size());
  EXPECT_TRUE(file->is_local());

  std::vector<uint8_t> buf(1000);
  Result<size_t> n = file->ReadAt(5000, buf);
  ASSERT_TRUE(n.ok());
  EXPECT_EQ(*n, buf.size());
  EXPECT_TRUE(std::equal(buf.begin(), buf.end(), data_.begin() + 5000));
}

TEST_F(FileTest, ShortReadAtEndAndTruncatedError) {
  Result<File> file = File::Open(path_.string());
  ASSERT_TRUE(file.ok());
  std::vector<uint8_t> buf(1000);
  Result<size_t> n = file->ReadAt(data_.size() - 10, buf);
  ASSERT_TRUE(n.ok());
  EXPECT_EQ(*n, 10u);
  EXPECT_EQ(file->ReadExactAt(data_.size() - 10, buf).code(),
            StatusCode::kTruncated);
  EXPECT_TRUE(file->ReadExactAt(0, buf).ok());
}

TEST_F(FileTest, MissingFileIsIoError) {
  Result<File> file = File::Open(path_.string() + ".missing");
  ASSERT_FALSE(file.ok());
  EXPECT_EQ(file.status().code(), StatusCode::kIo);
  EXPECT_NE(file.status().detail(), 0);
}

TEST_F(FileTest, MapsWholeFile) {
  Result<File> file = File::Open(path_.string());
  ASSERT_TRUE(file.ok());
  Result<MappedFile> map = MappedFile::Map(*file);
  ASSERT_TRUE(map.ok());
  ASSERT_EQ(map->size(), data_.size());
  map->Advise(MappedFile::Access::kRandom);
  map->Prefetch(4096, 8192);
  EXPECT_TRUE(std::equal(data_.begin(), data_.end(), map->data()));
}

}  // namespace
}  // namespace fbme::internal
