// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Formats named by Request::format / inner_format, and the format name on
// every record (FileRecord::format, InnerArchive::format, JSON, CSV, C).

#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "tests/cab_builder.h"
#include "tests/zip_builder.h"

#include "fbme/fbme.h"
#include "fbme/fbme_c.h"

namespace fbme {
namespace {

using testing::CabBuilder;
using testing::CabCompression;
using testing::CabFolderSpec;
using testing::ZipBuilder;

std::string AsString(const std::vector<uint8_t>& v) {
  return std::string(v.begin(), v.end());
}

// An archive with two matching files and one that does not match.
std::string InnerZip(const std::string& tag) {
  return AsString(ZipBuilder::Build({
      {.name = "drivers/x64/a.sys", .data = "stored " + tag},
      {.name = "drivers/x64/b.sys",
       .data = std::string(5000, 'b') + tag,
       .method = 8},
      {.name = "drivers/x64/c.txt", .data = "not matched"},
  }));
}

std::string InnerCab(const std::string& tag) {
  CabFolderSpec f;
  f.compression = CabCompression::kMszip;
  f.files = {
      {.name = "drivers\\x64\\a.sys", .data = "stored " + tag},
      {.name = "drivers\\x64\\b.sys", .data = std::string(5000, 'b') + tag},
      {.name = "drivers\\x64\\c.txt", .data = "not matched"}};
  return AsString(CabBuilder::Build({f}));
}

// The same inner archive twice: stored (read in place) and compressed
// (decoded into memory).
std::vector<uint8_t> OuterZip(const std::string& inner_ext,
                              const std::string& one, const std::string& two) {
  return ZipBuilder::Build({
      {.name = "p/one" + inner_ext, .data = one},
      {.name = "p/two" + inner_ext, .data = two, .method = 8},
      {.name = "readme.txt", .data = "x"},
  });
}

std::vector<uint8_t> OuterCab(const std::string& inner_ext,
                              const std::string& one, const std::string& two) {
  CabFolderSpec stored;
  stored.compression = CabCompression::kNone;
  stored.files = {{.name = "p\\one" + inner_ext, .data = one}};
  CabFolderSpec packed;
  packed.compression = CabCompression::kMszip;
  packed.files = {{.name = "p\\two" + inner_ext, .data = two},
                  {.name = "readme.txt", .data = "x"}};
  return CabBuilder::Build({stored, packed});
}

Request MakeRequest(const std::vector<uint8_t>& input, Output output) {
  Request req;
  req.archives = {ArchiveInput::FromMemory("in.bin", input)};
  req.folder = "drivers/x64";
  req.match = Match::Ext({".sys"});
  req.output = std::move(output);
  return req;
}

struct Case {
  ArchiveKind kind;
  const char* format;
  const char* inner_format;
  std::vector<uint8_t> input;
};

std::vector<Case> Cases() {
  return {
      {ArchiveKind::kZip, "zip", "",
       ZipBuilder::Build({
           {.name = "drivers/x64/a.sys", .data = "a"},
       })},
      {ArchiveKind::kCab, "cab", "",
       CabBuilder::Build(
           {{.compression = CabCompression::kMszip,
             .files = {{.name = "drivers\\x64\\a.sys", .data = "a"}}}})},
      {ArchiveKind::kZipWithCab, "zip", "cab",
       OuterZip(".cab", InnerCab("1"), InnerCab("2"))},
      {ArchiveKind::kCabWithZip, "cab", "zip",
       OuterCab(".zip", InnerZip("1"), InnerZip("2"))},
      {ArchiveKind::kCabWithCab, "cab", "cab",
       OuterCab(".cab", InnerCab("1"), InnerCab("2"))},
  };
}

TEST(FormatTest, NamesGiveTheSameResultsAsKinds) {
  Context ctx;
  for (const Case& c : Cases()) {
    SCOPED_TRACE(std::string(c.format) + "/" + c.inner_format);
    Request by_kind = MakeRequest(c.input, Output::Locations());
    by_kind.kind = c.kind;
    Request by_name = MakeRequest(c.input, Output::Locations());
    by_name.kind = ArchiveKind::kCab;  // Ignored: format is set.
    by_name.format = c.format;
    by_name.inner_format = c.inner_format;
    const Manifest a = Extract(ctx, by_kind);
    const Manifest b = Extract(ctx, by_name);
    ASSERT_TRUE(a.status().ok());
    EXPECT_GT(a.Summary().files_ok, 0u);
    EXPECT_EQ(a.ToJson(), b.ToJson());
    EXPECT_EQ(a.ToCsv(), b.ToCsv());
  }
}

TEST(FormatTest, RecordsCarryTheirFormat) {
  Context ctx;
  // Files of a CAB inside a ZIP: the CAB's format; the inner archive too.
  // Memory inputs are not copied: keep the bytes alive.
  const std::vector<uint8_t> outer =
      OuterZip(".cab", InnerCab("1"), InnerCab("2"));
  Request req = MakeRequest(outer, Output::Locations());
  req.kind = ArchiveKind::kZipWithCab;
  Manifest m = Extract(ctx, req);
  ASSERT_EQ(m.size(), 4u);
  for (const FileRecord& r : m) {
    EXPECT_TRUE(r.status.ok());
    EXPECT_EQ(r.format, "cab");
    EXPECT_EQ(r.archive_kind, DetectedKind::kCab);
    ASSERT_NE(r.inner, nullptr);
    EXPECT_EQ(r.inner->format, "cab");
    EXPECT_EQ(r.inner->kind, DetectedKind::kCab);
  }

  // An outer archive with no inner archive: the outer format.
  const auto plain = ZipBuilder::Build({{.name = "a.txt", .data = "x"}});
  req = MakeRequest(plain, Output::Locations());
  req.format = "zip";
  req.inner_format = "cab";
  m = Extract(ctx, req);
  ASSERT_EQ(m.size(), 1u);
  EXPECT_EQ(m[0].status.code(), StatusCode::kNoInnerArchive);
  EXPECT_EQ(m[0].format, "zip");

  // The wrong format: the record names what the input really is.
  req = MakeRequest(plain, Output::Locations());
  req.format = "cab";
  m = Extract(ctx, req);
  ASSERT_EQ(m.size(), 1u);
  EXPECT_EQ(m[0].status.code(), StatusCode::kSkippedKindMismatch);
  EXPECT_EQ(m[0].format, "zip");
  EXPECT_EQ(m[0].archive_kind, DetectedKind::kZip);

  // Not an archive at all: no format.
  const std::vector<uint8_t> junk(100, 'j');
  req = MakeRequest(junk, Output::Locations());
  m = Extract(ctx, req);
  ASSERT_EQ(m.size(), 1u);
  EXPECT_EQ(m[0].status.code(), StatusCode::kBadSignature);
  EXPECT_EQ(m[0].format, "");
  EXPECT_EQ(m[0].archive_kind, DetectedKind::kUnknown);
}

// A pair no ArchiveKind offers: ZIPs inside a ZIP.
TEST(FormatTest, ZipInsideZip) {
  const std::string one = InnerZip("1");
  const std::string two = InnerZip("2");
  const std::vector<uint8_t> outer = OuterZip(".zip", one, two);
  Context ctx;

  // Bytes, in whole files and in small pieces.
  for (const CallbackOptions& options :
       {CallbackOptions{},
        CallbackOptions{
            .parallel = false, .whole_file = false, .chunk_size = 1000}}) {
    std::mutex mutex;
    std::map<std::string, std::string> got;
    Request req = MakeRequest(
        outer, Output::Callback(
                   [&](const FileRecord& r, const Chunk& c) {
                     std::lock_guard<std::mutex> lock(mutex);
                     EXPECT_EQ(r.format, "zip");
                     got[std::string(r.inner->path) + "|" + std::string(r.path)]
                         .append(reinterpret_cast<const char*>(c.data.data()),
                                 c.data.size());
                   },
                   options));
    req.format = "zip";
    req.inner_format = "zip";
    const Manifest m = Extract(ctx, req);
    ASSERT_TRUE(m.status().ok());
    EXPECT_EQ(m.Summary().files_ok, 4u);
    const std::map<std::string, std::string> want = {
        {"p/one.zip|drivers/x64/a.sys", "stored 1"},
        {"p/one.zip|drivers/x64/b.sys", std::string(5000, 'b') + "1"},
        {"p/two.zip|drivers/x64/a.sys", "stored 2"},
        {"p/two.zip|drivers/x64/b.sys", std::string(5000, 'b') + "2"},
    };
    EXPECT_EQ(got, want);
  }

  // Locations: the stored inner ZIP is read in place, so its stored file is
  // a plain range of the outer file; the deflated one is kNested.
  Request req = MakeRequest(outer, Output::Locations());
  req.format = "zip";
  req.inner_format = "zip";
  const Manifest m = Extract(ctx, req);
  ASSERT_EQ(m.size(), 4u);
  for (const FileRecord& r : m) {
    ASSERT_TRUE(r.status.ok());
    ASSERT_NE(r.inner, nullptr);
    if (r.inner->path == "p/one.zip") {
      EXPECT_NE(r.location.kind, LocationKind::kNested);
      if (r.path == "drivers/x64/a.sys") {
        ASSERT_EQ(r.location.kind, LocationKind::kPhysicalRaw);
        const ByteRange range = r.location.ranges[0];
        EXPECT_EQ(std::string(reinterpret_cast<const char*>(outer.data()) +
                                  range.offset,
                              range.length),
                  "stored 1");
      }
    } else {
      EXPECT_EQ(r.inner->path, "p/two.zip");
      EXPECT_EQ(r.location.kind, LocationKind::kNested);
    }
  }
}

TEST(FormatTest, UnknownNamesAreRejected) {
  Context ctx;
  const auto zip = ZipBuilder::Build({{.name = "a.sys", .data = "x"}});
  for (const auto& [format, inner] :
       std::vector<std::pair<std::string, std::string>>{
           {"7z", ""}, {"", "cab"}, {"zip", "rar"}, {"ZIP", ""}}) {
    SCOPED_TRACE(format);
    SCOPED_TRACE(inner);
    Request req = MakeRequest(zip, Output::Locations());
    req.format = format;
    req.inner_format = inner;
    EXPECT_EQ(Extract(ctx, req).status().code(), StatusCode::kInvalidArgument);
  }
}

TEST(FormatTest, JsonAndCsv) {
  Context ctx;
  // Memory inputs are not copied: keep the bytes alive.
  const std::vector<uint8_t> outer =
      OuterZip(".cab", InnerCab("1"), InnerCab("2"));
  Request req = MakeRequest(outer, Output::Locations());
  req.kind = ArchiveKind::kZipWithCab;
  const Manifest m = Extract(ctx, req);
  const std::string json = m.ToJson();
  EXPECT_NE(json.find("\"archive_kind\":\"cab\",\"format\":\"cab\""),
            std::string::npos);
  EXPECT_NE(json.find("\"kind\":\"cab\",\"format\":\"cab\""),
            std::string::npos);
  const std::string csv = m.ToCsv();
  const std::string header = csv.substr(0, csv.find('\n') + 1);
  EXPECT_TRUE(header.ends_with(",inner_archive,format,inner_archive_format\n"))
      << header;
  EXPECT_NE(csv.find(",p/one.cab,cab,cab\n"), std::string::npos);
}

TEST(FormatTest, FromC) {
  const std::vector<uint8_t> zip =
      OuterZip(".cab", InnerCab("1"), InnerCab("2"));
  fbme_context* ctx = nullptr;
  ASSERT_EQ(fbme_context_create(nullptr, &ctx), FBME_OK);
  const std::string path = ::testing::TempDir() + "fbme_format_c.zip";
  FILE* f = std::fopen(path.c_str(), "wb");
  ASSERT_NE(f, nullptr);
  std::fwrite(zip.data(), 1, zip.size(), f);
  std::fclose(f);
  const char* archives[] = {path.c_str()};
  const char* exts[] = {".sys"};
  fbme_request req = {};
  req.size = sizeof(req);
  req.archives = archives;
  req.archive_count = 1;
  req.kind = 99;  // Ignored: format is set.
  req.format = "zip";
  req.inner_format = "cab";
  req.folder = "drivers/x64";
  req.extensions = exts;
  req.extension_count = 1;
  req.recursive = 1;
  fbme_manifest* m = nullptr;
  ASSERT_EQ(fbme_extract(ctx, &req, &m), FBME_OK);
  ASSERT_EQ(fbme_manifest_count(m), 4u);
  fbme_file_record r = {};
  r.size = sizeof(r);
  ASSERT_EQ(fbme_manifest_get(m, 0, &r), FBME_OK);
  EXPECT_EQ(r.status, FBME_OK);
  EXPECT_STREQ(r.format, "cab");
  EXPECT_STREQ(r.inner_archive_format, "cab");
  EXPECT_EQ(r.archive_kind, 2);
  fbme_manifest_free(m);

  req.format = "nope";
  EXPECT_EQ(fbme_extract(ctx, &req, &m), FBME_INVALID_ARGUMENT);
  req.format = nullptr;  // Back to kind, which is out of range.
  EXPECT_EQ(fbme_extract(ctx, &req, &m), FBME_INVALID_ARGUMENT);
  fbme_context_destroy(ctx);
  std::remove(path.c_str());
}

}  // namespace
}  // namespace fbme
