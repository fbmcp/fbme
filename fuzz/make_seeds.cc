// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Writes small seed inputs for every fuzz target, made with the test
// writers, so each campaign starts from inputs that reach deep into the
// formats (nested archives above all: random bytes almost never form a
// CAB that holds a valid ZIP).
//
// Usage: fbme_make_seeds <out dir>
// Writes <out dir>/{zip,cab,lzx,inflate,path}/seed_*.

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "libdeflate.h"
#include "tests/cab_builder.h"
#include "tests/lzx_writer.h"
#include "tests/zip_builder.h"

namespace {

namespace fs = std::filesystem;
using fbme::testing::CabBuilder;
using fbme::testing::CabCompression;
using fbme::testing::CabFolderSpec;
using fbme::testing::CabOptions;
using fbme::testing::LzxBlock;
using fbme::testing::LzxWriter;
using fbme::testing::LzxWriterOptions;
using fbme::testing::ZipBuilder;
using fbme::testing::ZipEntrySpec;

std::string Text(size_t n, uint32_t seed) {
  static constexpr const char* kWords[] = {"driver ", "net ", "sys ", "x64 ",
                                           "inf ",    "\r\n", "cab ", "\xE8"};
  std::mt19937 rng(seed);
  std::string s;
  while (s.size() < n) s += kWords[rng() % 8];
  s.resize(n);
  return s;
}

std::string AsString(const std::vector<uint8_t>& v) {
  return std::string(v.begin(), v.end());
}

class Writer {
 public:
  explicit Writer(fs::path dir) : dir_(std::move(dir)) {}

  void Put(const std::string& kind, const std::string& bytes) {
    fs::create_directories(dir_ / kind);
    const fs::path p = dir_ / kind / ("seed_" + std::to_string(++count_));
    std::ofstream(p, std::ios::binary)
        .write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  }

