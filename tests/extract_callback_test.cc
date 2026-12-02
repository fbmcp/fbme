// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// End-to-end tests of Output::Callback for kind kZip: decoding, chunking,
// CRC checks, early stop, cancellation, limits, and the I/O modes.

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "gtest/gtest.h"
#include "tests/zip_builder.h"

#include "fbme/fbme.h"

namespace fbme {
namespace {

using testing::ZipBuilder;
using testing::ZipEntrySpec;

std::string Random(size_t n, uint32_t seed) {
  std::mt19937 rng(seed);
  std::string s(n, '\0');
  for (char& c : s) c = static_cast<char>('a' + rng() % 8);  // Compressible.
  return s;
}

std::vector<ZipEntrySpec> Files() {
  return {
      {.name = "a/stored.bin", .data = Random(5000, 1)},
      {.name = "a/deflate.bin", .data = Random(300000, 2), .method = 8},
      {.name = "a/empty.bin", .data = ""},
      {.name = "a/empty_deflate.bin", .data = "", .method = 8},
      {.name = "a/d64.bin",
       .data = Random(40000, 3) + Random(40000, 3) + std::string(70000, 'z'),
       .method = 9},
      {.name = "a/skip.txt", .data = "not matched"},
  };
}

// Collects every chunk, per path, from any thread.
struct Collector {
  std::mutex mutex;
  std::map<std::string, std::string> data;
  std::map<std::string, int> chunks;
  std::map<std::string, int> lasts;
  std::map<std::string, uint64_t> next_offset;
  bool offsets_ok = true;

