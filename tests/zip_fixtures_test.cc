// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Real archives made by Info-ZIP and Python (testdata/zip/make_fixtures.py).
// They share one file tree, so every fixture must give the same matches.

#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "libdeflate.h"

#include "fbme/fbme.h"

namespace fbme {
namespace {

std::string Fixture(const std::string& name) {
  return std::string(FBME_TESTDATA_DIR) + "/zip/" + name;
}

std::vector<uint8_t> ReadAll(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

class ZipFixtureTest : public ::testing::TestWithParam<const char*> {};

TEST_P(ZipFixtureTest, SameMatchesAndReadableLocations) {
  const std::string path = Fixture(GetParam());
  const std::vector<uint8_t> bytes = ReadAll(path);
  ASSERT_FALSE(bytes.empty()) << path;

  Context ctx;
  Request req;
  req.archives = {path};
  req.kind = ArchiveKind::kZip;
  req.folder = "drivers/x64";
  req.match = Match::Ext({".sys", ".inf"});
  const Manifest m = Extract(ctx, req);

  std::map<std::string, uint64_t> got;
  for (const FileRecord& r : m) {
    ASSERT_EQ(r.type, RecordType::kFile) << StatusCodeName(r.status.code());
    ASSERT_TRUE(r.status.ok()) << r.path;
    got[std::string(r.path)] = r.uncompressed_size;

    // Read the bytes through the location, as a client library would.
    ASSERT_EQ(r.location.ranges.size(), 1u);
    const ByteRange range = r.location.ranges[0];
    ASSERT_LE(range.offset + range.length, bytes.size());
    std::string data(r.uncompressed_size, '\0');
    if (r.location.kind == LocationKind::kPhysicalRaw) {
      data.assign(reinterpret_cast<const char*>(bytes.data() + range.offset),
                  range.length);
    } else {
      ASSERT_EQ(r.method, Method::kDeflate);
      libdeflate_decompressor* d = libdeflate_alloc_decompressor();
      ASSERT_EQ(libdeflate_deflate_decompress(d, bytes.data() + range.offset,
                                              range.length, data.data(),
                                              data.size(), nullptr),
                LIBDEFLATE_SUCCESS);
      libdeflate_free_decompressor(d);
    }
    EXPECT_EQ(libdeflate_crc32(0, data.data(), data.size()), r.crc32) << r.path;
  }
  const std::map<std::string, uint64_t> expected = {
      {"drivers/x64/net.sys", 3000},
      {"drivers/x64/NET.INF", 660},
      {"drivers/x64/sub/deep.sys", 5000},
  };
  EXPECT_EQ(got, expected);
}

TEST_P(ZipFixtureTest, RootExtensionQueryFindsEmptyFiles) {
  Context ctx;
  Request req;
  req.archives = {Fixture(GetParam())};
  req.match = Match::Ext({".sys"});
  const Manifest m = Extract(ctx, req);
  std::set<std::string> paths;
  for (const FileRecord& r : m) paths.emplace(r.path);
  EXPECT_EQ(paths, (std::set<std::string>{
                       "drivers/x64/net.sys", "drivers/x64/sub/deep.sys",
                       "drivers_old/x64/old.sys", "drivers/arm64/net.sys",
                       "empty.sys"}));
}

INSTANTIATE_TEST_SUITE_P(Fixtures, ZipFixtureTest,
                         ::testing::Values("infozip_deflate.zip",
                                           "python_stored.zip",
                                           "python_deflate_zip64.zip",
                                           "prepended_stub.zip"));

}  // namespace
}  // namespace fbme
