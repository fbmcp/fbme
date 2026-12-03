// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Micro-benchmarks for fbme's building blocks and the ZIP directory path,
// plus libdeflate as the baseline every later decoder is compared against.
//
// Usage: fbme_bench [filter]   (runs only benchmarks whose name contains it)

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "libdeflate.h"
#include "tests/cab_builder.h"
#include "tests/zip_builder.h"

#include "fbme/fbme.h"
#include "src/codecs/inflate.h"
#include "src/core/arena.h"
#include "src/core/bit_reader.h"
#include "src/platform/cpu.h"
#include "src/platform/thread_pool.h"

namespace fbme::internal {
namespace {

// Keeps the optimiser from deleting benchmark work.
template <typename T>
void DoNotOptimize(const T& value) {
#if defined(_MSC_VER) && !defined(__clang__)
  static volatile T sink;
  sink = value;
#else
  asm volatile("" : : "r,m"(value) : "memory");
#endif
}

// Runs `fn` `runs` times and returns the median time in seconds.
template <typename Fn>
double MedianSeconds(int runs, Fn&& fn) {
  std::vector<double> times;
  for (int i = 0; i < runs; ++i) {
    const auto start = std::chrono::steady_clock::now();
    fn();
    const auto end = std::chrono::steady_clock::now();
    times.push_back(std::chrono::duration<double>(end - start).count());
  }
  std::sort(times.begin(), times.end());
  return times[times.size() / 2];
}

void Report(std::string_view name, double seconds, double bytes,
            double items = 0) {
  std::printf("%-34s %10.3f ms", std::string(name).c_str(), seconds * 1e3);
  if (bytes > 0) std::printf("  %8.2f GB/s", bytes / seconds / 1e9);
  if (items > 0) std::printf("  %10.1f M items/s", items / seconds / 1e6);
  std::printf("\n");
}

// Text-like data that compresses about 3-4x, similar to source code.
std::vector<uint8_t> MakeCorpus(size_t size) {
  static const char* const kWords[] = {
      "archive", "folder", "extract", "inflate", "cabinet", "window",
      "return",  "static", "const",   "uint8_t", "{",       "}",
      "(",       ")",      ";",       "\n",      "    ",    "if"};
  std::mt19937 rng(1);
  std::vector<uint8_t> out;
  out.reserve(size + 16);
  while (out.size() < size) {
    const char* w = kWords[rng() % (sizeof(kWords) / sizeof(kWords[0]))];
    out.insert(out.end(), w, w + std::strlen(w));
    out.push_back(rng() % 4 == 0 ? '\n' : ' ');
  }
  out.resize(size);
  return out;
}

void BenchArena() {
  Result<Arena> arena = Arena::Create(size_t{256} << 20);
  constexpr int kAllocs = 1'000'000;
  const double t = MedianSeconds(9, [&] {
    arena->Reset();
    for (int i = 0; i < kAllocs; ++i) {
      DoNotOptimize(arena->Allocate(24 + (i & 63), 8));
    }
  });
  Report("arena/allocate_small", t, 0, kAllocs);
}

void BenchLsbBitReader(const std::vector<uint8_t>& data) {
  const double t = MedianSeconds(9, [&] {
    LsbBitReader r(data.data(), data.data() + data.size());
    // Each width depends on the previous value, like a real decoder, so
    // the compiler cannot precompute or vectorise the reads.
    uint32_t v = 0;
    uint32_t sum = 0;
    while (r.CanRefillFast()) {
      r.RefillFast();
      for (int k = 0; k < 3; ++k) {  // At most 3 * 16 <= 56 bits.
        v = r.Read(1 + (v & 15));
        sum += v;
      }
    }
    DoNotOptimize(sum);
  });
  Report("bit_reader/lsb_refill_read", t, static_cast<double>(data.size()));
}

void BenchMsbBitReader(const std::vector<uint8_t>& data) {
  const double t = MedianSeconds(9, [&] {
    MsbWordBitReader r(data.data(), data.data() + data.size());
    uint32_t v = 0;
    uint32_t sum = 0;
    while (r.CanRefillFast()) {
      r.RefillFast();
      for (int k = 0; k < 2; ++k) {  // At most 2 * 16 <= 32 bits.
        v = r.Read(1 + (v & 15));
        sum += v;
      }
    }
    DoNotOptimize(sum);
  });
  Report("bit_reader/msb_word_refill_read", t,
         static_cast<double>(data.size()));
}

void BenchLibdeflate(const std::vector<uint8_t>& corpus) {
  libdeflate_compressor* c = libdeflate_alloc_compressor(6);
  std::vector<uint8_t> packed(
      libdeflate_deflate_compress_bound(c, corpus.size()));
  packed.resize(libdeflate_deflate_compress(c, corpus.data(), corpus.size(),
                                            packed.data(), packed.size()));
  libdeflate_free_compressor(c);

  libdeflate_decompressor* d = libdeflate_alloc_decompressor();
  std::vector<uint8_t> out(corpus.size());
  const double t = MedianSeconds(9, [&] {
    size_t n = 0;
    libdeflate_deflate_decompress(d, packed.data(), packed.size(), out.data(),
                                  out.size(), &n);
    DoNotOptimize(n);
  });
  libdeflate_free_decompressor(d);
  std::printf("  (ratio %.2f)\n", static_cast<double>(corpus.size()) /
                                      static_cast<double>(packed.size()));
  Report("libdeflate/inflate_output", t, static_cast<double>(corpus.size()));
}

void BenchLibdeflateCrc(const std::vector<uint8_t>& data) {
  const double t = MedianSeconds(
      9, [&] { DoNotOptimize(libdeflate_crc32(0, data.data(), data.size())); });
  Report("libdeflate/crc32", t, static_cast<double>(data.size()));
}

constexpr size_t kInflateChunk = size_t{1} << 20;

// Target: our inflater reaches at least 85% of libdeflate
// (docs/performance/decoders.md).
void BenchInflate(std::string_view label, const std::vector<uint8_t>& data) {
  libdeflate_compressor* c = libdeflate_alloc_compressor(6);
  std::vector<uint8_t> packed(
      libdeflate_deflate_compress_bound(c, data.size()));
  packed.resize(libdeflate_deflate_compress(c, data.data(), data.size(),
                                            packed.data(), packed.size()));
  libdeflate_free_compressor(c);
  std::vector<uint8_t> out(data.size());
  const double bytes = static_cast<double>(data.size());

  libdeflate_decompressor* d = libdeflate_alloc_decompressor();
  const double t_lib = MedianSeconds(9, [&] {
    DoNotOptimize(libdeflate_deflate_decompress(
        d, packed.data(), packed.size(), out.data(), out.size(), nullptr));
  });
  libdeflate_free_decompressor(d);

  auto inflater = std::make_unique<Inflater>();
  const double t_whole = MedianSeconds(9, [&] {
    DoNotOptimize(
        inflater->DecodeWhole(InflateFormat::kDeflate, packed, out).ok());
  });
  if (out != data) std::printf("  MISMATCH in whole-buffer decode\n");

  std::vector<uint8_t> buffer(Inflater::StreamBufferSize(kInflateChunk));
  struct Io {
    std::span<const uint8_t> in;
    size_t pos = 0;
    uint64_t out = 0;
  } io{packed};
  const double t_stream = MedianSeconds(9, [&] {
    io.pos = 0;
    io.out = 0;
    DoNotOptimize(inflater
                      ->DecodeStream(
                          InflateFormat::kDeflate,
                          [](void* ctx) -> std::span<const uint8_t> {
                            auto& s = *static_cast<Io*>(ctx);
                            const size_t n =
                                std::min(s.in.size() - s.pos, kInflateChunk);
                            const auto piece = s.in.subspan(s.pos, n);
                            s.pos += n;
                            return piece;
                          },
                          [](void* ctx, std::span<const uint8_t> piece) {
                            static_cast<Io*>(ctx)->out += piece.size();
                            return true;
                          },
                          &io, buffer, kInflateChunk)
                      .ok());
  });
  std::printf("  %s: ratio %.2f\n", std::string(label).c_str(),
              bytes / static_cast<double>(packed.size()));
  Report("inflate/libdeflate", t_lib, bytes);
  Report("inflate/fbme_whole", t_whole, bytes);
  std::printf("  (%.0f%% of libdeflate)\n", 100 * t_lib / t_whole);
  Report("inflate/fbme_stream_1mb", t_stream, bytes);
  std::printf("  (%.0f%% of libdeflate)\n", 100 * t_lib / t_stream);
}

void BenchThreadPool() {
  const int threads = std::min(GetCpuInfo().performance_cores, 8);
  ThreadPool pool(threads);
  constexpr int kBatches = 20000;
  std::atomic<int> sink{0};
  const double t = MedianSeconds(5, [&] {
    for (int i = 0; i < kBatches; ++i) {
      pool.ParallelFor(static_cast<size_t>(threads),
                       [&](size_t j) { sink.fetch_add(static_cast<int>(j)); });
    }
  });
  Report("thread_pool/tiny_batches", t, 0, kBatches);
}

// Target: a 100,000-entry central directory filtered in about 2 ms, and
// locations for ~5% of the entries in under 5 ms
// (docs/performance/directory-filtering.md).
void BenchZipDirectory() {
  static const char* const kExts[] = {
      ".sys", ".inf", ".dll", ".exe", ".txt", ".xml",     ".cat",
      ".mui", ".png", ".ico", ".cfg", ".ini", ".log",     ".json",
      ".h",   ".cc",  ".md",  ".bin", ".dat", ".manifest"};
  std::vector<fbme::testing::ZipEntrySpec> entries;
  constexpr int kEntries = 100000;
  entries.reserve(kEntries);
  for (int i = 0; i < kEntries; ++i) {
    entries.push_back({.name = "Windows/System32/dir" + std::to_string(i % 97) +
                               "/sub" + std::to_string(i % 7) + "/file" +
                               std::to_string(i) + kExts[i % 20]});
  }
  const std::vector<uint8_t> zip = fbme::testing::ZipBuilder::Build(entries);
  fbme::Context ctx;
  auto run = [&](std::string_view label, std::string folder,
                 fbme::Match match) {
    fbme::Request req;
    req.archives = {fbme::ArchiveInput::FromMemory("bench.zip", zip)};
    req.folder = std::move(folder);
    req.match = std::move(match);
    size_t matches = 0;
    const double t = MedianSeconds(15, [&] {
      const fbme::Manifest m = fbme::Extract(ctx, req);
      matches = m.size();
    });
    Report(label, t, 0, kEntries);
    std::printf("  (%zu matches)\n", matches);
  };
  run("zip/100k_entries_no_match", "", fbme::Match::Ext({".nomatch"}));
  run("zip/100k_entries_5pct_locations", "", fbme::Match::Ext({".sys"}));
  run("zip/100k_entries_folder_ext", "windows/system32/dir5",
      fbme::Match::Ext({".SYS", ".inf"}));

  // The same 5% query on a file read with pread: the 5000 local headers
  // are fetched with merged reads.
  const std::string path =
      (std::filesystem::temp_directory_path() / "fbme_bench_100k.zip").string();
  {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(zip.data()),
              static_cast<std::streamsize>(zip.size()));
  }
  fbme::Request req;
  req.archives = {path};
  req.io.mode = fbme::IoMode::kRead;
  req.match = fbme::Match::Ext({".sys"});
  size_t matches = 0;
  const double t =
      MedianSeconds(15, [&] { matches = fbme::Extract(ctx, req).size(); });
  Report("zip/100k_entries_5pct_pread_file", t, 0, kEntries);
  std::printf("  (%zu matches)\n", matches);
  std::filesystem::remove(path);
}

// End-to-end callback extraction (docs/performance/benchmarks.md): every
// file of a ZIP decoded and handed to a callback that only touches the
// bytes.
void BenchZipCallback(const std::vector<uint8_t>& corpus) {
  constexpr size_t kFiles = 2000;
  constexpr size_t kFileSize = 64 << 10;
  std::vector<fbme::testing::ZipEntrySpec> entries;
  entries.reserve(kFiles);
  for (size_t i = 0; i < kFiles; ++i) {
    const auto* begin =
        corpus.data() + (i * 7919 * 64) % (corpus.size() - kFileSize);
    entries.push_back({.name = "data/file" + std::to_string(i) + ".txt",
                       .data = std::string(begin, begin + kFileSize),
                       .method = static_cast<uint16_t>(i % 10 == 0 ? 0 : 8)});
  }
  const std::vector<uint8_t> zip = fbme::testing::ZipBuilder::Build(entries);
  const double bytes = static_cast<double>(kFiles * kFileSize);
  const int threads = std::min(GetCpuInfo().performance_cores, 8);
  fbme::Context ctx({.threads = threads});
  std::atomic<uint64_t> sink{0};
  auto touch = [&](const fbme::FileRecord&, const fbme::Chunk& c) {
    if (!c.data.empty()) sink += c.data[c.data.size() / 2];
  };
  auto run = [&](std::string_view label, fbme::ArchiveInput input,
                 fbme::CallbackOptions options, fbme::IoMode mode) {
    fbme::Request req;
    req.archives = {std::move(input)};
    req.io.mode = mode;
    req.output = fbme::Output::Callback(touch, options);
    size_t ok = 0;
    const double t = MedianSeconds(
        5, [&] { ok = fbme::Extract(ctx, req).Summary().files_ok; });
    Report(label, t, bytes);
    if (ok != kFiles) std::printf("  ERROR: %zu files ok\n", ok);
  };
  std::printf("  (%zu files of %zu KB, %.0f MB zip, %d threads)\n", kFiles,
              kFileSize >> 10, static_cast<double>(zip.size()) / 1e6, threads);
  const auto mem = fbme::ArchiveInput::FromMemory("bench.zip", zip);
  run("zip_callback/memory_parallel", mem, {}, fbme::IoMode::kAuto);
  run("zip_callback/memory_serial", mem, {.parallel = false},
      fbme::IoMode::kAuto);
  run("zip_callback/memory_chunked_256k", mem,
      {.whole_file = false, .chunk_size = 256 << 10}, fbme::IoMode::kAuto);

  const std::string path =
      (std::filesystem::temp_directory_path() / "fbme_bench.zip").string();
  {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(zip.data()),
              static_cast<std::streamsize>(zip.size()));
  }
  run("zip_callback/file_pread", path, {}, fbme::IoMode::kRead);
  run("zip_callback/file_mmap", path, {}, fbme::IoMode::kMap);
  std::filesystem::remove(path);
}

