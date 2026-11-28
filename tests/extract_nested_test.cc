// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// End-to-end tests of the nested kinds: kZipWithCab, kCabWithZip and
// kCabWithCab, with
// inner archives read in place (stored in one piece) or decoded into
// memory, in all three output modes.

#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "libdeflate.h"
#include "tests/cab_builder.h"
#include "tests/zip_builder.h"

#include "fbme/fbme.h"
#include "fbme/fbme_c.h"

namespace fbme {
namespace {

namespace fs = std::filesystem;
using testing::CabBuilder;
using testing::CabCompression;
using testing::CabFileSpec;
using testing::CabFolderSpec;
using testing::ZipBuilder;
using testing::ZipEntrySpec;

std::string Text(size_t n, uint32_t seed) {
  static constexpr const char* kWords[] = {"driver ", "net ", "sys ", "x64 ",
                                           "inf ",    "\r\n", "cab ", "zip "};
  std::mt19937 rng(seed);
  std::string s;
  while (s.size() < n) s += kWords[rng() % 8];
  s.resize(n);
  return s;
}

std::string AsString(const std::vector<uint8_t>& v) {
  return std::string(v.begin(), v.end());
}

std::vector<CabFileSpec> CabFiles(uint32_t seed) {
  return {{.name = "drivers\\x64\\net.sys", .data = Text(50000, seed)},
          {.name = "drivers\\x64\\net.inf", .data = Text(900, seed + 1)},
          {.name = "drivers\\x64\\small.sys", .data = Text(300, seed + 2)},
          {.name = "other\\skip.sys", .data = "no"}};
}

std::string MakeCab(CabCompression c, uint32_t seed) {
  CabFolderSpec f;
  f.compression = c;
  f.files = CabFiles(seed);
  f.lzx.window_bits = 16;
  return AsString(CabBuilder::Build({f}));
}

Request NestedRequest(ArchiveKind kind, const std::vector<uint8_t>& outer,
                      Output output) {
  Request req;
  req.kind = kind;
  req.archives = {ArchiveInput::FromMemory("outer.bin", outer)};
  req.folder = "drivers/x64";
  req.match = Match::Ext({".sys"});
  req.output = std::move(output);
  return req;
}

struct Collector {
  std::mutex mutex;
  std::map<std::string, std::string> data;  // "inner|path" -> bytes.
  CallbackAction Add(const FileRecord& r, const Chunk& c) {
    std::lock_guard<std::mutex> lock(mutex);
    EXPECT_NE(r.inner, nullptr);
    const std::string key =
        std::string(r.inner != nullptr ? r.inner->path : "") + "|" +
        std::string(r.path);
    data[key].append(reinterpret_cast<const char*>(c.data.data()),
                     c.data.size());
    return CallbackAction::kContinue;
  }
};

std::map<std::string, std::string> Delivered(ArchiveKind kind,
                                             const std::vector<uint8_t>& outer,
                                             CallbackOptions options = {}) {
  Context ctx;
  Collector c;
  const Manifest m = Extract(
      ctx, NestedRequest(
               kind, outer,
               Output::Callback([&](const FileRecord& r,
                                    const Chunk& ch) { return c.Add(r, ch); },
                                options)));
  for (const FileRecord& r : m) {
    EXPECT_TRUE(r.status.ok())
        << r.path << " " << StatusCodeName(r.status.code());
  }
  return c.data;
}

// The expected files of CabFiles(seed) in a CAB at `inner`.
void AddExpected(std::map<std::string, std::string>& want,
                 const std::string& inner, uint32_t seed) {
  const auto files = CabFiles(seed);
  want[inner + "|drivers/x64/net.sys"] = files[0].data;
  want[inner + "|drivers/x64/small.sys"] = files[2].data;
}

TEST(ExtractNestedTest, ZipWithCabStoredAndDeflated) {
  for (const CabCompression c :
       {CabCompression::kNone, CabCompression::kMszip, CabCompression::kLzx}) {
    SCOPED_TRACE(static_cast<int>(c));
    const std::vector<uint8_t> zip = ZipBuilder::Build({
        {.name = "drivers/x64/direct.sys", .data = "never matched"},
        {.name = "payload/a.cab", .data = MakeCab(c, 1)},  // Stored.
        {.name = "payload/b.CAB",
         .data = MakeCab(c, 2),
         .method = 8},  // Deflated.
        {.name = "readme.txt", .data = "x"},
    });
    std::map<std::string, std::string> want;
    AddExpected(want, "payload/a.cab", 1);
    AddExpected(want, "payload/b.CAB", 2);
    EXPECT_EQ(Delivered(ArchiveKind::kZipWithCab, zip), want);
    EXPECT_EQ(
        Delivered(ArchiveKind::kZipWithCab, zip,
                  {.parallel = false, .whole_file = false, .chunk_size = 4096}),
        want);
  }
}

TEST(ExtractNestedTest, LocationsFoldOrNest) {
  const std::string stored_cab = MakeCab(CabCompression::kNone, 3);
  const std::vector<uint8_t> zip = ZipBuilder::Build({
      {.name = "a.cab", .data = stored_cab},
      {.name = "b.cab", .data = MakeCab(CabCompression::kNone, 4), .method = 8},
  });
  Context ctx;
  const Manifest m = Extract(
      ctx, NestedRequest(ArchiveKind::kZipWithCab, zip, Output::Locations()));
  ASSERT_EQ(m.size(), 4u);
  const auto files3 = CabFiles(3);
  const auto files4 = CabFiles(4);
  for (const FileRecord& r : m) {
    ASSERT_TRUE(r.status.ok());
    ASSERT_NE(r.inner, nullptr);
    EXPECT_EQ(r.archive_kind, DetectedKind::kCab);
    EXPECT_EQ(r.inner->kind, DetectedKind::kCab);
    const bool small = r.name == "small.sys";
    if (r.inner->path == "a.cab") {
      // Stored in the ZIP: the offsets point straight into the ZIP.
      EXPECT_NE(r.location.kind, LocationKind::kNested);
      EXPECT_TRUE(r.location.directly_readable);
      std::string bytes;
      for (const ByteRange& br : r.location.ranges) {
        bytes.append(reinterpret_cast<const char*>(zip.data() + br.offset),
                     br.length);
      }
      EXPECT_EQ(bytes, small ? files3[2].data : files3[0].data);
      EXPECT_EQ(r.inner->method, Method::kStored);
    } else {
      // Deflated in the ZIP: decode the CAB, then read inside it.
      EXPECT_EQ(r.location.kind, LocationKind::kNested);
      EXPECT_FALSE(r.location.directly_readable);
      EXPECT_NE(r.location.inner_kind, LocationKind::kNone);
      EXPECT_EQ(r.inner->method, Method::kDeflate);
      ASSERT_EQ(r.inner->location.kind, LocationKind::kPhysicalCompressed);
      const ByteRange outer = r.inner->location.ranges[0];
      std::string cab(r.inner->size, '\0');
      libdeflate_decompressor* d = libdeflate_alloc_decompressor();
      ASSERT_EQ(libdeflate_deflate_decompress(d, zip.data() + outer.offset,
                                              outer.length, cab.data(),
                                              cab.size(), nullptr),
                LIBDEFLATE_SUCCESS);
      libdeflate_free_decompressor(d);
      std::string bytes;
      for (const ByteRange& br : r.location.ranges) {
        bytes += cab.substr(br.offset, br.length);
      }
      EXPECT_EQ(bytes, small ? files4[2].data : files4[0].data);
    }
  }
  EXPECT_NE(m.ToJson().find("\"inner_archive\":{\"path\":\"b.cab\""),
            std::string::npos);
}

TEST(ExtractNestedTest, CabWithZip) {
  const std::vector<ZipEntrySpec> inner_files = {
      {.name = "drivers/x64/a.sys", .data = Text(40000, 5), .method = 8},
      {.name = "drivers/x64/b.sys", .data = Text(700, 6)},
      {.name = "drivers/arm64/c.sys", .data = "no"},
  };
  const std::string inner_zip = AsString(ZipBuilder::Build(inner_files));
  for (const CabCompression c :
       {CabCompression::kNone, CabCompression::kMszip, CabCompression::kLzx}) {
    SCOPED_TRACE(static_cast<int>(c));
    CabFolderSpec f;
    f.compression = c;
    f.lzx.window_bits = 17;
    f.files = {{.name = "big\\pkg.zip", .data = inner_zip},
               {.name = "tiny.zip",
                .data = AsString(ZipBuilder::Build(
                    {{.name = "drivers/x64/t.sys", .data = "tiny"}}))},
               {.name = "drivers\\x64\\direct.sys", .data = "never"}};
    const auto cab = CabBuilder::Build({f});
    std::map<std::string, std::string> want = {
        {"big/pkg.zip|drivers/x64/a.sys", inner_files[0].data},
        {"big/pkg.zip|drivers/x64/b.sys", inner_files[1].data},
        {"tiny.zip|drivers/x64/t.sys", "tiny"}};
    EXPECT_EQ(Delivered(ArchiveKind::kCabWithZip, cab), want);

    Context ctx;
    const Manifest m = Extract(
        ctx, NestedRequest(ArchiveKind::kCabWithZip, cab, Output::Locations()));
    for (const FileRecord& r : m) {
      ASSERT_TRUE(r.status.ok()) << r.path;
      EXPECT_EQ(r.archive_kind, DetectedKind::kZip);
      // Only a ZIP in one piece of a stored folder is read in place.
      const bool in_place =
          c == CabCompression::kNone &&
          r.inner->location.kind == LocationKind::kPhysicalRaw;
      EXPECT_EQ(r.location.kind == LocationKind::kNested, !in_place) << r.path;
    }
  }
}

TEST(ExtractNestedTest, CabWithCab) {
  for (const CabCompression outer :
       {CabCompression::kNone, CabCompression::kMszip, CabCompression::kLzx}) {
    SCOPED_TRACE(static_cast<int>(outer));
    CabFolderSpec f;
    f.compression = outer;
    f.lzx.window_bits = 17;
    f.files = {
        {.name = "payload\\a.cab", .data = MakeCab(CabCompression::kNone, 21)},
        {.name = "payload\\b.CAB", .data = MakeCab(CabCompression::kLzx, 22)},
        {.name = "drivers\\x64\\direct.sys", .data = "never"},
        {.name = "readme.txt", .data = "x"}};
    const auto cab = CabBuilder::Build({f});
    std::map<std::string, std::string> want;
    AddExpected(want, "payload/a.cab", 21);
    AddExpected(want, "payload/b.CAB", 22);
    EXPECT_EQ(Delivered(ArchiveKind::kCabWithCab, cab), want);
    EXPECT_EQ(
        Delivered(ArchiveKind::kCabWithCab, cab,
                  {.parallel = false, .whole_file = false, .chunk_size = 4096}),
        want);

    Context ctx;
    const Manifest m = Extract(
        ctx, NestedRequest(ArchiveKind::kCabWithCab, cab, Output::Locations()));
    ASSERT_EQ(m.size(), 4u);
    for (const FileRecord& r : m) {
      ASSERT_TRUE(r.status.ok()) << r.path;
      ASSERT_NE(r.inner, nullptr);
      EXPECT_EQ(r.archive_kind, DetectedKind::kCab);
      EXPECT_EQ(r.inner->kind, DetectedKind::kCab);
      // Only a CAB in one piece of a stored folder is read in place.
      const bool in_place =
          outer == CabCompression::kNone &&
          r.inner->location.kind == LocationKind::kPhysicalRaw;
      EXPECT_EQ(r.location.kind == LocationKind::kNested, !in_place) << r.path;
    }
  }
}

TEST(ExtractNestedTest, CabWithCabInPlace) {
  // A small stored inner CAB fits one block of a stored outer folder, so
  // it is read in place and its files' offsets point into the outer CAB.
  CabFolderSpec inner;
  inner.compression = CabCompression::kNone;
  inner.files = {{.name = "drivers\\x64\\tiny.sys", .data = Text(2000, 31)}};
  CabFolderSpec f;
  f.compression = CabCompression::kNone;
  f.files = {
      {.name = "tiny.cab", .data = AsString(CabBuilder::Build({inner}))}};
  const auto cab = CabBuilder::Build({f});
  Context ctx;
  const Manifest m = Extract(
      ctx, NestedRequest(ArchiveKind::kCabWithCab, cab, Output::Locations()));
  ASSERT_EQ(m.size(), 1u);
  const FileRecord& r = m[0];
  ASSERT_TRUE(r.status.ok());
  ASSERT_EQ(r.inner->location.kind, LocationKind::kPhysicalRaw);
  ASSERT_NE(r.location.kind, LocationKind::kNested);
  ASSERT_TRUE(r.location.directly_readable);
  std::string bytes;
  for (const ByteRange& br : r.location.ranges) {
    bytes.append(reinterpret_cast<const char*>(cab.data() + br.offset),
                 br.length);
  }
  EXPECT_EQ(bytes, inner.files[0].data);
}

TEST(ExtractNestedTest, FindingInnerArchives) {
  const std::string cab = MakeCab(CabCompression::kMszip, 7);
  const std::vector<uint8_t> zip = ZipBuilder::Build({
      {.name = "fake.cab", .data = "not a cabinet at all", .method = 8},
      {.name = "hidden.bin", .data = cab, .method = 8},
      {.name = "inside/real.cab", .data = cab},
  });
  Context ctx;
  // By extension: the hidden one is not found, the fake one is skipped.
  Manifest m = Extract(
      ctx, NestedRequest(ArchiveKind::kZipWithCab, zip, Output::Locations()));
  std::set<std::string> inners;
  for (const FileRecord& r : m) inners.insert(std::string(r.inner->path));
  EXPECT_EQ(inners, std::set<std::string>{"inside/real.cab"});
  EXPECT_EQ(m.size(), 2u);

  // By magic: every file is looked at.
  Request req =
      NestedRequest(ArchiveKind::kZipWithCab, zip, Output::Locations());
  req.inner_detect = InnerDetect::kMagicAll;
  m = Extract(ctx, req);
  inners.clear();
  for (const FileRecord& r : m) inners.insert(std::string(r.inner->path));
  EXPECT_EQ(inners, (std::set<std::string>{"hidden.bin", "inside/real.cab"}));

  // Only below inner_folder.
  req.inner_folder = "elsewhere";
  m = Extract(ctx, req);
  ASSERT_EQ(m.size(), 1u);
  EXPECT_EQ(m[0].status.code(), StatusCode::kNoInnerArchive);
}

TEST(ExtractNestedTest, InnerArchivesThatFail) {
  const std::string cab = MakeCab(CabCompression::kNone, 8);
  const std::vector<uint8_t> zip = ZipBuilder::Build({
      {.name = "bzip.cab", .data = cab, .method = 12},
      {.name = "locked.cab", .data = cab, .encrypted_flag = true},
      {.name = "bad_crc.cab", .data = cab, .method = 8, .crc_xor = 1},
      {.name = "good.cab", .data = cab, .method = 8},
  });
  Context ctx;
  Request req =
      NestedRequest(ArchiveKind::kZipWithCab, zip,
                    Output::Callback([](const FileRecord&, ByteView) {}));
  Manifest m = Extract(ctx, req);
  std::map<std::string, Status> archives;
  size_t files = 0;
  for (const FileRecord& r : m) {
    ASSERT_NE(r.inner, nullptr);
    if (r.type == RecordType::kArchive) {
      archives[std::string(r.inner->path)] = r.status;
    } else {
      ++files;
      EXPECT_EQ(r.inner->path, "good.cab");
    }
  }
  EXPECT_EQ(files, 2u);
  EXPECT_EQ(archives["bzip.cab"], Status(StatusCode::kUnsupported, 12));
  EXPECT_EQ(archives["locked.cab"].code(), StatusCode::kEncrypted);
  EXPECT_EQ(archives["bad_crc.cab"].code(), StatusCode::kCrcMismatch);

  // Too big to decode into memory.
  req.limits.max_inner_archive = 1000;
  m = Extract(ctx, req);
  for (const FileRecord& r : m) {
    if (r.inner->path == "good.cab") {
      EXPECT_EQ(r.status, Status(StatusCode::kLimitExceeded, 5));
    }
  }
}

TEST(ExtractNestedTest, OutputLimitCountsInnerArchives) {
  const std::string cab = MakeCab(CabCompression::kNone, 9);
  const std::vector<uint8_t> zip =
      ZipBuilder::Build({{.name = "a.cab", .data = cab, .method = 8}});
  Context ctx;
  Request req =
      NestedRequest(ArchiveKind::kZipWithCab, zip,
                    Output::Callback([](const FileRecord&, ByteView) {}));
  req.limits.max_total_output = cab.size() + 100;  // The CAB itself fits.
  const Manifest m = Extract(ctx, req);
  EXPECT_EQ(m.Summary().files_ok, 0u);
  bool limited = false;
  for (const FileRecord& r : m) {
    limited |= r.status == Status(StatusCode::kLimitExceeded, 4);
  }
  EXPECT_TRUE(limited);
}

TEST(ExtractNestedTest, ManyInnerArchivesAndFolderOutput) {
  // More inner archives than max_inner_archives: they go in batches.
  std::vector<ZipEntrySpec> entries;
  std::map<std::string, std::string> want;
  for (int i = 0; i < 11; ++i) {
    const std::string name = "p/c" + std::to_string(i) + ".cab";
    entries.push_back(
        {.name = name,
         .data = MakeCab(i % 2 ? CabCompression::kLzx : CabCompression::kMszip,
                         100 + i),
         .method = static_cast<uint16_t>(i % 3 ? 8 : 0)});
    AddExpected(want, name, 100 + i);
  }
  const auto zip = ZipBuilder::Build(entries);
  EXPECT_EQ(Delivered(ArchiveKind::kZipWithCab, zip), want);

  const fs::path dir = fs::temp_directory_path() / "fbme_nested_test";
  fs::remove_all(dir);
  Context ctx({.max_inner_archives = 2});
  Request req;
  req.kind = ArchiveKind::kZipWithCab;
  req.archives = {ArchiveInput::FromMemory("/in/pkg.zip", zip)};
  req.folder = "drivers/x64";
  req.match = Match::Ext({".sys"});
  req.output = Output::ToFolder(dir.string());
  const Manifest m = Extract(ctx, req);
  EXPECT_EQ(m.Summary().files_ok, 22u);
  {
    // Closed before remove_all: Windows cannot delete a file that is open.
    std::ifstream in(dir / "pkg" / "p" / "c4.cab" / "net.sys",
                     std::ios::binary);
    const std::string got(std::istreambuf_iterator<char>(in), {});
    EXPECT_EQ(got, want["p/c4.cab|drivers/x64/net.sys"]);
  }
  fs::remove_all(dir);
}

TEST(ExtractNestedTest, NoInnerArchiveAndKindFilter) {
  const auto zip = ZipBuilder::Build({{.name = "a.txt", .data = "x"}});
  Context ctx;
  Manifest m = Extract(
      ctx, NestedRequest(ArchiveKind::kZipWithCab, zip, Output::Locations()));
  ASSERT_EQ(m.size(), 1u);
  EXPECT_EQ(m[0].status.code(), StatusCode::kNoInnerArchive);
  EXPECT_EQ(m[0].archive_kind, DetectedKind::kZip);
  m = Extract(
      ctx, NestedRequest(ArchiveKind::kCabWithZip, zip, Output::Locations()));
  EXPECT_EQ(m[0].status.code(), StatusCode::kSkippedKindMismatch);
  m = Extract(
      ctx, NestedRequest(ArchiveKind::kCabWithCab, zip, Output::Locations()));
  EXPECT_EQ(m[0].status.code(), StatusCode::kSkippedKindMismatch);
  // A CAB with no CAB inside: the record names the outer kind.
  const auto cab =
      CabBuilder::Build({{.compression = CabCompression::kMszip,
                          .files = {{.name = "a.txt", .data = "x"}}}});
  m = Extract(
      ctx, NestedRequest(ArchiveKind::kCabWithCab, cab, Output::Locations()));
  ASSERT_EQ(m.size(), 1u);
  EXPECT_EQ(m[0].status.code(), StatusCode::kNoInnerArchive);
  EXPECT_EQ(m[0].archive_kind, DetectedKind::kCab);
  Request req =
      NestedRequest(ArchiveKind::kZipWithCab, zip, Output::Locations());
  req.cancel.Cancel();
  m = Extract(ctx, req);
  EXPECT_EQ(m[0].status.code(), StatusCode::kCancelled);
}

TEST(ExtractNestedTest, FromC) {
  const auto zip =
      ZipBuilder::Build({{.name = "x.cab",
                          .data = MakeCab(CabCompression::kLzx, 11),
                          .method = 8}});
  const fs::path path = fs::temp_directory_path() / "fbme_nested_c.zip";
  std::ofstream(path, std::ios::binary)
      .write(reinterpret_cast<const char*>(zip.data()),
             static_cast<std::streamsize>(zip.size()));
  fbme_context* ctx = nullptr;
  ASSERT_EQ(fbme_context_create(nullptr, &ctx), FBME_OK);
  const std::string p = path.string();
  const char* archives[] = {p.c_str()};
  const char* exts[] = {".sys"};
  fbme_request req = {};
  req.size = sizeof(req);
  req.archives = archives;
  req.archive_count = 1;
  req.kind = FBME_KIND_ZIP_WITH_CAB;
  req.folder = "drivers/x64";
  req.extensions = exts;
  req.extension_count = 1;
  req.recursive = 1;
  fbme_manifest* m = nullptr;
  ASSERT_EQ(fbme_extract(ctx, &req, &m), FBME_OK);
  ASSERT_EQ(fbme_manifest_count(m), 2u);
  fbme_file_record r = {};
  r.size = sizeof(r);
  ASSERT_EQ(fbme_manifest_get(m, 0, &r), FBME_OK);
  EXPECT_EQ(r.status, FBME_OK);
  EXPECT_STREQ(r.inner_archive, "x.cab");
  EXPECT_EQ(r.location_kind, FBME_LOCATION_NESTED);
  EXPECT_EQ(r.inner_kind, FBME_LOCATION_LOGICAL_IN_FOLDER);
  EXPECT_EQ(r.inner_archive_location_kind, FBME_LOCATION_PHYSICAL_COMPRESSED);
  EXPECT_EQ(r.inner_archive_range_count, 1u);
  fbme_manifest_free(m);
  req.inner_detect = 5;
  EXPECT_EQ(fbme_extract(ctx, &req, &m), FBME_INVALID_ARGUMENT);
  req.inner_detect = FBME_INNER_BY_EXTENSION;
  req.kind = FBME_KIND_CAB_WITH_CAB;  // A ZIP input: skipped, not rejected.
  ASSERT_EQ(fbme_extract(ctx, &req, &m), FBME_OK);
  fbme_manifest_free(m);
  req.kind = FBME_KIND_CAB_WITH_CAB + 1;
  EXPECT_EQ(fbme_extract(ctx, &req, &m), FBME_INVALID_ARGUMENT);
  fbme_context_destroy(ctx);
  fs::remove(path);
}

}  // namespace
}  // namespace fbme
