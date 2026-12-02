// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// End-to-end tests of streamed inner ZIPs (kCabWithZip with
// InnerZipMode::kStream): the same results as decoding the inner ZIP
// into memory, data descriptors, local headers that lie, the fallback,
// and failures while streaming.

#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <tuple>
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
using testing::CabFolderSpec;
using testing::CabOptions;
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

std::string Random(size_t n, uint32_t seed) {
  std::mt19937 rng(seed);
  std::string s(n, '\0');
  for (char& c : s) c = static_cast<char>(rng());
  return s;
}

std::string AsString(const std::vector<uint8_t>& v) {
  return std::string(v.begin(), v.end());
}

// Every way an entry can be stored, with files that span many pieces.
std::vector<ZipEntrySpec> Entries(uint32_t seed) {
  return {
      {.name = "drivers/x64/a.sys", .data = Text(3'000'000, seed), .method = 8},
      {.name = "drivers/x64/b.sys",
       .data = Random(1'500'000, seed + 1),
       .unix_mtime = 1'700'000'000,
       .unix_mode = 0100755},
      {.name = "drivers/x64/c.sys",
       .data = Text(200'000, seed + 2),
       .method = 8,
       .data_descriptor = true},
      {.name = "drivers/x64/d.sys",
       .data = Text(50'000, seed + 3),
       .method = 8,
       .data_descriptor = true,
       .descriptor_signature = false},
      {.name = "drivers/x64/e.sys",
       .data = Text(30'000, seed + 4),
       .method = 9},
      {.name = "drivers/x64/empty.sys", .data = ""},
      {.name = "drivers/x64/skip.txt",
       .data = Text(70'000, seed + 5),
       .method = 8,
       .data_descriptor = true},
      {.name = "other/f.sys", .data = Text(9'000, seed + 6), .method = 8},
      {.name = "drivers/x64/sub/g.sys", .data = "tiny", .method = 8},
      {.name = "drivers/x64/big_dd.sys",
       .data = Text(2'500'000, seed + 7),
       .method = 8,
       .data_descriptor = true},
  };
}

// Two inner ZIPs in one folder, one in a second folder.
std::vector<uint8_t> MakeCab(CabCompression c) {
  CabFolderSpec f1;
  f1.compression = c;
  f1.lzx.window_bits = 17;
  f1.files = {{.name = "pkg\\one.zip",
               .data = AsString(ZipBuilder::Build(Entries(10)))},
              {.name = "drivers\\x64\\direct.sys", .data = "never"},
              {.name = "pkg\\two.zip",
               .data = AsString(ZipBuilder::Build(Entries(20)))}};
  CabFolderSpec f2 = f1;
  f2.files = {
      {.name = "three.zip", .data = AsString(ZipBuilder::Build(Entries(30)))}};
  return CabBuilder::Build({f1, f2});
}

std::map<std::string, std::string> Expected() {
  std::map<std::string, std::string> want;
  for (const auto& [inner, seed] :
       std::vector<std::pair<std::string, uint32_t>>{
           {"pkg/one.zip", 10}, {"pkg/two.zip", 20}, {"three.zip", 30}}) {
    for (const ZipEntrySpec& e : Entries(seed)) {
      if (e.name.starts_with("drivers/x64/") && e.name.ends_with(".sys")) {
        want[inner + "|" + e.name] = e.data;
      }
    }
  }
  return want;
}

Request MakeRequest(const std::vector<uint8_t>& cab, InnerZipMode mode,
                    Output output) {
  Request req;
  req.kind = ArchiveKind::kCabWithZip;
  req.archives = {ArchiveInput::FromMemory("outer.cab", cab)};
  req.folder = "drivers/x64";
  req.match = Match::Ext({".sys"});
  req.inner_zip_mode = mode;
  req.output = std::move(output);
  return req;
}

struct Collector {
  std::mutex mutex;
  std::map<std::string, std::string> data;  // "inner|path" -> bytes.
  std::map<std::string, int> completed;     // Last chunks seen.
  CallbackAction Add(const FileRecord& r, const Chunk& c) {
    std::lock_guard<std::mutex> lock(mutex);
    EXPECT_NE(r.inner, nullptr);
    const std::string key =
        std::string(r.inner != nullptr ? r.inner->path : "") + "|" +
        std::string(r.path);
    data[key].append(reinterpret_cast<const char*>(c.data.data()),
                     c.data.size());
    if (c.last) ++completed[key];
    return CallbackAction::kContinue;
  }
};

// What a request delivers, and its Manifest.
struct Outcome {
  std::map<std::string, std::string> data;
  std::map<std::string, int> completed;
  Manifest manifest;
};

Outcome Deliver(const std::vector<uint8_t>& cab, InnerZipMode mode,
                CallbackOptions options = {}) {
  Context ctx;
  Collector c;
  Outcome run;
  run.manifest = Extract(
      ctx, MakeRequest(
               cab, mode,
               Output::Callback([&](const FileRecord& r,
                                    const Chunk& ch) { return c.Add(r, ch); },
                                options)));
  run.data = std::move(c.data);
  run.completed = std::move(c.completed);
  return run;
}

// What a Manifest says about each file, comparable across modes.
using Fact = std::tuple<StatusCode, uint32_t, uint64_t, uint64_t, LocationKind,
                        uint64_t, uint64_t, uint32_t, int64_t>;
std::map<std::string, Fact> Facts(const Manifest& m) {
  std::map<std::string, Fact> out;
  for (const FileRecord& r : m) {
    EXPECT_NE(r.inner, nullptr);
    const std::string key =
        std::string(r.inner != nullptr ? r.inner->path : "") + "|" +
        std::string(r.path);
    const ByteRange range =
        r.location.ranges.empty() ? ByteRange{} : r.location.ranges[0];
    EXPECT_TRUE(
        out.emplace(key,
                    Fact{r.status.code(), r.crc32, r.uncompressed_size,
                         r.compressed_size, r.location.inner_kind, range.offset,
                         range.length, r.unix_mode, r.modified_time})
            .second)
        << "twice: " << key;
  }
  return out;
}

TEST(ZipStreamTest, SameResultsAsMaterializing) {
  const std::map<std::string, std::string> want = Expected();
  for (const CabCompression c :
       {CabCompression::kNone, CabCompression::kMszip, CabCompression::kLzx}) {
    SCOPED_TRACE(static_cast<int>(c));
    const std::vector<uint8_t> cab = MakeCab(c);
    const Outcome materialized = Deliver(cab, InnerZipMode::kMaterialize);
    EXPECT_EQ(materialized.data, want);
    const std::map<std::string, Fact> facts = Facts(materialized.manifest);
    for (const CallbackOptions& options :
         {CallbackOptions{},
          CallbackOptions{
              .parallel = false, .whole_file = false, .chunk_size = 4096},
          CallbackOptions{.whole_file = false, .chunk_size = 64 << 10}}) {
      const Outcome streamed = Deliver(cab, InnerZipMode::kStream, options);
      EXPECT_EQ(streamed.data, want);
      for (const auto& [key, n] : streamed.completed) {
        EXPECT_EQ(n, 1) << key;
      }
      EXPECT_EQ(streamed.completed.size(), want.size());
      EXPECT_EQ(Facts(streamed.manifest), facts);
    }
  }
}

TEST(ZipStreamTest, NeverHoldsTheInnerZipWhole) {
  // Far too big to decode into memory, but streaming does not need to.
  const std::vector<uint8_t> cab = MakeCab(CabCompression::kMszip);
  Context ctx;
  Request req =
      MakeRequest(cab, InnerZipMode::kMaterialize,
                  Output::Callback([](const FileRecord&, ByteView) {}));
  req.limits.max_inner_archive = 100'000;
  EXPECT_EQ(Extract(ctx, req).Summary().files_ok, 0u);
  req.inner_zip_mode = InnerZipMode::kStream;
  EXPECT_EQ(Extract(ctx, req).Summary().files_ok, Expected().size());
}

TEST(ZipStreamTest, FolderOutput) {
  const fs::path dir = fs::temp_directory_path() / "fbme_zip_stream_folder";
  const std::vector<uint8_t> cab = MakeCab(CabCompression::kLzx);
  for (const FolderLayout layout :
       {FolderLayout::kPerArchive, FolderLayout::kFlat}) {
    fs::remove_all(dir);
    Context ctx;
    Request req =
        MakeRequest(cab, InnerZipMode::kStream,
                    Output::ToFolder(dir.string(), {.layout = layout}));
    req.archives = {ArchiveInput::FromMemory("/in/drv.cab", cab)};
    const Manifest m = Extract(ctx, req);
    const std::map<std::string, std::string> want = Expected();
    EXPECT_EQ(m.Summary().files_ok, want.size());
    std::set<std::string> written;
    for (const FileRecord& r : m) {
      ASSERT_TRUE(r.status.ok()) << r.path;
      const std::string key =
          std::string(r.inner->path) + "|" + std::string(r.path);
      std::ifstream in(fs::path(std::string(r.disk_path)), std::ios::binary);
      const std::string got(std::istreambuf_iterator<char>(in), {});
      EXPECT_EQ(got, want.at(key)) << r.disk_path;
      EXPECT_TRUE(written.insert(std::string(r.disk_path)).second);
    }
    if (layout == FolderLayout::kPerArchive) {
      EXPECT_TRUE(
          fs::exists(dir / "drv" / "pkg" / "two.zip" / "sub" / "g.sys"));
    }
  }
  fs::remove_all(dir);
}

TEST(ZipStreamTest, LocationsPointIntoTheInnerZip) {
  const std::string inner = AsString(ZipBuilder::Build(Entries(40)));
  CabFolderSpec f;
  f.compression = CabCompression::kMszip;
  f.files = {{.name = "p.zip", .data = inner}};
  const std::vector<uint8_t> cab = CabBuilder::Build({f});
  Context ctx;
  const Manifest m = Extract(
      ctx, MakeRequest(cab, InnerZipMode::kStream, Output::Locations()));
  size_t files = 0;
  libdeflate_decompressor* d = libdeflate_alloc_decompressor();
  for (const FileRecord& r : m) {
    ASSERT_TRUE(r.status.ok()) << r.path;
    ASSERT_EQ(r.location.kind, LocationKind::kNested);
    EXPECT_FALSE(r.location.directly_readable);
    ASSERT_EQ(r.location.ranges.size(), 1u);
    const ByteRange br = r.location.ranges[0];
    ASSERT_LE(br.offset + br.length, inner.size());
    std::string bytes(r.uncompressed_size, '\0');
    if (r.location.inner_kind == LocationKind::kPhysicalRaw) {
      bytes = inner.substr(br.offset, br.length);
    } else {
      ASSERT_EQ(r.location.inner_kind, LocationKind::kPhysicalCompressed);
      if (r.method == Method::kDeflate) {
        ASSERT_EQ(libdeflate_deflate_decompress(d, inner.data() + br.offset,
                                                br.length, bytes.data(),
                                                bytes.size(), nullptr),
                  LIBDEFLATE_SUCCESS)
            << r.path;
      } else {
        continue;  // Deflate64: libdeflate cannot check it.
      }
    }
    EXPECT_EQ(libdeflate_crc32(0, bytes.data(), bytes.size()), r.crc32)
        << r.path;
    ++files;
  }
  libdeflate_free_decompressor(d);
  EXPECT_EQ(files, 7u);
}

// An inner ZIP whose local headers disagree with its directory.
std::vector<uint8_t> LyingCab() {
  const std::string zip = AsString(ZipBuilder::Build({
      {.name = "drivers/x64/good.sys", .data = Text(40'000, 1), .method = 8},
      // The stream shows a match, the directory names a file that is not
      // one.
      {.name = "notes/readme.txt",
       .data = "evil",
       .local_name = "drivers/x64/evil.sys"},
      // The directory names a match the stream hides.
      {.name = "drivers/x64/hidden.sys",
       .data = "hidden",
       .local_name = "junk.bin"},
      {.name = "drivers/x64/crc.sys", .data = "crc", .local_crc_xor = 1},
  }));
  CabFolderSpec f;
  f.compression = CabCompression::kLzx;
  f.lzx.window_bits = 16;
  f.files = {{.name = "lies.zip", .data = zip}};
  return CabBuilder::Build({f});
}

TEST(ZipStreamTest, LocalHeadersThatLieAreCaught) {
  const std::vector<uint8_t> cab = LyingCab();
  std::map<std::string, StatusCode> status;
  const Outcome streamed = Deliver(cab, InnerZipMode::kStream);
  for (const FileRecord& r : streamed.manifest) {
    status[std::string(r.path)] = r.status.code();
  }
  EXPECT_EQ(status,
            (std::map<std::string, StatusCode>{
                {"drivers/x64/good.sys", StatusCode::kOk},
                {"drivers/x64/evil.sys", StatusCode::kDirectoryMismatch},
                {"drivers/x64/hidden.sys", StatusCode::kDirectoryMismatch},
                {"drivers/x64/crc.sys", StatusCode::kDirectoryMismatch},
            }));
  // The lie was delivered before the directory showed it.
  EXPECT_EQ(streamed.data.at("lies.zip|drivers/x64/evil.sys"), "evil");

  // The strict mode trusts only the directory.
  status.clear();
  for (const FileRecord& r :
       Deliver(cab, InnerZipMode::kMaterialize).manifest) {
    status[std::string(r.path)] = r.status.code();
  }
  EXPECT_EQ(status, (std::map<std::string, StatusCode>{
                        {"drivers/x64/good.sys", StatusCode::kOk},
                        {"drivers/x64/hidden.sys", StatusCode::kOk},
                        {"drivers/x64/crc.sys", StatusCode::kOk},
                    }));

  // In folder mode the written lie is deleted again.
  const fs::path dir = fs::temp_directory_path() / "fbme_zip_stream_lies";
  fs::remove_all(dir);
  Context ctx;
  const Manifest m = Extract(ctx, MakeRequest(cab, InnerZipMode::kStream,
                                              Output::ToFolder(dir.string())));
  for (const FileRecord& r : m) {
    EXPECT_EQ(r.disk_path.empty(), !r.status.ok()) << r.path;
  }
  std::set<std::string> on_disk;
  for (const auto& e : fs::recursive_directory_iterator(dir)) {
    if (e.is_regular_file()) on_disk.insert(e.path().filename().string());
  }
  EXPECT_EQ(on_disk, std::set<std::string>{"good.sys"});
  fs::remove_all(dir);
}

TEST(ZipStreamTest, FallsBackWithoutDeliveringTwice) {
  // A stored entry with a data descriptor: its end cannot be found while
  // streaming, so the inner ZIP is decoded into memory after all.
  const std::vector<ZipEntrySpec> entries = {
      {.name = "drivers/x64/a.sys", .data = Text(90'000, 2), .method = 8},
      {.name = "drivers/x64/stored_dd.sys",
       .data = Text(5'000, 3),
       .data_descriptor = true},
      {.name = "drivers/x64/c.sys", .data = Text(7'000, 4), .method = 8},
  };
  CabFolderSpec f;
  f.compression = CabCompression::kMszip;
  f.files = {{.name = "fb.zip", .data = AsString(ZipBuilder::Build(entries))}};
  const std::vector<uint8_t> cab = CabBuilder::Build({f});
  for (const CallbackOptions& options :
       {CallbackOptions{},
        CallbackOptions{
            .parallel = false, .whole_file = false, .chunk_size = 1000}}) {
    const Outcome run = Deliver(cab, InnerZipMode::kStream, options);
    std::map<std::string, std::string> want;
    for (const ZipEntrySpec& e : entries) want["fb.zip|" + e.name] = e.data;
    EXPECT_EQ(run.data, want);
    for (const auto& [key, n] : run.completed) EXPECT_EQ(n, 1) << key;
    EXPECT_EQ(run.manifest.size(), 3u);
    EXPECT_EQ(run.manifest.Summary().files_ok, 3u);
    std::set<std::string> paths;
    for (const FileRecord& r : run.manifest) {
      EXPECT_TRUE(paths.insert(std::string(r.path)).second) << r.path;
      EXPECT_EQ(r.location.kind, LocationKind::kNested);
    }
  }
}

TEST(ZipStreamTest, FailuresWhileStreaming) {
  const std::string zip = AsString(ZipBuilder::Build(Entries(50)));
  CabFolderSpec f;
  f.compression = CabCompression::kMszip;
  f.files = {{.name = "broken.zip", .data = zip}};
  // A damaged CAB block halfway through the inner ZIP (32 KB each).
  CabOptions o;
  o.corrupt_block = static_cast<int>(zip.size() / (32 << 10) / 2);
  const std::vector<uint8_t> cab = CabBuilder::Build({f}, o);
  const Outcome run = Deliver(cab, InnerZipMode::kStream);
  bool archive_failed = false;
  int failed_files = 0;
  for (const FileRecord& r : run.manifest) {
    if (r.type == RecordType::kArchive) {
      archive_failed = true;
      EXPECT_EQ(r.status.code(), StatusCode::kCabChecksumMismatch);
      ASSERT_NE(r.inner, nullptr);
      EXPECT_EQ(r.inner->path, "broken.zip");
    } else if (!r.status.ok()) {
      // The file being decoded when the damage came fails with it.
      EXPECT_EQ(r.status.code(), StatusCode::kCabChecksumMismatch) << r.path;
      ++failed_files;
    }
  }
  EXPECT_TRUE(archive_failed);
  EXPECT_EQ(failed_files, 1);

  // Stopping on the first file stops the stream.
  Context ctx;
  const Manifest m = Extract(
      ctx, MakeRequest(MakeCab(CabCompression::kLzx), InnerZipMode::kStream,
                       Output::Callback(
                           [](const FileRecord&, ByteView) {
                             return CallbackAction::kStopAll;
                           },
                           {.parallel = false, .whole_file = true})));
  EXPECT_EQ(m.Summary().files_ok, 1u);
  bool cancelled = false;
  for (const FileRecord& r : m) {
    cancelled |= r.status.code() == StatusCode::kCancelled;
  }
  EXPECT_TRUE(cancelled);
}

TEST(ZipStreamTest, NotAZipAfterAll) {
  CabFolderSpec f;
  f.compression = CabCompression::kLzx;
  f.lzx.window_bits = 16;
  f.files = {{.name = "fake.zip", .data = Text(100'000, 6)},
             {.name = "real.zip",
              .data = AsString(ZipBuilder::Build(
                  {{.name = "drivers/x64/r.sys", .data = "r"}}))}};
  const Outcome run = Deliver(CabBuilder::Build({f}), InnerZipMode::kStream);
  ASSERT_EQ(run.manifest.size(), 1u);
  EXPECT_EQ(run.manifest[0].path, "drivers/x64/r.sys");
  EXPECT_TRUE(run.manifest[0].status.ok());
}

TEST(ZipStreamTest, ModeFromC) {
  fbme_context* ctx = nullptr;
  ASSERT_EQ(fbme_context_create(nullptr, &ctx), FBME_OK);
  fbme_request req = {};
  req.size = sizeof(req);
  req.kind = FBME_KIND_CAB_WITH_ZIP;
  req.inner_zip_mode = FBME_INNER_ZIP_MATERIALIZE;
  fbme_manifest* m = nullptr;
  ASSERT_EQ(fbme_extract(ctx, &req, &m), FBME_OK);
  fbme_manifest_free(m);
  req.inner_zip_mode = 7;
  EXPECT_EQ(fbme_extract(ctx, &req, &m), FBME_INVALID_ARGUMENT);
  fbme_context_destroy(ctx);
}

}  // namespace
}  // namespace fbme