// Folder output (docs/performance/folder-writes.md). Each run starts from
// an empty folder, except the "overwrite" run, which replaces the files of
// the previous run. The callback run decodes the same files without
// writing, for comparison.
void BenchZipFolder(const std::vector<uint8_t>& corpus) {
  const int threads = std::min(GetCpuInfo().performance_cores, 8);
  fbme::Context ctx({.threads = threads});
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "fbme_bench_out";
  auto make_zip = [&](size_t files, size_t size, uint16_t method) {
    std::vector<fbme::testing::ZipEntrySpec> entries;
    entries.reserve(files);
    for (size_t i = 0; i < files; ++i) {
      const auto* begin =
          corpus.data() + (i * 7919 * 64) % (corpus.size() - size);
      entries.push_back({.name = "data/d" + std::to_string(i % 50) + "/file" +
                                 std::to_string(i) + ".txt",
                         .data = std::string(begin, begin + size),
                         .method = method});
    }
    return fbme::testing::ZipBuilder::Build(entries);
  };
  auto run = [&](std::string_view label, const std::vector<uint8_t>& zip,
                 size_t files, double bytes, bool to_folder, bool fresh) {
    fbme::Request req;
    req.archives = {fbme::ArchiveInput::FromMemory("bench.zip", zip)};
    if (to_folder) {
      req.output = fbme::Output::ToFolder(dir.string());
    } else {
      req.output = fbme::Output::Callback(
          [](const fbme::FileRecord&, const fbme::Chunk&) {},
          {.whole_file = false, .chunk_size = size_t{4} << 20});
    }
    std::vector<double> times;
    size_t ok = 0;
    std::filesystem::remove_all(dir);
    for (int i = 0; i < 5; ++i) {
      if (fresh) std::filesystem::remove_all(dir);
      const auto start = std::chrono::steady_clock::now();
      ok = fbme::Extract(ctx, req).Summary().files_ok;
      times.push_back(std::chrono::duration<double>(
                          std::chrono::steady_clock::now() - start)
                          .count());
    }
    std::sort(times.begin(), times.end());
    Report(label, times[2], bytes, static_cast<double>(files));
    if (ok != files) std::printf("  ERROR: %zu files ok\n", ok);
  };
  std::printf("  (%d threads, output in %s)\n", threads, dir.c_str());
  {
    const std::vector<uint8_t> zip = make_zip(2000, 64 << 10, 8);
    const double bytes = 2000.0 * (64 << 10);
    run("zip_folder/2000x64k_callback_only", zip, 2000, bytes, false, true);
    run("zip_folder/2000x64k_fresh", zip, 2000, bytes, true, true);
    run("zip_folder/2000x64k_overwrite", zip, 2000, bytes, true, false);
  }
  {
    const std::vector<uint8_t> zip = make_zip(20000, 4 << 10, 0);
    const double bytes = 20000.0 * (4 << 10);
    run("zip_folder/20000x4k_stored_fresh", zip, 20000, bytes, true, true);
  }
  {
    const std::vector<uint8_t> zip = make_zip(1, size_t{48} << 20, 8);
    const double bytes = static_cast<double>(size_t{48} << 20);
    run("zip_folder/1x48m_callback_only", zip, 1, bytes, false, true);
    run("zip_folder/1x48m_fresh", zip, 1, bytes, true, true);
  }
  std::filesystem::remove_all(dir);
}