 private:
  fs::path dir_;
  int count_ = 0;
};

std::vector<ZipEntrySpec> Entries(uint32_t seed) {
  return {
      {.name = "drivers/x64/a.sys", .data = Text(3000, seed), .method = 8},
      {.name = "drivers/b.sys", .data = Text(700, seed + 1)},
      {.name = "drivers/c.inf",
       .data = Text(900, seed + 2),
       .method = 8,
       .data_descriptor = true},
      {.name = "d.sys",
       .data = Text(500, seed + 3),
       .method = 8,
       .data_descriptor = true,
       .descriptor_signature = false},
      {.name = "e64.sys", .data = Text(600, seed + 4), .method = 9},
      {.name = "empty.sys", .data = ""},
      {.name = "drivers/", .data = ""},
  };
}

std::string Zip(uint32_t seed) {
  return AsString(ZipBuilder::Build(Entries(seed)));
}

std::string Cab(CabCompression c, std::vector<fbme::testing::CabFileSpec> files,
                unsigned window_bits = 15) {
  CabFolderSpec f;
  f.compression = c;
  f.lzx.window_bits = window_bits;
  f.lzx.blocks = {LzxBlock::kVerbatim, LzxBlock::kAligned,
                  LzxBlock::kUncompressed};
  f.lzx.block_size = 1500;
  f.files = std::move(files);
  return AsString(CabBuilder::Build({f}));
}

void ZipSeeds(Writer& w) {
  w.Put("zip", Zip(1));
  w.Put("zip", AsString(ZipBuilder::Build(
                   {{.name = "big.sys",
                     .data = Text(2000, 9),
                     .method = 8,
                     .force_zip64 = true,
                     .unix_mtime = 1'700'000'000,
                     .unix_mode = 0100644}},
                   {.prepend = "MZ stub", .force_zip64_end = true})));
  // ZipWithCab: a stored and a deflated CAB.
  const std::string cab = Cab(CabCompression::kMszip,
                              {{.name = "x64\\a.sys", .data = Text(2000, 3)},
                               {.name = "b.inf", .data = Text(300, 4)}});
  w.Put("zip", AsString(ZipBuilder::Build(
                   {{.name = "pkg/one.cab", .data = cab},
                    {.name = "pkg/two.cab", .data = cab, .method = 8},
                    {.name = "pkg/not_a.cab", .data = "MSCF"}})));
}

void CabSeeds(Writer& w) {
  for (CabCompression c :
       {CabCompression::kNone, CabCompression::kMszip, CabCompression::kLzx}) {
    w.Put("cab", Cab(c, {{.name = "x64\\a.sys", .data = Text(5000, 5)},
                         {.name = "b.sys", .data = Text(40, 6)},
                         {.name = "empty.sys", .data = ""}}));
    // CabWithZip: inner ZIPs with data descriptors, a stored one, a
    // local header that lies, and one that is not a ZIP.
    std::vector<ZipEntrySpec> lying = Entries(7);
    lying[0].local_name = "drivers/x64/z.sys";
    lying[1].local_crc_xor = 1;
    std::vector<ZipEntrySpec> stored_dd = Entries(8);
    stored_dd[1].data_descriptor = true;
    w.Put("cab",
          Cab(c, {{.name = "pkg\\one.zip", .data = Zip(2)},
                  {.name = "pkg\\lies.zip",
                   .data = AsString(ZipBuilder::Build(lying))},
                  {.name = "pkg\\stored_dd.zip",
                   .data = AsString(ZipBuilder::Build(stored_dd))},
                  {.name = "pkg\\fake.zip", .data = "PK\3\4 not really"}}));
  }
  CabOptions o;
  o.header_reserve = 20;
  o.folder_reserve = 4;
  o.data_reserve = 8;
  CabFolderSpec f;
  f.compression = CabCompression::kMszip;
  f.files = {{.name = "r.sys", .data = Text(3000, 10)}};
  w.Put("cab", AsString(CabBuilder::Build({f, f}, o)));
}

void LzxSeeds(Writer& w) {
  for (unsigned bits : {15u, 17u, 21u}) {
    for (int32_t e8 : {0, 12'000'000}) {
      LzxWriterOptions o;
      o.window_bits = bits;
      o.blocks = {LzxBlock::kVerbatim, LzxBlock::kAligned,
                  LzxBlock::kUncompressed};
      o.block_size = 20000;
      o.e8_size = e8;
      const size_t size = 70000;  // Three frames; a multiple of 16.
      std::string s;
      s.push_back(static_cast<char>(bits - 15));
      s.push_back(static_cast<char>(0x02));  // Skip the second frame.
      s.push_back(static_cast<char>((size / 16) & 0xFF));
      s.push_back(static_cast<char>((size / 16) >> 8));
      for (const auto& frame : LzxWriter::Encode(Text(size, bits), o)) {
        s += AsString(frame);
      }
      w.Put("lzx", s);
    }
  }
}

void InflateSeeds(Writer& w) {
  const std::string data = Text(4000, 11);
  for (int level : {0, 1, 6, 12}) {
    libdeflate_compressor* c = libdeflate_alloc_compressor(level);
    std::vector<uint8_t> out(libdeflate_deflate_compress_bound(c, data.size()));
    out.resize(libdeflate_deflate_compress(c, data.data(), data.size(),
                                           out.data(), out.size()));
    libdeflate_free_compressor(c);
    std::string s;
    s.push_back(static_cast<char>((data.size() / 4) & 0xFF));
    s.push_back(static_cast<char>((data.size() / 4) >> 8));
    s.push_back(static_cast<char>(level * 20));
    s.push_back('\0');
    w.Put("inflate", s + AsString(out));
  }
}

void PathSeeds(Writer& w) {
  using std::string_literals::operator""s;
  for (const std::string& s :
       {"\x03"s + "drivers\0.sys\0.inf\0*\0drivers/x64/a.SYS"s,
        "\x01"s + "Drivers/\0.sys\0\0\0drivers\\a.sys"s,
        "\x06"s + "./a//b\0.tar.gz\0\0n?t*\0a/b/net.tar.gz"s,
        "\x02"s + "\0verylongextension\0.x\0\0f.verylongextension"s,
        "\x00"s + "../a/./CON.txt/b:c/d \0"s}) {
    w.Put("path", s);
  }
}

}  // namespace

int main(int argc, char** argv) {  // NOLINT(bugprone-exception-escape)
  if (argc != 2) {
    std::fprintf(stderr, "usage: %s <out dir>\n", argv[0]);
    return 2;
  }
  Writer w{fs::path(argv[1])};
  ZipSeeds(w);
  CabSeeds(w);
  LzxSeeds(w);
  InflateSeeds(w);
  PathSeeds(w);
  return 0;
}
