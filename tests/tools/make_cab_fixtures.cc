// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Test helper (not a user tool): writes the CABs in testdata/cab/, made by
// the test CAB writer. They seed the CAB fuzzer and feed the optional check
// against cabextract (tests/tools/verify_cab.py).
//
// Usage: fbme_make_cab_fixtures <out dir>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "tests/cab_builder.h"

namespace {

using fbme::testing::CabBuilder;
using fbme::testing::CabCompression;
using fbme::testing::CabFileSpec;
using fbme::testing::CabFolderSpec;
using fbme::testing::CabOptions;
using fbme::testing::LzxBlock;

std::string Text(size_t n, uint32_t seed) {
  static constexpr const char* kWords[] = {"driver ", "net ", "sys ", "x64 ",
                                           "inf ",    "\r\n", "cab ", "file "};
  std::mt19937 rng(seed);
  std::string s;
  while (s.size() < n) s += kWords[rng() % 8];
  s.resize(n);
  return s;
}

std::string Code(size_t n, uint32_t seed) {
  std::mt19937 rng(seed);
  std::string s;
  while (s.size() < n) {
    if (rng() % 3 == 0) {
      s.push_back(static_cast<char>(0xE8));
      const uint32_t target = rng() % 400000;
      for (int k = 0; k < 4; ++k) {
        s.push_back(static_cast<char>(target >> (8 * k)));
      }
    } else {
      s += "\x55\x48\x89\xE5";
    }
  }
  s.resize(n);
  return s;
}

std::vector<CabFileSpec> Files(uint32_t seed) {
  return {{.name = "drivers\\x64\\net.sys", .data = Code(90000, seed)},
          {.name = "drivers\\x64\\net.inf", .data = Text(4000, seed + 1)},
          {.name = "drivers\\x64\\empty.sys", .data = ""},
          {.name = "drivers\\arm64\\net.sys", .data = Code(30000, seed + 2)},
          {.name = "docs\\readme.txt", .data = Text(70000, seed + 3)}};
}

CabFolderSpec Folder(CabCompression c, uint32_t seed, unsigned bits = 16) {
  CabFolderSpec f;
  f.compression = c;
  f.files = Files(seed);
  // Each folder gets its own top folder, so names never repeat.
  for (CabFileSpec& file : f.files) {
    file.name = "set" + std::to_string(seed) + "\\" + file.name;
  }
  f.lzx.window_bits = bits;
  f.lzx.e8_size = c == CabCompression::kLzx ? 2000000 : 0;
  f.lzx.blocks = {LzxBlock::kAligned, LzxBlock::kVerbatim,
                  LzxBlock::kUncompressed};
  f.lzx.block_size = 45001;
  return f;
}

}  // namespace

int main(int argc, char** argv) {  // NOLINT(bugprone-exception-escape)
  if (argc != 2) {
    std::fprintf(stderr, "usage: %s <out dir>\n", argv[0]);
    return 2;
  }
  const std::filesystem::path dir = argv[1];
  std::filesystem::create_directories(dir);
  auto write = [&](const char* name, const std::vector<uint8_t>& cab) {
    std::ofstream(dir / name, std::ios::binary)
        .write(reinterpret_cast<const char*>(cab.data()),
               static_cast<std::streamsize>(cab.size()));
  };
  write("stored.cab", CabBuilder::Build({Folder(CabCompression::kNone, 1)}));
  write("mszip.cab", CabBuilder::Build({Folder(CabCompression::kMszip, 2)}));
  write("lzx15.cab", CabBuilder::Build({Folder(CabCompression::kLzx, 3, 15)}));
  write("lzx21.cab", CabBuilder::Build({Folder(CabCompression::kLzx, 4, 21)}));
  CabOptions reserved;
  reserved.header_reserve = 6144;
  reserved.folder_reserve = 2;
  reserved.data_reserve = 4;
  write("mixed_reserve.cab",
        CabBuilder::Build({Folder(CabCompression::kLzx, 5, 17),
                           Folder(CabCompression::kMszip, 6),
                           Folder(CabCompression::kNone, 7)},
                          reserved));
  return 0;
}
