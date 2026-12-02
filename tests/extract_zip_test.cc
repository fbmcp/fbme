// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// End-to-end tests of fbme::Extract for kind kZip with Output::Locations().

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "gtest/gtest.h"
#include "libdeflate.h"
#include "tests/zip_builder.h"

#include "fbme/fbme.h"
#include "src/engine/context_impl.h"
#include "src/platform/cpu.h"

namespace fbme {
namespace {

using testing::ZipBuilder;
using testing::ZipEntrySpec;
using testing::ZipOptions;

std::vector<ZipEntrySpec> DriverTree() {
  return {
      {.name = "drivers/", .data = ""},
      {.name = "drivers/x64/", .data = ""},
      {.name = "drivers/x64/net.sys",
       .data = std::string(3000, 'n'),
       .method = 8},
      {.name = "drivers/x64/NET.INF", .data = "[Version]\n"},
      {.name = "drivers/x64/sub/deep.sys",
       .data = std::string(500, 'd'),
       .method = 8},
      {.name = "drivers/x64/readme.txt", .data = "readme"},
      {.name = "drivers_old/x64/old.sys", .data = "old"},
      {.name = "drivers/arm64/net.sys", .data = "arm"},
  };
}

Request ZipRequest(std::vector<ArchiveInput> archives, std::string folder,
                   Match match, bool recursive = true) {
  Request r;
  r.archives = std::move(archives);
  r.kind = ArchiveKind::kZip;
  r.folder = std::move(folder);
  r.match = std::move(match);
  r.recursive = recursive;
  return r;
}

std::set<std::string> FilePaths(const Manifest& m) {
  std::set<std::string> out;
  for (const FileRecord& r : m) {
    if (r.type == RecordType::kFile) out.emplace(r.path);
  }
  return out;
}

// Reads a record's bytes through its location, decoding Deflate.
std::string ReadThroughLocation(const std::vector<uint8_t>& zip,
                                const FileRecord& r) {
  EXPECT_EQ(r.location.ranges.size(), 1u);
  const ByteRange& range = r.location.ranges[0];
  EXPECT_LE(range.offset + range.length, zip.size());
  const auto* p = zip.data() + range.offset;
  if (r.location.kind == LocationKind::kPhysicalRaw) {
    return std::string(reinterpret_cast<const char*>(p), range.length);
  }
  EXPECT_EQ(r.method, Method::kDeflate);
  std::string out(r.uncompressed_size, '\0');
  libdeflate_decompressor* d = libdeflate_alloc_decompressor();
  size_t n = 0;
  EXPECT_EQ(libdeflate_deflate_decompress(d, p, range.length, out.data(),
                                          out.size(), &n),
            LIBDEFLATE_SUCCESS);
  libdeflate_free_decompressor(d);
  return out;
}

TEST(ExtractZipTest, FolderAndExtensionSelectOnlyMatches) {
  const auto zip = ZipBuilder::Build(DriverTree());
  Context ctx;
  const Manifest m =
      Extract(ctx, ZipRequest({ArchiveInput::FromMemory("tree.zip", zip)},
                              "drivers/x64", Match::Ext({".sys", ".inf"})));
  ASSERT_TRUE(m.status().ok());
  EXPECT_EQ(FilePaths(m),
            (std::set<std::string>{"drivers/x64/net.sys", "drivers/x64/NET.INF",
                                   "drivers/x64/sub/deep.sys"}));
  for (const FileRecord& r : m) {
    ASSERT_TRUE(r.status.ok()) << r.path;
    const std::string data = ReadThroughLocation(zip, r);
    EXPECT_EQ(libdeflate_crc32(0, data.data(), data.size()), r.crc32);
    EXPECT_EQ(data.size(), r.uncompressed_size);
  }
  const FileRecord* net = m.Find("drivers/x64/net.sys");
  ASSERT_NE(net, nullptr);
  EXPECT_EQ(net->folder, "drivers/x64/");
  EXPECT_EQ(net->name, "net.sys");
  EXPECT_EQ(net->extension, ".sys");
  EXPECT_EQ(net->source_file, "tree.zip");
  EXPECT_EQ(net->location.kind, LocationKind::kPhysicalCompressed);
  EXPECT_FALSE(net->location.directly_readable);
  const FileRecord* inf = m.Find("drivers/x64/NET.INF");
  ASSERT_NE(inf, nullptr);
  EXPECT_EQ(inf->location.kind, LocationKind::kPhysicalRaw);
  EXPECT_TRUE(inf->location.directly_readable);
  EXPECT_EQ(m.Summary().files_ok, 3u);
  EXPECT_EQ(m.Summary().archives_processed, 1u);
}

TEST(ExtractZipTest, NonRecursiveSkipsSubFolders) {
  const auto zip = ZipBuilder::Build(DriverTree());
  Context ctx;
  const Manifest m = Extract(
      ctx, ZipRequest({ArchiveInput::FromMemory("t.zip", zip)}, "drivers/x64",
                      Match::Ext({".sys"}), /*recursive=*/false));
  EXPECT_EQ(FilePaths(m), (std::set<std::string>{"drivers/x64/net.sys"}));
}

TEST(ExtractZipTest, GlobOnName) {
  const auto zip = ZipBuilder::Build(DriverTree());
  Context ctx;
  const Manifest m =
      Extract(ctx, ZipRequest({ArchiveInput::FromMemory("t.zip", zip)}, "",
                              Match::Any().Glob({"net*"})));
  EXPECT_EQ(FilePaths(m),
            (std::set<std::string>{"drivers/x64/net.sys", "drivers/x64/NET.INF",
                                   "drivers/arm64/net.sys"}));
}

TEST(ExtractZipTest, KindFilteringSkipsOtherInputs) {
  const auto zip = ZipBuilder::Build(DriverTree());
  std::vector<uint8_t> cab = {'M', 'S', 'C', 'F', 0, 0, 0, 0, 1, 2, 3, 4};
  std::vector<uint8_t> junk(100, 'x');
  Context ctx;
  Request req = ZipRequest({ArchiveInput::FromMemory("a.zip", zip),
                            ArchiveInput::FromMemory("b.cab", cab),
                            ArchiveInput::FromMemory("c.bin", junk)},
                           "drivers", Match::Ext({".sys"}));
  Manifest m = Extract(ctx, req);
  ASSERT_EQ(m.ForArchive("b.cab").size(), 1u);
  EXPECT_EQ(m.ForArchive("b.cab")[0].type, RecordType::kArchive);
  EXPECT_EQ(m.ForArchive("b.cab")[0].archive_kind, DetectedKind::kCab);
  EXPECT_EQ(m.ForArchive("b.cab")[0].status.code(),
            StatusCode::kSkippedKindMismatch);
  ASSERT_EQ(m.ForArchive("c.bin").size(), 1u);
  EXPECT_EQ(m.ForArchive("c.bin")[0].status.code(), StatusCode::kBadSignature);
  EXPECT_EQ(m.ForArchive("a.zip").size(), 3u);  // x64 (2) + arm64 (1).
  EXPECT_EQ(m.Summary().archives_skipped, 1u);
  EXPECT_EQ(m.Summary().archives_failed, 1u);

  // The other way round: CAB inputs only, the ZIP is skipped.
  req.kind = ArchiveKind::kCab;
  m = Extract(ctx, req);
  EXPECT_EQ(m.ForArchive("a.zip")[0].status.code(),
            StatusCode::kSkippedKindMismatch);
  // Read as a CAB now, and too short to be one.
  EXPECT_EQ(m.ForArchive("b.cab")[0].status.code(), StatusCode::kTruncated);
}

TEST(ExtractZipTest, Zip64EntriesAndEndRecord) {
  auto tree = DriverTree();
  for (auto& e : tree) e.force_zip64 = true;
  const auto zip = ZipBuilder::Build(tree, {.force_zip64_end = true});
  Context ctx;
  const Manifest m =
      Extract(ctx, ZipRequest({ArchiveInput::FromMemory("z64.zip", zip)},
                              "drivers/x64", Match::Ext({".sys"})));
  EXPECT_EQ(FilePaths(m), (std::set<std::string>{"drivers/x64/net.sys",
                                                 "drivers/x64/sub/deep.sys"}));
  for (const FileRecord& r : m) {
    ASSERT_TRUE(r.status.ok());
    EXPECT_EQ(ReadThroughLocation(zip, r).size(), r.uncompressed_size);
  }
}

TEST(ExtractZipTest, PrependedDataShiftsOffsets) {
  const std::string stub = "MZ" + std::string(10000, '\x90');
  const auto zip = ZipBuilder::Build(DriverTree(), {.prepend = stub});
  Context ctx;
  const Manifest m =
      Extract(ctx, ZipRequest({ArchiveInput::FromMemory("sfx.exe", zip)},
                              "drivers/x64", Match::Ext({".inf"})));
  ASSERT_EQ(m.size(), 1u);
  ASSERT_TRUE(m[0].status.ok());
  EXPECT_EQ(m[0].archive_kind, DetectedKind::kZip);
  EXPECT_EQ(ReadThroughLocation(zip, m[0]), "[Version]\n");
}

TEST(ExtractZipTest, CommentWithFakeEndRecord) {
  std::string comment = "PK\x05\x06 fake end record inside the comment";
  comment += std::string(30, '\0');
  const auto zip = ZipBuilder::Build(DriverTree(), {.comment = comment});
  Context ctx;
  const Manifest m =
      Extract(ctx, ZipRequest({ArchiveInput::FromMemory("c.zip", zip)},
                              "drivers/x64", Match::Ext({".inf"})));
  ASSERT_EQ(m.size(), 1u);
  EXPECT_TRUE(m[0].status.ok());
}

TEST(ExtractZipTest, LegacyAndUnicodeNames) {
  const std::vector<ZipEntrySpec> entries = {
      // CP437: 0x9A is U-umlaut, 0x81 is u-umlaut.
      {.name = "\x9A"
               "ber/gr\x81n.sys",
       .data = "a"},
      {.name = "\xC3\x9C"
               "ber/rot.sys",
       .data = "b",
       .utf8_flag = true},
      // Legacy raw name with a Unicode Path extra that wins.
      {.name = "ber/x.sys",
       .data = "c",
       .unicode_path = "\xC3\x9C"
                       "ber/blau.sys"},
      {.name = "drivers\\x64\\back.sys", .data = "d"},
  };
  const auto zip = ZipBuilder::Build(entries);
  Context ctx;
  Manifest m = Extract(ctx, ZipRequest({ArchiveInput::FromMemory("n.zip", zip)},
                                       "\xC3\x9C"
                                       "ber",
                                       Match::Ext({".sys"})));
  EXPECT_EQ(FilePaths(m), (std::set<std::string>{"\xC3\x9C"
                                                 "ber/gr\xC3\xBCn.sys",
                                                 "\xC3\x9C"
                                                 "ber/rot.sys",
                                                 "\xC3\x9C"
                                                 "ber/blau.sys"}));
  m = Extract(ctx, ZipRequest({ArchiveInput::FromMemory("n.zip", zip)},
                              "drivers/x64", Match::Ext({".sys"})));
  EXPECT_EQ(FilePaths(m), (std::set<std::string>{"drivers/x64/back.sys"}));
}

TEST(ExtractZipTest, MetadataFromFieldsAndExtras) {
  const std::vector<ZipEntrySpec> entries = {
      {.name = "a.txt",
       .data = "x",
       .unix_mtime = 1700000000,
       .unix_mode = 0100755},
      {.name = "b.txt", .data = "y"},
      {.name = "c.txt", .data = "z", .encrypted_flag = true},
  };
  const auto zip = ZipBuilder::Build(entries);
  Context ctx;
  const Manifest m = Extract(
      ctx, ZipRequest({ArchiveInput::FromMemory("m.zip", zip)}, "", Match()));
  ASSERT_EQ(m.size(), 3u);
  EXPECT_EQ(m[0].modified_time, 1700000000);
  EXPECT_TRUE(m[0].modified_time_is_utc);
  EXPECT_EQ(m[0].unix_mode, 0100755u);
  EXPECT_EQ(m[1].modified_time, 1749990610);  // DOS 2025-06-15 12:30:10.
  EXPECT_FALSE(m[1].modified_time_is_utc);
  EXPECT_TRUE(m[2].is_encrypted);
  EXPECT_EQ(m[2].location.kind, LocationKind::kPhysicalCompressed);
  EXPECT_FALSE(m[2].location.directly_readable);
}

TEST(ExtractZipTest, OverlappingEntriesAreFlagged) {
  auto entries = DriverTree();
  entries.push_back({.name = "drivers/x64/twin.sys",
                     .data = std::string(3000, 'n'),
                     .method = 8,
                     .local_header_of = 2});  // Points at net.sys's data.
  const auto zip = ZipBuilder::Build(entries);
  Context ctx;
  const Manifest m =
      Extract(ctx, ZipRequest({ArchiveInput::FromMemory("bomb.zip", zip)},
                              "drivers/x64", Match::Ext({".sys"})));
  int flagged = 0;
  for (const FileRecord& r : m) {
    if (r.status.code() == StatusCode::kLimitExceeded) ++flagged;
  }
  EXPECT_EQ(flagged, 1);
}

TEST(ExtractZipTest, BrokenArchivesBecomeArchiveRecords) {
  auto zip = ZipBuilder::Build(DriverTree());
  std::vector<uint8_t> truncated(zip.begin(), zip.end() - 30);
  std::vector<uint8_t> bad_cd = zip;
  // Corrupt the first central directory signature.
  for (size_t i = bad_cd.size() - 22; i-- > 0;) {
    if (bad_cd[i] == 'P' && bad_cd[i + 1] == 'K' && bad_cd[i + 2] == 1 &&
        bad_cd[i + 3] == 2) {
      bad_cd[i + 2] = 9;
    }
  }
  Context ctx;
  const Manifest m =
      Extract(ctx, ZipRequest({ArchiveInput::FromMemory("t.zip", truncated),
                               ArchiveInput::FromMemory("b.zip", bad_cd),
                               ArchiveInput("/definitely/missing/file.zip")},
                              "", Match()));
  ASSERT_EQ(m.size(), 3u);
  for (const FileRecord& r : m) {
    EXPECT_EQ(r.type, RecordType::kArchive);
    EXPECT_FALSE(r.status.ok());
  }
  EXPECT_EQ(m[2].status.code(), StatusCode::kIo);
  EXPECT_EQ(m.Summary().archives_failed, 3u);
}

TEST(ExtractZipTest, EntryLimit) {
  std::vector<ZipEntrySpec> many;
  many.reserve(50);
  for (int i = 0; i < 50; ++i) many.push_back({.name = std::to_string(i)});
  const auto zip = ZipBuilder::Build(many);
  Context ctx;
  Request req =
      ZipRequest({ArchiveInput::FromMemory("m.zip", zip)}, "", Match());
  req.limits.max_entries = 10;
  const Manifest m = Extract(ctx, req);
  ASSERT_EQ(m.size(), 1u);
  EXPECT_EQ(m[0].status.code(), StatusCode::kLimitExceeded);
}

TEST(ExtractZipTest, InvalidRequestIsReported) {
  Context ctx;
  const Manifest m = Extract(ctx, ZipRequest({}, "", Match::Ext({""})));
  EXPECT_EQ(m.status().code(), StatusCode::kInvalidArgument);
  EXPECT_EQ(m.size(), 0u);
}

TEST(ExtractZipTest, FileInputUsesAbsolutePath) {
  const auto zip = ZipBuilder::Build(DriverTree());
  const auto path =
      std::filesystem::temp_directory_path() / "fbme_extract_file_test.zip";
  {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(zip.data()),
              static_cast<std::streamsize>(zip.size()));
  }
  Context ctx;
  const Manifest m = Extract(
      ctx, ZipRequest({path.string()}, "drivers/x64", Match::Ext({".inf"})));
  std::filesystem::remove(path);
  ASSERT_EQ(m.size(), 1u);
  ASSERT_TRUE(m[0].status.ok());
  EXPECT_TRUE(
      std::filesystem::path(std::string(m[0].source_file)).is_absolute());
  EXPECT_EQ(ReadThroughLocation(zip, m[0]), "[Version]\n");
}

TEST(ExtractZipTest, ManyArchivesRespectOpenCap) {
  const auto zip = ZipBuilder::Build(DriverTree());
  Context ctx({.threads = 8, .max_open_archives = 2});
  EXPECT_EQ(ctx.effective().max_open_archives, 2);
  std::vector<ArchiveInput> inputs;
  inputs.reserve(200);
  for (int i = 0; i < 200; ++i) {
    inputs.push_back(
        ArchiveInput::FromMemory("a" + std::to_string(i) + ".zip", zip));
  }
  const Manifest m =
      Extract(ctx, ZipRequest(inputs, "drivers/x64", Match::Ext({".sys"})));
  EXPECT_EQ(m.Summary().files_ok, 400u);
  EXPECT_LE(ctx.impl().open_archives.peak(), 2);
  EXPECT_EQ(ctx.impl().open_archives.in_use(), 0);
  // Records keep the input order.
  EXPECT_EQ(m[0].source_file, "a0.zip");
  EXPECT_EQ(m[m.size() - 1].source_file, "a199.zip");
}

TEST(ExtractZipTest, ConcurrentRequestsShareOneContext) {
  const auto zip = ZipBuilder::Build(DriverTree());
  Context ctx({.threads = 4});
  std::atomic<int> ok{0};
  std::vector<std::thread> clients;
  clients.reserve(16);
  for (int c = 0; c < 16; ++c) {
    clients.emplace_back([&] {
      for (int i = 0; i < 20; ++i) {
        const Manifest m =
            Extract(ctx, ZipRequest({ArchiveInput::FromMemory("x.zip", zip),
                                     ArchiveInput::FromMemory("y.zip", zip)},
                                    "drivers/x64", Match::Ext({".sys"})));
        if (m.Summary().files_ok == 4) ok.fetch_add(1);
      }
    });
  }
  for (auto& t : clients) t.join();
  EXPECT_EQ(ok.load(), 16 * 20);
  EXPECT_LE(ctx.impl().open_archives.peak(), ctx.effective().max_open_archives);
}

TEST(ExtractZipTest, MemoryBudgetIsAShareOfRamWithACap) {
  // Whole files are capped at budget / threads, so a quarter of RAM was too
  // small for the 400 MB+ files of real deployments.
  const uint64_t ram = fbme::internal::GetCpuInfo().physical_memory;
  if (ram == 0) GTEST_SKIP() << "RAM size unknown";
  Context ctx;
  EXPECT_EQ(ctx.effective().memory_budget,
            std::min(ram / 100 * 75, uint64_t{16} << 30));
  // Both the share and its upper bound can be set.
  Context half({.memory_budget_percent = 50});
  EXPECT_EQ(half.effective().memory_budget,
            std::min(ram / 100 * 50, uint64_t{16} << 30));
  Context capped({.memory_budget_percent = 100, .max_memory_budget = 1 << 20});
  EXPECT_EQ(capped.effective().memory_budget, uint64_t{1} << 20);
  Context clamped({.memory_budget_percent = 500,
                   .max_memory_budget = uint64_t{1} << 50});
  EXPECT_EQ(clamped.effective().memory_budget, ram / 100 * 100);
  Context explicit_budget({.memory_budget = uint64_t{1} << 30});
  EXPECT_EQ(explicit_budget.effective().memory_budget, uint64_t{1} << 30);
}

TEST(ExtractZipTest, JsonAndCsvExport) {
  const auto zip = ZipBuilder::Build(DriverTree());
  Context ctx;
  const Manifest m =
      Extract(ctx, ZipRequest({ArchiveInput::FromMemory("q\"uote.zip", zip)},
                              "drivers/x64", Match::Ext({".inf"})));
  const std::string json = m.ToJson();
  EXPECT_NE(json.find("\"manifest_version\":1"), std::string::npos);
  EXPECT_NE(json.find("\"path\":\"drivers/x64/NET.INF\""), std::string::npos);
  EXPECT_NE(json.find("\"source_file\":\"q\\\"uote.zip\""), std::string::npos);
  EXPECT_NE(json.find("\"kind\":\"physical_raw\""), std::string::npos);
  const std::string csv = m.ToCsv();
  EXPECT_EQ(csv.rfind("type,path,", 0), 0u);
  EXPECT_NE(csv.find("\"q\"\"uote.zip\""), std::string::npos);

  const auto path =
      std::filesystem::temp_directory_path() / "fbme_manifest_test.json";
  ASSERT_TRUE(m.WriteJson(path.string()).ok());
  std::string read;
  {
    // Closed before remove: Windows cannot delete a file that is open.
    std::ifstream in(path, std::ios::binary);
    read.assign(std::istreambuf_iterator<char>(in), {});
  }
  std::filesystem::remove(path);
  EXPECT_EQ(read, json);
}

}  // namespace
}  // namespace fbme