  CallbackAction Add(const FileRecord& r, const Chunk& c) {
    std::lock_guard<std::mutex> lock(mutex);
    const std::string path(r.path);
    if (c.offset != next_offset[path]) offsets_ok = false;
    next_offset[path] += c.data.size();
    data[path].append(reinterpret_cast<const char*>(c.data.data()),
                      c.data.size());
    ++chunks[path];
    if (c.last) ++lasts[path];
    return CallbackAction::kContinue;
  }
};

Request MemoryRequest(const std::vector<uint8_t>& zip, Output output) {
  Request req;
  req.archives = {ArchiveInput::FromMemory("mem.zip", zip)};
  req.folder = "a";
  req.match = Match::Ext({".bin"});
  req.output = std::move(output);
  return req;
}

void ExpectAllDelivered(const Manifest& m, Collector& c,
                        const std::vector<ZipEntrySpec>& files) {
  ASSERT_TRUE(m.status().ok());
  EXPECT_TRUE(c.offsets_ok);
  size_t delivered = 0;
  for (const ZipEntrySpec& f : files) {
    if (!f.name.ends_with(".bin")) continue;
    const FileRecord* r = m.Find(f.name);
    ASSERT_NE(r, nullptr) << f.name;
    EXPECT_EQ(r->status, Status::Ok())
        << f.name << " " << StatusCodeName(r->status.code());
    EXPECT_EQ(c.data[f.name], f.data) << f.name;
    EXPECT_EQ(c.lasts[f.name], 1) << f.name;
    ++delivered;
  }
  EXPECT_EQ(c.data.size(), delivered);
}

TEST(ExtractCallbackTest, WholeFilesFromMemory) {
  const std::vector<ZipEntrySpec> files = Files();
  const std::vector<uint8_t> zip = ZipBuilder::Build(files);
  Context ctx({.threads = 4});
  Collector c;
  const Manifest m =
      Extract(ctx, MemoryRequest(zip, Output::Callback([&](const FileRecord& r,
                                                           const Chunk& chunk) {
                                   return c.Add(r, chunk);
                                 })));
  ExpectAllDelivered(m, c, files);
  for (const auto& [path, n] : c.chunks) EXPECT_EQ(n, 1) << path;
}

TEST(ExtractCallbackTest, ChunkedDeliveryInOrder) {
  const std::vector<ZipEntrySpec> files = Files();
  const std::vector<uint8_t> zip = ZipBuilder::Build(files);
  Context ctx({.threads = 4});
  for (size_t chunk : {size_t{1000}, size_t{65536}, size_t{1} << 20}) {
    Collector c;
    const Manifest m = Extract(
        ctx,
        MemoryRequest(zip, Output::Callback(
                               [&](const FileRecord& r, const Chunk& piece) {
                                 return c.Add(r, piece);
                               },
                               {.whole_file = false, .chunk_size = chunk})));
    ExpectAllDelivered(m, c, files);
    EXPECT_GE(c.chunks["a/deflate.bin"],
              static_cast<int>(300000 / std::max<size_t>(chunk, 65536)));
  }
}

TEST(ExtractCallbackTest, SerialModeRunsOnCallerInOrder) {
  const std::vector<ZipEntrySpec> files = Files();
  const std::vector<uint8_t> zip = ZipBuilder::Build(files);
  Context ctx({.threads = 4});
  std::vector<std::string> order;
  std::set<std::thread::id> threads;
  Request req =
      MemoryRequest(zip, Output::Callback(
                             [&](const FileRecord& r, ByteView) {
                               order.emplace_back(r.path);
                               threads.insert(std::this_thread::get_id());
                             },
                             {.parallel = false}));
  req.archives.push_back(ArchiveInput::FromMemory("mem2.zip", zip));
  const Manifest m = Extract(ctx, req);
  ASSERT_TRUE(m.status().ok());
  EXPECT_EQ(threads.size(), 1u);
  EXPECT_EQ(*threads.begin(), std::this_thread::get_id());
  const std::vector<std::string> one = {"a/stored.bin", "a/deflate.bin",
                                        "a/empty.bin", "a/empty_deflate.bin",
                                        "a/d64.bin"};
  std::vector<std::string> expected = one;
  expected.insert(expected.end(), one.begin(), one.end());
  EXPECT_EQ(order, expected);
}

TEST(ExtractCallbackTest, StopAllCancelsTheRest) {
  const std::vector<ZipEntrySpec> files = Files();
  const std::vector<uint8_t> zip = ZipBuilder::Build(files);
  Context ctx({.threads = 4});
  int calls = 0;
  Request req = MemoryRequest(zip, Output::Callback(
                                       [&](const FileRecord&, ByteView) {
                                         ++calls;
                                         return CallbackAction::kStopAll;
                                       },
                                       {.parallel = false}));
  req.archives.push_back(ArchiveInput::FromMemory("mem2.zip", zip));
  const Manifest m = Extract(ctx, req);
  EXPECT_EQ(calls, 1);
  const ManifestSummary s = m.Summary();
  EXPECT_EQ(s.files_ok, 1u);
  // The other 4 files of the first archive are cancelled; the second
  // archive is not even opened.
  int cancelled = 0;
  for (const FileRecord& r : m) {
    if (r.status.code() == StatusCode::kCancelled) ++cancelled;
  }
  EXPECT_EQ(cancelled, 5);
  ASSERT_EQ(m.ForArchive("mem2.zip").size(), 1u);
  EXPECT_EQ(m.ForArchive("mem2.zip")[0].type, RecordType::kArchive);
}

TEST(ExtractCallbackTest, StopAllInParallelStopsEarly) {
  std::vector<ZipEntrySpec> files;
  files.reserve(400);
  for (int i = 0; i < 400; ++i) {
    files.push_back({.name = "a/f" + std::to_string(i) + ".bin",
                     .data = Random(20000, static_cast<uint32_t>(i)),
                     .method = 8});
  }
  const std::vector<uint8_t> zip = ZipBuilder::Build(files);
  Context ctx({.threads = 4});
  std::atomic<int> calls{0};
  const Manifest m = Extract(
      ctx,
      MemoryRequest(zip, Output::Callback([&](const FileRecord&, ByteView) {
                      ++calls;
                      return CallbackAction::kStopAll;
                    })));
  // Each thread finishes at most the file it was decoding.
  EXPECT_GE(calls.load(), 1);
  EXPECT_LE(calls.load(), 4);
  EXPECT_EQ(m.Summary().files_ok, static_cast<size_t>(calls.load()));
}

TEST(ExtractCallbackTest, StopArchiveOnlyStopsThatArchive) {
  const std::vector<ZipEntrySpec> files = Files();
  const std::vector<uint8_t> zip = ZipBuilder::Build(files);
  Context ctx({.threads = 2});
  std::map<std::string, int> per_archive;
  Request req =
      MemoryRequest(zip, Output::Callback(
                             [&](const FileRecord& r, ByteView) {
                               ++per_archive[std::string(r.source_file)];
                               return r.source_file == "mem.zip"
                                          ? CallbackAction::kStopArchive
                                          : CallbackAction::kContinue;
                             },
                             {.parallel = false}));
  req.archives.push_back(ArchiveInput::FromMemory("mem2.zip", zip));
  const Manifest m = Extract(ctx, req);
  EXPECT_EQ(per_archive["mem.zip"], 1);
  EXPECT_EQ(per_archive["mem2.zip"], 5);
}

TEST(ExtractCallbackTest, SkipRestOfFileStopsOnlyThatFile) {
  const std::vector<ZipEntrySpec> files = Files();
  const std::vector<uint8_t> zip = ZipBuilder::Build(files);
  Context ctx({.threads = 2});
  Collector c;
  const Manifest m = Extract(
      ctx, MemoryRequest(zip, Output::Callback(
                                  [&](const FileRecord& r, const Chunk& piece) {
                                    c.Add(r, piece);
                                    return r.path == "a/deflate.bin"
                                               ? CallbackAction::kSkipRestOfFile
                                               : CallbackAction::kContinue;
                                  },
                                  {.whole_file = false, .chunk_size = 4096})));
  EXPECT_EQ(c.chunks["a/deflate.bin"], 1);
  EXPECT_EQ(m.Find("a/deflate.bin")->status, Status(StatusCode::kCancelled, 1));
  EXPECT_EQ(m.Find("a/d64.bin")->status, Status::Ok());
  EXPECT_EQ(c.data["a/d64.bin"], files[4].data);
}

TEST(ExtractCallbackTest, CancelTokenStopsTheRequest) {
  const std::vector<uint8_t> zip = ZipBuilder::Build(Files());
  Context ctx;
  CancelToken token;
  Request req = MemoryRequest(
      zip, Output::Callback(
               [&](const FileRecord&, ByteView) {
                 token.Cancel();  // As if another thread cancelled now.
               },
               {.parallel = false}));
  req.cancel = token;
  req.archives.push_back(ArchiveInput::FromMemory("mem2.zip", zip));
  const Manifest m = Extract(ctx, req);
  EXPECT_EQ(m.Summary().files_ok, 1u);
  EXPECT_EQ(m.ForArchive("mem2.zip")[0].status.code(), StatusCode::kCancelled);

  // A token cancelled before the request cancels every archive.
  const Manifest none = Extract(ctx, req);
  for (const FileRecord& r : none) {
    EXPECT_EQ(r.type, RecordType::kArchive);
    EXPECT_EQ(r.status.code(), StatusCode::kCancelled);
  }
}

TEST(ExtractCallbackTest, BadFilesGetStatusesAndAreNotDelivered) {
  std::vector<ZipEntrySpec> files = {
      {.name = "a/crc.bin", .data = Random(1000, 4), .method = 8, .crc_xor = 1},
      {.name = "a/crc_stored.bin", .data = Random(1000, 5), .crc_xor = 1},
      {.name = "a/short.bin",
       .data = Random(1000, 6),
       .method = 8,
       .declared_size = 999},
      {.name = "a/long.bin",
       .data = Random(1000, 7),
       .method = 9,
       .declared_size = 1001},
      {.name = "a/encrypted.bin", .data = "x", .encrypted_flag = true},
      {.name = "a/lzma.bin", .data = "x", .method = 14},
      {.name = "a/good.bin", .data = Random(1000, 8), .method = 8},
  };
  std::vector<uint8_t> zip = ZipBuilder::Build(files);
  Context ctx;
  Collector c;
  const Manifest m = Extract(
      ctx, MemoryRequest(
               zip, Output::Callback([&](const FileRecord& r, const Chunk& k) {
                 return c.Add(r, k);
               })));
  EXPECT_EQ(m.Find("a/crc.bin")->status.code(), StatusCode::kCrcMismatch);
  EXPECT_EQ(m.Find("a/crc_stored.bin")->status.code(),
            StatusCode::kCrcMismatch);
  EXPECT_EQ(m.Find("a/short.bin")->status.code(),
            StatusCode::kDirectoryMismatch);
  EXPECT_EQ(m.Find("a/long.bin")->status.code(),
            StatusCode::kDirectoryMismatch);
  EXPECT_EQ(m.Find("a/encrypted.bin")->status.code(), StatusCode::kEncrypted);
  EXPECT_EQ(m.Find("a/lzma.bin")->status, Status(StatusCode::kUnsupported, 14));
  EXPECT_EQ(m.Find("a/good.bin")->status, Status::Ok());
  EXPECT_EQ(c.data.size(), 1u);  // Only the good file was handed over.

  // Without the CRC check, the files with a wrong CRC are delivered.
  Collector unchecked;
  const Manifest m2 = Extract(
      ctx, MemoryRequest(zip, Output::Callback(
                                  [&](const FileRecord& r, const Chunk& k) {
                                    return unchecked.Add(r, k);
                                  },
                                  {.verify_crc = false})));
  EXPECT_EQ(m2.Find("a/crc.bin")->status, Status::Ok());
  EXPECT_EQ(unchecked.data["a/crc.bin"], files[0].data);
}

TEST(ExtractCallbackTest, CorruptDataIsReported) {
  std::vector<ZipEntrySpec> files = {
      {.name = "a/bad.bin", .data = Random(50000, 9), .method = 8}};
  std::vector<uint8_t> zip = ZipBuilder::Build(files);
  // Flip bits in the middle of the compressed data.
  zip[30 + files[0].name.size() + 100] ^= 0xFF;
  zip[30 + files[0].name.size() + 101] ^= 0xFF;
  Context ctx;
  for (bool whole : {true, false}) {
    const Manifest m = Extract(
        ctx,
        MemoryRequest(
            zip, Output::Callback([](const FileRecord&, ByteView) {},
                                  {.whole_file = whole, .chunk_size = 4096})));
    const StatusCode code = m.Find("a/bad.bin")->status.code();
    EXPECT_TRUE(code == StatusCode::kCorruptData ||
                code == StatusCode::kCrcMismatch ||
                code == StatusCode::kDirectoryMismatch ||
                code == StatusCode::kTruncated)
        << StatusCodeName(code);
  }
}

TEST(ExtractCallbackTest, Limits) {
  std::vector<ZipEntrySpec> files = {
      {.name = "a/zeros.bin", .data = std::string(4 << 20, '\0'), .method = 8},
      {.name = "a/small.bin", .data = Random(100000, 10), .method = 8},
  };
  const std::vector<uint8_t> zip = ZipBuilder::Build(files);
  Context ctx;
  auto run = [&](Limits limits, CallbackOptions options = {}) {
    Request req = MemoryRequest(
        zip, Output::Callback([](const FileRecord&, ByteView) {}, options));
    req.limits = limits;
    return Extract(ctx, req);
  };
  // 4 MB of zeros shrink about 1000x.
  Manifest m = run({.max_ratio = 100});
  EXPECT_EQ(m.Find("a/zeros.bin")->status,
            Status(StatusCode::kLimitExceeded, 3));
  EXPECT_EQ(m.Find("a/small.bin")->status, Status::Ok());

  m = run({.max_ratio = 0, .max_whole_file = 1 << 20}, {.whole_file = true});
  EXPECT_EQ(m.Find("a/zeros.bin")->status,
            Status(StatusCode::kLimitExceeded, 2));
  // Pieces, the default, have no whole-file limit.
  m = run({.max_ratio = 0, .max_whole_file = 1 << 20});
  EXPECT_EQ(m.Find("a/zeros.bin")->status, Status::Ok());

  m = run({.max_total_output = 200000, .max_ratio = 0}, {.parallel = false});
  EXPECT_EQ(m.Find("a/zeros.bin")->status,
            Status(StatusCode::kLimitExceeded, 4));
  EXPECT_EQ(m.Find("a/small.bin")->status, Status::Ok());
}

TEST(ExtractCallbackTest, RejectsInvalidCallbackOptions) {
  Context ctx;
  Request req;
  req.output = Output::Callback([](const FileRecord&, ByteView) {},
                                {.whole_file = false, .chunk_size = 0});
  EXPECT_EQ(Extract(ctx, req).status().code(), StatusCode::kInvalidArgument);
}

// The same archive on disk, read with pread (with merged reads) and with a
// memory map, delivered whole and in chunks. The big file is streamed from
// disk in chunked mode with pread.
TEST(ExtractCallbackTest, FilesOnDiskInEveryIoMode) {
  std::vector<ZipEntrySpec> files = Files();
  for (int i = 0; i < 300; ++i) {
    files.push_back({.name = "a/small" + std::to_string(i) + ".bin",
                     .data = Random(500 + i, static_cast<uint32_t>(100 + i)),
                     .method = static_cast<uint16_t>(i % 3 == 0 ? 0 : 8)});
  }
  std::mt19937 rng(77);
  std::string big(12 << 20, '\0');  // Incompressible: > 4 MB compressed.
  for (char& ch : big) ch = static_cast<char>(rng());
  files.push_back({.name = "a/big.bin", .data = big, .method = 8});
  files.push_back({.name = "a/big_stored.bin", .data = big.substr(0, 5 << 20)});
  const std::vector<uint8_t> zip = ZipBuilder::Build(files);
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "fbme_callback_disk.zip";
  {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(zip.data()),
              static_cast<std::streamsize>(zip.size()));
  }
  Context ctx({.threads = 4});
  for (IoMode mode : {IoMode::kRead, IoMode::kMap, IoMode::kAuto}) {
    for (bool whole : {true, false}) {
      Collector c;
      Request req;
      req.archives = {path.string()};
      req.folder = "a";
      req.match = Match::Ext({".bin"});
      req.io.mode = mode;
      req.output = Output::Callback(
          [&](const FileRecord& r, const Chunk& k) { return c.Add(r, k); },
          {.whole_file = whole, .chunk_size = 256 << 10});
      const Manifest m = Extract(ctx, req);
      ExpectAllDelivered(m, c, files);
    }
  }
  std::filesystem::remove(path);
}

TEST(ExtractCallbackTest, ManyClientThreadsShareOneContext) {
  const std::vector<ZipEntrySpec> files = Files();
  const std::vector<uint8_t> zip = ZipBuilder::Build(files);
  Context ctx({.threads = 4, .max_active_archives = 2});
  std::vector<std::thread> clients;
  clients.reserve(8);
  std::atomic<int> failures{0};
  for (int t = 0; t < 8; ++t) {
    clients.emplace_back([&] {
      for (int round = 0; round < 5; ++round) {
        std::atomic<int> delivered{0};
        Request req = MemoryRequest(
            zip, Output::Callback(
                     [&](const FileRecord&, ByteView) { ++delivered; }));
        req.archives.push_back(ArchiveInput::FromMemory("b.zip", zip));
        const Manifest m = Extract(ctx, req);
        if (m.Summary().files_ok != 10 || delivered.load() != 10) ++failures;
      }
    });
  }
  for (std::thread& t : clients) t.join();
  EXPECT_EQ(failures.load(), 0);
}

}  // namespace
}  // namespace fbme
