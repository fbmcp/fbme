// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// End-to-end tests of kind kCab: directory, locations, callback and folder
// output for stored, MSZIP and LZX folders, and the corners of the format.

#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "tests/cab_builder.h"

#include "fbme/fbme.h"

namespace fbme {
namespace {

namespace fs = std::filesystem;
using testing::CabBuilder;
using testing::CabCompression;
using testing::CabFileSpec;
using testing::CabFolderSpec;
using testing::CabOptions;
using testing::LzxBlock;

std::string Text(size_t n, uint32_t seed) {
  static constexpr const char* kWords[] = {"driver ", "net ", "sys ", "x64 ",
                                           "inf ",    "\r\n", "cab ", "file "};
  std::mt19937 rng(seed);
  std::string s;
  while (s.size() < n) s += kWords[rng() % 8];
  s.resize(n);
  return s;
}

std::string Noise(size_t n, uint32_t seed) {
  std::mt19937 rng(seed);
  std::string s(n, '\0');
  for (char& c : s) c = static_cast<char>(rng());
  return s;
}

// A driver package: small and big files, some spanning several blocks.
std::vector<CabFileSpec> Package(uint32_t seed) {
  return {
      {.name = "drivers\\x64\\net.sys", .data = Text(70000, seed)},
      {.name = "drivers\\x64\\net.inf", .data = Text(3000, seed + 1)},
      {.name = "drivers\\x64\\empty.sys", .data = ""},
      {.name = "drivers\\arm64\\net.sys", .data = Noise(40000, seed + 2)},
      {.name = "drivers\\x64\\sub\\big.sys",
       .data = Text(150000, seed + 3) + Noise(20000, seed + 4)},
      {.name = "readme.txt", .data = Text(500, seed + 5)},
  };
}

CabFolderSpec Folder(CabCompression c, std::vector<CabFileSpec> files,
                     unsigned window_bits = 16) {
  CabFolderSpec f;
  f.compression = c;
  f.files = std::move(files);
  f.lzx.window_bits = window_bits;
  f.lzx.blocks = {LzxBlock::kAligned, LzxBlock::kVerbatim,
                  LzxBlock::kUncompressed};
  f.lzx.block_size = 45001;
  return f;
}

std::map<std::string, std::string> Expected(
    const std::vector<CabFolderSpec>& fs, std::string_view folder,
    std::string_view ext) {
  std::map<std::string, std::string> out;
  for (const CabFolderSpec& f : fs) {
    for (const CabFileSpec& file : f.files) {
      std::string path = file.name;
      for (char& c : path) c = c == '\\' ? '/' : c;
      if (path.rfind(folder, 0) != 0) continue;
      if (path.size() < ext.size() ||
          path.compare(path.size() - ext.size(), ext.size(), ext) != 0) {
        continue;
      }
      out[path] = file.data;
    }
  }
  return out;
}

Request CabRequest(const std::vector<uint8_t>& cab, Output output,
                   std::string folder = "drivers",
                   Match match = Match::Ext({".sys"})) {
  Request req;
  req.kind = ArchiveKind::kCab;
  req.archives = {ArchiveInput::FromMemory("pkg.cab", cab)};
  req.folder = std::move(folder);
  req.match = std::move(match);
  req.output = std::move(output);
  return req;
}

// Every delivered file, from any thread.
struct Collector {
  std::mutex mutex;
  std::map<std::string, std::string> data;
  std::map<std::string, int> lasts;
  CallbackAction Add(const FileRecord& r, const Chunk& c) {
    std::lock_guard<std::mutex> lock(mutex);
    std::string& d = data[std::string(r.path)];
    EXPECT_EQ(c.offset, d.size()) << r.path;
    d.append(reinterpret_cast<const char*>(c.data.data()), c.data.size());
    if (c.last) ++lasts[std::string(r.path)];
    return CallbackAction::kContinue;
  }
};

std::map<std::string, std::string> RunCallback(const std::vector<uint8_t>& cab,
                                               CallbackOptions options,
                                               Manifest* manifest = nullptr) {
  Collector c;
  Context ctx;
  Manifest m = Extract(
      ctx, CabRequest(cab, Output::Callback(
                               [&](const FileRecord& r, const Chunk& ch) {
                                 return c.Add(r, ch);
                               },
                               options)));
  for (const FileRecord& r : m) {
    EXPECT_TRUE(r.status.ok())
        << r.path << " " << StatusCodeName(r.status.code());
    EXPECT_EQ(c.lasts[std::string(r.path)], 1) << r.path;
  }
  if (manifest != nullptr) *manifest = std::move(m);
  return c.data;
}

TEST(ExtractCabTest, EveryMethodInEveryDeliveryMode) {
  for (const CabCompression c :
       {CabCompression::kNone, CabCompression::kMszip, CabCompression::kLzx}) {
    SCOPED_TRACE(static_cast<int>(c));
    const std::vector<CabFolderSpec> folders = {Folder(c, Package(1))};
    const auto cab = CabBuilder::Build(folders);
    const auto want = Expected(folders, "drivers/", ".sys");
    EXPECT_EQ(RunCallback(cab, {}), want);
    EXPECT_EQ(RunCallback(cab, {.parallel = false}), want);
    EXPECT_EQ(RunCallback(cab, {.whole_file = false, .chunk_size = 4096}),
              want);
    EXPECT_EQ(RunCallback(cab, {.whole_file = false, .chunk_size = 100000}),
              want);
  }
}

TEST(ExtractCabTest, LzxWindowSizesAndE8) {
  for (unsigned bits = 15; bits <= 21; bits += 3) {
    CabFolderSpec f = Folder(CabCompression::kLzx, Package(bits), bits);
    f.lzx.e8_size = 9000000;
    f.files[3].data = std::string(5000, '\xE8') + Noise(30000, 9);
    const std::vector<CabFolderSpec> folders = {f};
    EXPECT_EQ(RunCallback(CabBuilder::Build(folders), {}),
              Expected(folders, "drivers/", ".sys"))
        << bits;
  }
}

TEST(ExtractCabTest, SeveralFoldersAndReserves) {
  const std::vector<CabFolderSpec> folders = {
      Folder(CabCompression::kLzx, Package(10), 17),
      Folder(CabCompression::kMszip,
             {{.name = "drivers\\m\\a.sys", .data = Text(100000, 11)},
              {.name = "drivers\\m\\b.sys", .data = Text(9, 12)}}),
      Folder(CabCompression::kNone,
             {{.name = "drivers\\s\\c.sys", .data = Noise(70000, 13)}}),
  };
  CabOptions o;
  o.header_reserve = 6144;  // Like a signed CAB.
  o.folder_reserve = 3;
  o.data_reserve = 5;
  const auto cab = CabBuilder::Build(folders, o);
  EXPECT_EQ(RunCallback(cab, {}), Expected(folders, "drivers/", ".sys"));
}

TEST(ExtractCabTest, Locations) {
  const std::vector<CabFolderSpec> folders = {
      Folder(CabCompression::kNone, Package(20)),
      Folder(CabCompression::kMszip,
             {{.name = "drivers\\z\\m.sys", .data = Text(80000, 21)}}),
  };
  const auto cab = CabBuilder::Build(folders, {.data_reserve = 4});
  Context ctx;
  const Manifest m = Extract(ctx, CabRequest(cab, Output::Locations()));
  const auto want = Expected(folders, "drivers/", ".sys");
  ASSERT_EQ(m.size(), want.size());
  for (const FileRecord& r : m) {
    ASSERT_TRUE(r.status.ok()) << r.path;
    EXPECT_EQ(r.archive_kind, DetectedKind::kCab);
    EXPECT_EQ(r.crc32, 0u);
    if (r.method == Method::kStored) {
      // Read the pieces straight from the CAB.
      EXPECT_TRUE(r.location.directly_readable);
      std::string bytes;
      for (const ByteRange& br : r.location.ranges) {
        bytes.append(reinterpret_cast<const char*>(cab.data() + br.offset),
                     br.length);
      }
      EXPECT_EQ(bytes, want.at(std::string(r.path))) << r.path;
      EXPECT_EQ(r.location.kind, r.location.ranges.size() == 1
                                     ? LocationKind::kPhysicalRaw
                                     : LocationKind::kPhysicalExtents);
    } else {
      EXPECT_EQ(r.method, Method::kMszip);
      EXPECT_EQ(r.raw_method, 1);
      EXPECT_EQ(r.location.kind, LocationKind::kLogicalInFolder);
      EXPECT_FALSE(r.location.directly_readable);
      EXPECT_EQ(r.location.logical_offset, 0u);
      // 80000 bytes end in the third block; each payload starts with "CK".
      ASSERT_EQ(r.location.ranges.size(), 3u);
      for (const ByteRange& br : r.location.ranges) {
        EXPECT_EQ(cab[br.offset], 'C');
        EXPECT_EQ(cab[br.offset + 1], 'K');
      }
    }
  }
  // The big stored file spans blocks: several pieces, each in one block.
  EXPECT_GT(m.Find("drivers/x64/sub/big.sys")->location.ranges.size(), 1u);
  EXPECT_NE(m.ToJson().find("\"logical_offset\":"), std::string::npos);
}

TEST(ExtractCabTest, NamesAndAttributes) {
  const std::vector<CabFolderSpec> folders = {
      Folder(CabCompression::kMszip,
             {{.name = "drivers\\caf\xE9.sys", .data = "1252"},  // é in CP1252.
              {.name = "drivers\\na\xC3\xAFve.sys",
               .data = "utf8",
               .attributes = 0x80 | 0x01},
              {.name = "drivers\\time.sys",
               .data = "t",
               .dos_date = (44 << 9) | (2 << 5) | 29,
               .dos_time = (23 << 11) | (59 << 5) | 29}})};
  Context ctx;
  const Manifest m =
      Extract(ctx, CabRequest(CabBuilder::Build(folders), Output::Locations()));
  ASSERT_NE(m.Find("drivers/caf\xC3\xA9.sys"), nullptr);
  const FileRecord* utf8 = m.Find("drivers/na\xC3\xAFve.sys");
  ASSERT_NE(utf8, nullptr);
  EXPECT_EQ(utf8->attributes, 0x01u);  // The UTF-8 flag is not an attribute.
  const FileRecord* t = m.Find("drivers/time.sys");
  ASSERT_NE(t, nullptr);
  EXPECT_FALSE(t->modified_time_is_utc);
  EXPECT_EQ(t->modified_time, 1709251198);  // 2024-02-29 23:59:58 as UTC.
}

TEST(ExtractCabTest, ChecksumsAreVerified) {
  const std::vector<CabFolderSpec> folders = {
      Folder(CabCompression::kNone, Package(30))};
  const auto bad = CabBuilder::Build(folders, {.corrupt_block = 1});
  Context ctx;
  Collector c;
  auto cb = [&](const FileRecord& r, const Chunk& ch) { return c.Add(r, ch); };
  Manifest m = Extract(ctx, CabRequest(bad, Output::Callback(cb)));
  // net.sys (0..70000) uses block 1; files before it are fine.
  EXPECT_EQ(m.Find("drivers/x64/net.sys")->status.code(),
            StatusCode::kCabChecksumMismatch);
  EXPECT_TRUE(m.Find("drivers/x64/empty.sys")->status.ok());

  // Without checks the bad bytes come through.
  m = Extract(ctx,
              CabRequest(bad, Output::Callback(cb, {.verify_crc = false})));
  EXPECT_TRUE(m.Find("drivers/x64/net.sys")->status.ok());
  // A CAB without checksums is fine too.
  const auto none = CabBuilder::Build(folders, {.checksums = false});
  EXPECT_EQ(RunCallback(none, {}), Expected(folders, "drivers/", ".sys"));
}

TEST(ExtractCabTest, DecodingStopsAfterTheLastMatch) {
  // The match is at the start; damage near the end is never read.
  std::vector<CabFileSpec> files = {
      {.name = "drivers\\first.sys", .data = Text(40000, 40)}};
  for (int i = 0; i < 20; ++i) {
    files.push_back({.name = "other\\f" + std::to_string(i) + ".bin",
                     .data = Text(30000, 41 + i)});
  }
  for (const CabCompression c :
       {CabCompression::kMszip, CabCompression::kLzx}) {
    const std::vector<CabFolderSpec> folders = {Folder(c, files)};
    const auto cab = CabBuilder::Build(folders, {.corrupt_block = 15});
    EXPECT_EQ(RunCallback(cab, {}), Expected(folders, "drivers/", ".sys"));
  }
}

TEST(ExtractCabTest, StopAllAndCancel) {
  std::vector<CabFileSpec> files;
  files.reserve(40);
  for (int i = 0; i < 40; ++i) {
    files.push_back({.name = "drivers\\f" + std::to_string(i) + ".sys",
                     .data = Text(20000, 50 + i)});
  }
  const auto cab = CabBuilder::Build({Folder(CabCompression::kLzx, files)});
  Context ctx;
  int calls = 0;
  const Manifest m =
      Extract(ctx, CabRequest(cab, Output::Callback(
                                       [&](const FileRecord&, ByteView) {
                                         ++calls;
                                         return CallbackAction::kStopAll;
                                       },
                                       {.parallel = false})));
  EXPECT_EQ(calls, 1);
  EXPECT_EQ(m.Summary().files_ok, 1u);
  for (const FileRecord& r : m) {
    if (!r.status.ok()) EXPECT_EQ(r.status.code(), StatusCode::kCancelled);
  }
  Request req =
      CabRequest(cab, Output::Callback([](const FileRecord&, ByteView) {}));
  req.cancel.Cancel();
  EXPECT_EQ(Extract(ctx, req).Summary().files_ok, 0u);
}

TEST(ExtractCabTest, UnsupportedMethodsAndBadWindows) {
  CabFolderSpec quantum = Folder(CabCompression::kNone, Package(60));
  quantum.raw_type_override = 0x0F02;  // Quantum, level 15.
  CabFolderSpec wide =
      Folder(CabCompression::kNone, {{.name = "drivers\\w.sys", .data = "w"}});
  wide.raw_type_override = 0x1603;  // LZX with a 2^22 window.
  const auto cab = CabBuilder::Build({quantum, wide});
  Context ctx;
  Manifest m = Extract(ctx, CabRequest(cab, Output::Locations()));
  EXPECT_TRUE(m.Find("drivers/x64/net.sys")->status.ok());
  EXPECT_EQ(m.Find("drivers/x64/net.sys")->method, Method::kQuantum);
  m = Extract(
      ctx,
      CabRequest(cab, Output::Callback([](const FileRecord&, ByteView) {})));
  EXPECT_EQ(m.Find("drivers/x64/net.sys")->status,
            Status(StatusCode::kUnsupported, 0x0F02));
  EXPECT_EQ(m.Find("drivers/w.sys")->status.code(), StatusCode::kUnsupported);
}

TEST(ExtractCabTest, MultiCabinetPartsAreReported) {
  CabFolderSpec first = Folder(CabCompression::kMszip,
                               {{.name = "drivers\\cont.sys",
                                 .data = Text(1000, 70),
                                 .folder_index_override = 0xFFFD},
                                {.name = "drivers\\in0.sys", .data = "x"}});
  CabFolderSpec second = Folder(CabCompression::kNone,
                                {{.name = "drivers\\whole.sys", .data = "ok"}});
  CabOptions o;
  o.prev_cabinet = "disk1.cab";
  o.next_cabinet = "disk3.cab";
  const auto cab = CabBuilder::Build({first, second}, o);
  Context ctx;
  const Manifest m = Extract(
      ctx,
      CabRequest(cab, Output::Callback([](const FileRecord&, ByteView) {})));
  EXPECT_EQ(m.Find("drivers/cont.sys")->status.code(),
            StatusCode::kMissingCabinet);
  // Folder 0 continues from disk1.cab, so its own files need it too.
  EXPECT_EQ(m.Find("drivers/in0.sys")->status.code(),
            StatusCode::kMissingCabinet);
  EXPECT_TRUE(m.Find("drivers/whole.sys")->status.ok());

  // A last block that continues in the next cabinet (cbUncomp = 0).
  auto split = CabBuilder::Build(
      {Folder(CabCompression::kNone,
              {{.name = "drivers\\a.sys", .data = "a"},
               {.name = "drivers\\b.sys", .data = Text(40000, 71)}})},
      {.next_cabinet = "next.cab"});
  // Patch block 2's cbUncomp: find its header from the end.
  const size_t last_payload = 40001 - 32768;
  const size_t header = split.size() - last_payload - 8;
  split[header + 6] = 0;
  split[header + 7] = 0;
  const Manifest s = Extract(ctx, CabRequest(split, Output::Locations()));
  EXPECT_TRUE(s.Find("drivers/a.sys")->status.ok());
  EXPECT_EQ(s.Find("drivers/b.sys")->status.code(),
            StatusCode::kMissingCabinet);
}

TEST(ExtractCabTest, BrokenCabsFailCleanly) {
  const std::vector<CabFolderSpec> folders = {
      Folder(CabCompression::kLzx, Package(80)),
      Folder(CabCompression::kMszip, Package(81)),
      Folder(CabCompression::kNone, Package(82)),
  };
  const auto cab = CabBuilder::Build(folders, {.checksums = false});
  Context ctx;
  std::mt19937 rng(83);
  for (int trial = 0; trial < 400; ++trial) {
    auto broken = cab;
    if (trial % 4 == 0) {
      broken.resize(rng() % broken.size());
    } else {
      for (int k = 0; k < 3; ++k) {
        broken[rng() % broken.size()] ^=
            static_cast<uint8_t>(1u << (rng() % 8));
      }
    }
    // Whatever happens, no crash (ASan) and every record has a status.
    for (const bool whole : {true, false}) {
      const Manifest m = Extract(
          ctx, CabRequest(broken,
                          Output::Callback([](const FileRecord&, ByteView) {},
                                           {.whole_file = whole}),
                          "", Match()));
      EXPECT_TRUE(m.status().ok());
    }
  }
}

TEST(ExtractCabTest, KindFilterAndMixedInputs) {
  const auto cab =
      CabBuilder::Build({Folder(CabCompression::kMszip, Package(90))});
  Context ctx;
  Request req = CabRequest(cab, Output::Locations());
  req.kind = ArchiveKind::kZip;
  Manifest m = Extract(ctx, req);
  ASSERT_EQ(m.size(), 1u);
  EXPECT_EQ(m[0].status.code(), StatusCode::kSkippedKindMismatch);
  req.kind = ArchiveKind::kZipWithCab;
  EXPECT_EQ(Extract(ctx, req)[0].status.code(),
            StatusCode::kSkippedKindMismatch);
  req.kind = ArchiveKind::kCabWithZip;
  // A CAB with no ZIP inside.
  EXPECT_EQ(Extract(ctx, req)[0].status.code(), StatusCode::kNoInnerArchive);
}

TEST(ExtractCabTest, ToFolderAndFromDisk) {
  const std::vector<CabFolderSpec> folders = {
      Folder(CabCompression::kLzx, Package(100), 18),
      Folder(CabCompression::kNone, Package(101)),
  };
  const auto cab = CabBuilder::Build(folders);
  const fs::path dir = fs::temp_directory_path() / "fbme_cab_test";
  fs::remove_all(dir);
  fs::create_directories(dir);
  const fs::path path = dir / "pkg.cab";
  std::ofstream(path, std::ios::binary)
      .write(reinterpret_cast<const char*>(cab.data()),
             static_cast<std::streamsize>(cab.size()));
  for (const IoMode mode : {IoMode::kRead, IoMode::kMap}) {
    fs::remove_all(dir / "out");
    Request req;
    req.kind = ArchiveKind::kCab;
    req.archives = {path.string()};
    req.folder = "drivers/x64";
    req.match = Match::Ext({".sys"});
    req.io.mode = mode;
    req.output = Output::ToFolder((dir / "out").string(),
                                  {.layout = FolderLayout::kRelativeToFolder,
                                   .overwrite = Overwrite::kRename});
    Context ctx;
    const Manifest m = Extract(ctx, req);
    // Both folders hold the same paths: the second copy is renamed.
    EXPECT_EQ(m.Summary().files_ok, 6u);
    std::ifstream in(dir / "out" / "sub" / "big.sys", std::ios::binary);
    const std::string got(std::istreambuf_iterator<char>(in), {});
    EXPECT_EQ(got, folders[0].files[4].data);
    std::ifstream in2(dir / "out" / "sub" / "big (1).sys", std::ios::binary);
    const std::string got2(std::istreambuf_iterator<char>(in2), {});
    EXPECT_EQ(got2, folders[1].files[4].data);
  }
  fs::remove_all(dir);
}

TEST(ExtractCabTest, BigFileWholeAndInPieces) {
  // 3 MB: bigger than one 1 MB output piece in whole-file delivery.
  const std::vector<CabFolderSpec> folders = {
      Folder(CabCompression::kLzx,
             {{.name = "drivers\\a.sys", .data = Text(10000, 110)},
              {.name = "drivers\\huge.sys", .data = Text(3 << 20, 111)},
              {.name = "drivers\\b.sys", .data = Noise(5000, 112)}},
             21)};
  const auto cab = CabBuilder::Build(folders);
  const auto want = Expected(folders, "drivers/", ".sys");
  EXPECT_EQ(RunCallback(cab, {}), want);
  EXPECT_EQ(RunCallback(cab, {.whole_file = false, .chunk_size = 1 << 20}),
            want);
}

}  // namespace
}  // namespace fbme