// CAB folders (docs/performance/decoders.md): one folder decodes on one
// thread, so this is the single-thread speed of each method. Output is
// measured in bytes of the matched files. The test writer compresses less
// well than makecab, so real LZX CABs decode somewhat faster per output
// byte.
void BenchCab(const std::vector<uint8_t>& corpus) {
  constexpr size_t kSize = size_t{24} << 20;
  // Text from the corpus, with a stretch of x86-like code for E8.
  std::string data(corpus.begin(), corpus.begin() + kSize);
  std::mt19937 rng(9);
  for (size_t i = 0; i < kSize / 4; i += 5) {
    data[i] = static_cast<char>(0xE8);
    const uint32_t t = rng() % 4000000;
    std::memcpy(data.data() + i + 1, &t, 4);
  }
  std::vector<fbme::testing::CabFileSpec> files;
  for (size_t off = 0; off < kSize; off += size_t{1} << 20) {
    files.push_back({.name = "drivers\\f" + std::to_string(off >> 20) + ".sys",
                     .data = data.substr(off, size_t{1} << 20)});
  }
  fbme::Context ctx;
  for (const auto c : {fbme::testing::CabCompression::kNone,
                       fbme::testing::CabCompression::kMszip,
                       fbme::testing::CabCompression::kLzx}) {
    fbme::testing::CabFolderSpec f;
    f.compression = c;
    f.files = files;
    f.lzx.window_bits = 21;
    f.lzx.e8_size = 12000000;
    f.lzx.blocks = {fbme::testing::LzxBlock::kAligned};
    f.lzx.block_size = 1 << 20;
    f.lzx.chain_depth = 8;
    const std::vector<uint8_t> cab = fbme::testing::CabBuilder::Build({f});
    fbme::Request req;
    req.kind = fbme::ArchiveKind::kCab;
    req.archives = {fbme::ArchiveInput::FromMemory("bench.cab", cab)};
    req.output = fbme::Output::Callback(
        [](const fbme::FileRecord&, const fbme::Chunk&) {},
        {.whole_file = false, .chunk_size = size_t{1} << 20});
    size_t ok = 0;
    const double t = MedianSeconds(
        5, [&] { ok = fbme::Extract(ctx, req).Summary().files_ok; });
    const char* label =
        c == fbme::testing::CabCompression::kNone    ? "cab/stored_1_thread"
        : c == fbme::testing::CabCompression::kMszip ? "cab/mszip_1_thread"
                                                     : "cab/lzx21_e8_1_thread";
    Report(label, t, static_cast<double>(kSize));
    std::printf("  (ratio %.2f)\n",
                static_cast<double>(kSize) / static_cast<double>(cab.size()));
    if (ok != files.size()) std::printf("  ERROR: %zu files ok\n", ok);
  }
}

// Nested kinds (docs/features/nested-archives.md): 24 MB of matched files
// inside an inner archive. ZipWithCab: an LZX CAB stored in, or deflated
// in, a ZIP. CabWithZip: a ZIP of deflated files in an MSZIP CAB folder,
// streamed or decoded into memory first.
void BenchNested(const std::vector<uint8_t>& corpus) {
  constexpr size_t kSize = size_t{24} << 20;
  constexpr size_t kFile = size_t{1} << 20;
  const std::string data(corpus.begin(), corpus.begin() + kSize);
  fbme::Context ctx;
  auto run = [&](std::string_view label, fbme::ArchiveKind kind,
                 const std::vector<uint8_t>& outer, fbme::InnerZipMode mode) {
    fbme::Request req;
    req.kind = kind;
    req.archives = {fbme::ArchiveInput::FromMemory("bench.bin", outer)};
    req.inner_zip_mode = mode;
    req.match = fbme::Match::Ext({".sys"});
    req.output = fbme::Output::Callback(
        [](const fbme::FileRecord&, const fbme::Chunk&) {},
        {.whole_file = false, .chunk_size = kFile});
    size_t ok = 0;
    const double t = MedianSeconds(
        5, [&] { ok = fbme::Extract(ctx, req).Summary().files_ok; });
    Report(label, t, static_cast<double>(kSize));
    if (ok != kSize / kFile) std::printf("  ERROR: %zu files ok\n", ok);
  };

  // ZipWithCab.
  std::vector<fbme::testing::CabFileSpec> cab_files;
  for (size_t off = 0; off < kSize; off += kFile) {
    cab_files.push_back(
        {.name = "drivers\\f" + std::to_string(off / kFile) + ".sys",
         .data = data.substr(off, kFile)});
  }
  fbme::testing::CabFolderSpec folder;
  folder.compression = fbme::testing::CabCompression::kLzx;
  folder.files = cab_files;
  folder.lzx.window_bits = 21;
  folder.lzx.chain_depth = 8;
  const std::vector<uint8_t> cab = fbme::testing::CabBuilder::Build({folder});
  const std::string cab_bytes(cab.begin(), cab.end());
  for (const uint16_t method : {uint16_t{0}, uint16_t{8}}) {
    const std::vector<uint8_t> zip = fbme::testing::ZipBuilder::Build(
        {{.name = "payload/drivers.cab", .data = cab_bytes, .method = method}});
    run(method == 0 ? "nested/zip_with_stored_lzx_cab"
                    : "nested/zip_with_deflated_lzx_cab",
        fbme::ArchiveKind::kZipWithCab, zip, fbme::InnerZipMode::kStream);
  }

  // CabWithZip.
  std::vector<fbme::testing::ZipEntrySpec> entries;
  for (size_t off = 0; off < kSize; off += kFile) {
    entries.push_back(
        {.name = "drivers/f" + std::to_string(off / kFile) + ".sys",
         .data = data.substr(off, kFile),
         .method = 8});
  }
  const std::vector<uint8_t> zip = fbme::testing::ZipBuilder::Build(entries);
  fbme::testing::CabFolderSpec zip_folder;
  zip_folder.compression = fbme::testing::CabCompression::kMszip;
  zip_folder.files = {
      {.name = "pkg.zip", .data = std::string(zip.begin(), zip.end())}};
  const std::vector<uint8_t> outer =
      fbme::testing::CabBuilder::Build({zip_folder});
  run("nested/cab_with_zip_streamed", fbme::ArchiveKind::kCabWithZip, outer,
      fbme::InnerZipMode::kStream);
  run("nested/cab_with_zip_materialized", fbme::ArchiveKind::kCabWithZip, outer,
      fbme::InnerZipMode::kMaterialize);
}

// Many small archives, read with pread and with memory maps (1000 ZIPs
// of 8 files; items are files). See docs/performance/io.md.
void BenchSmallZips(const std::vector<uint8_t>& corpus) {
  constexpr int kZips = 1000;
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "fbme_bench_small";
  std::filesystem::create_directories(dir);
  std::vector<fbme::ArchiveInput> inputs;
  for (int z = 0; z < kZips; ++z) {
    std::vector<fbme::testing::ZipEntrySpec> entries;
    for (int i = 0; i < 8; ++i) {
      const auto* begin = corpus.data() + static_cast<size_t>(z * 8 + i) * 4096;
      entries.push_back({.name = "f" + std::to_string(i) + ".sys",
                         .data = std::string(begin, begin + 6000),
                         .method = 8});
    }
    const std::vector<uint8_t> zip = fbme::testing::ZipBuilder::Build(entries);
    const std::string path =
        (dir / ("z" + std::to_string(z) + ".zip")).string();
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(zip.data()),
              static_cast<std::streamsize>(zip.size()));
    inputs.emplace_back(path);
  }
  fbme::Context ctx;
  for (fbme::IoMode mode : {fbme::IoMode::kRead, fbme::IoMode::kMap}) {
    fbme::Request req;
    req.archives = inputs;
    req.io.mode = mode;
    req.match = fbme::Match::Ext({".sys"});
    req.output =
        fbme::Output::Callback([](const fbme::FileRecord&, ByteView) {});
    size_t ok = 0;
    const double t = MedianSeconds(
        5, [&] { ok = fbme::Extract(ctx, req).Summary().files_ok; });
    Report(mode == fbme::IoMode::kRead ? "small_zips/1000_pread"
                                       : "small_zips/1000_mmap",
           t, 0, kZips * 8);
    if (ok != size_t{kZips} * 8) std::printf("  ERROR: %zu files ok\n", ok);
  }
  std::filesystem::remove_all(dir);
}

}  // namespace
}  // namespace fbme::internal

int main(int argc, char** argv) {  // NOLINT(bugprone-exception-escape)
  using namespace fbme::internal;  // NOLINT(google-build-using-namespace)
  const std::string_view filter = argc > 1 ? argv[1] : "";
  const CpuInfo& cpu = GetCpuInfo();
  std::printf("cpu: %d performance + %d efficiency cores, %d logical\n\n",
              cpu.performance_cores, cpu.efficiency_cores, cpu.logical_cpus);

  const std::vector<uint8_t> corpus = MakeCorpus(size_t{64} << 20);
  auto want = [&](std::string_view name) {
    return filter.empty() || name.find(filter) != std::string_view::npos;
  };
  if (want("arena")) BenchArena();
  if (want("bit_reader")) {
    BenchLsbBitReader(corpus);
    BenchMsbBitReader(corpus);
  }
  if (want("libdeflate")) {
    BenchLibdeflate(corpus);
    BenchLibdeflateCrc(corpus);
  }
  if (want("inflate")) {
    BenchInflate("text", corpus);
    std::vector<uint8_t> mixed = corpus;
    std::mt19937 rng(5);
    for (size_t i = 0; i < mixed.size(); i += 4096) {
      if (rng() % 4 == 0) {
        for (size_t k = i; k < std::min(mixed.size(), i + 4096); ++k) {
          mixed[k] = static_cast<uint8_t>(rng());
        }
      }
    }
    BenchInflate("text with 25% random blocks", mixed);
  }
  if (want("thread_pool")) BenchThreadPool();
  if (want("zip")) BenchZipDirectory();
  if (want("zip_callback")) BenchZipCallback(corpus);
  if (want("small_zips")) BenchSmallZips(corpus);
  if (want("zip_folder")) BenchZipFolder(corpus);
  if (want("cab")) BenchCab(corpus);
  if (want("nested")) BenchNested(corpus);
  return 0;
}
