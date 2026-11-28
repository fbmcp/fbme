// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Test-only CAB writer. It builds cabinets in memory with exact control
// over the corners of the format: stored, MSZIP and LZX folders, reserve
// fields, checksums, UTF-8 and code page names, and multi-cabinet markers.

#ifndef FBME_TESTS_CAB_BUILDER_H_
#define FBME_TESTS_CAB_BUILDER_H_

#include <cstdint>
#include <string>
#include <vector>

#include "tests/deflate_writer.h"
#include "tests/lzx_writer.h"

namespace fbme::testing {

struct CabFileSpec {
  std::string name;  // Raw bytes, as stored; '\' or '/' separators.
  std::string data;
  uint16_t attributes = 0x20;  // Archive bit; 0x80 marks a UTF-8 name.
  uint16_t dos_date = (45 << 9) | (6 << 5) | 15;   // 2025-06-15.
  uint16_t dos_time = (12 << 11) | (30 << 5) | 5;  // 12:30:10.
  int folder_index_override = -1;  // E.g. 0xFFFD for "continued".
  // Size and offset to store instead of the real ones (for broken CABs).
  int64_t declared_size = -1;
  int64_t declared_offset = -1;
};

enum class CabCompression : uint8_t { kNone = 0, kMszip = 1, kLzx = 3 };

struct CabFolderSpec {
  CabCompression compression = CabCompression::kNone;
  LzxWriterOptions lzx;  // window_bits also goes into typeCompress.
  std::vector<CabFileSpec> files;
  uint16_t raw_type_override = 0;  // Non-zero: store this typeCompress.
  bool mszip_use_history = true;   // Let MSZIP blocks refer back.
};

struct CabOptions {
  bool checksums = true;
  uint16_t header_reserve = 0;
  uint8_t folder_reserve = 0;
  uint8_t data_reserve = 0;
  std::string prev_cabinet;  // Sets the PREV_CABINET flag if not empty.
  std::string next_cabinet;
  // Flip one bit in the payload of this data block (counting from 0
  // across all folders); -1: none.
  int corrupt_block = -1;
};

class CabBuilder {
 public:
  // One CFDATA block: compressed bytes and the size they decode to.
  struct Block {
    std::vector<uint8_t> payload;
    uint16_t uncompressed;
  };

  static std::vector<uint8_t> Build(const std::vector<CabFolderSpec>& folders,
                                    const CabOptions& o = {}) {
    std::vector<std::vector<Block>> blocks(folders.size());
    for (size_t f = 0; f < folders.size(); ++f) {
      std::string stream;
      for (const CabFileSpec& file : folders[f].files) stream += file.data;
      blocks[f] = Compress(folders[f], stream);
    }

    const bool reserve =
        o.header_reserve != 0 || o.folder_reserve != 0 || o.data_reserve != 0;
    uint16_t flags = 0;
    if (!o.prev_cabinet.empty()) flags |= 0x0001;
    if (!o.next_cabinet.empty()) flags |= 0x0002;
    if (reserve) flags |= 0x0004;

    std::vector<uint8_t> head;
    size_t header_size = 36 + (reserve ? 4 + o.header_reserve : 0);
    if (!o.prev_cabinet.empty()) header_size += o.prev_cabinet.size() + 1 + 2;
    if (!o.next_cabinet.empty()) header_size += o.next_cabinet.size() + 1 + 2;
    const size_t folders_size = folders.size() * (8 + o.folder_reserve);
    size_t files_size = 0;
    size_t file_count = 0;
    for (const CabFolderSpec& f : folders) {
      for (const CabFileSpec& file : f.files) {
        files_size += 16 + file.name.size() + 1;
        ++file_count;
      }
    }
    const size_t files_offset = header_size + folders_size;
    size_t data_offset = files_offset + files_size;
    std::vector<uint32_t> folder_data(folders.size());
    for (size_t f = 0; f < folders.size(); ++f) {
      folder_data[f] = static_cast<uint32_t>(data_offset);
      for (const Block& b : blocks[f]) {
        data_offset += 8 + o.data_reserve + b.payload.size();
      }
    }
    const size_t total = data_offset;

    std::vector<uint8_t> out;
    Put32(out, 0x4643534D);
    Put32(out, 0);
    Put32(out, static_cast<uint32_t>(total));
    Put32(out, 0);
    Put32(out, static_cast<uint32_t>(files_offset));
    Put32(out, 0);
    out.push_back(3);
    out.push_back(1);
    Put16(out, static_cast<uint16_t>(folders.size()));
    Put16(out, static_cast<uint16_t>(file_count));
    Put16(out, flags);
    Put16(out, 0x1234);  // Set id.
    Put16(out, 0);       // Cabinet index.
    if (reserve) {
      Put16(out, o.header_reserve);
      out.push_back(o.folder_reserve);
      out.push_back(o.data_reserve);
      out.insert(out.end(), o.header_reserve, 0xAB);
    }
    if (!o.prev_cabinet.empty()) {
      PutString(out, o.prev_cabinet);
      PutString(out, "d");
    }
    if (!o.next_cabinet.empty()) {
      PutString(out, o.next_cabinet);
      PutString(out, "d");
    }
    for (size_t f = 0; f < folders.size(); ++f) {
      Put32(out, folder_data[f]);
      Put16(out, static_cast<uint16_t>(blocks[f].size()));
      Put16(out, TypeCompress(folders[f]));
      out.insert(out.end(), o.folder_reserve, 0xCD);
    }
    for (size_t f = 0; f < folders.size(); ++f) {
      uint32_t offset = 0;
      for (const CabFileSpec& file : folders[f].files) {
        const auto size = static_cast<uint32_t>(file.data.size());
        Put32(out, file.declared_size >= 0
                       ? static_cast<uint32_t>(file.declared_size)
                       : size);
        Put32(out, file.declared_offset >= 0
                       ? static_cast<uint32_t>(file.declared_offset)
                       : offset);
        Put16(out, file.folder_index_override >= 0
                       ? static_cast<uint16_t>(file.folder_index_override)
                       : static_cast<uint16_t>(f));
        Put16(out, file.dos_date);
        Put16(out, file.dos_time);
        Put16(out, file.attributes);
        PutString(out, file.name);
        offset += size;
      }
    }
    int block_number = 0;
    for (size_t f = 0; f < folders.size(); ++f) {
      for (const Block& b : blocks[f]) {
        std::vector<uint8_t> payload = b.payload;
        std::vector<uint8_t> sizes;
        Put16(sizes, static_cast<uint16_t>(payload.size()));
        Put16(sizes, b.uncompressed);
        const uint32_t sum =
            o.checksums ? Checksum(sizes, Checksum(payload, 0)) : 0;
        if (block_number++ == o.corrupt_block && !payload.empty()) {
          payload[payload.size() / 2] ^= 0x10;
        }
        Put32(out, sum);
        out.insert(out.end(), sizes.begin(), sizes.end());
        out.insert(out.end(), o.data_reserve, 0xEF);
        out.insert(out.end(), payload.begin(), payload.end());
      }
    }
    return out;
  }

  // The MS-CAB checksum, written independently of the library's.
  static uint32_t Checksum(const std::vector<uint8_t>& d, uint32_t seed) {
    uint32_t sum = seed;
    size_t i = 0;
    for (; i + 4 <= d.size(); i += 4) {
      sum ^= uint32_t{d[i]} | uint32_t{d[i + 1]} << 8 |
             uint32_t{d[i + 2]} << 16 | uint32_t{d[i + 3]} << 24;
    }
    uint32_t tail = 0;
    for (; i < d.size(); ++i) tail = (tail << 8) | d[i];
    return sum ^ tail;
  }

  // The data blocks of one folder whose decoded stream is `stream`.
  static std::vector<Block> Compress(const CabFolderSpec& f,
                                     const std::string& stream) {
    std::vector<Block> out;
    constexpr size_t kFrame = 32768;
    if (f.compression == CabCompression::kLzx) {
      const auto frames = LzxWriter::Encode(stream, f.lzx);
      for (size_t i = 0; i < frames.size(); ++i) {
        const size_t size = std::min(kFrame, stream.size() - i * kFrame);
        out.push_back({frames[i], static_cast<uint16_t>(size)});
      }
      return out;
    }
    for (size_t pos = 0; pos < stream.size(); pos += kFrame) {
      const std::string frame = stream.substr(pos, kFrame);
      std::vector<uint8_t> payload;
      if (f.compression == CabCompression::kMszip) {
        DeflateWriterOptions d;
        if (f.mszip_use_history) {
          d.dictionary = stream.substr(pos < kFrame ? 0 : pos - kFrame,
                                       pos < kFrame ? pos : kFrame);
        }
        payload = {'C', 'K'};
        const std::vector<uint8_t> z = DeflateWriter::Encode(frame, d);
        payload.insert(payload.end(), z.begin(), z.end());
      } else {
        payload.assign(frame.begin(), frame.end());
      }
      out.push_back({payload, static_cast<uint16_t>(frame.size())});
    }
    return out;
  }

 private:
  static uint16_t TypeCompress(const CabFolderSpec& f) {
    if (f.raw_type_override != 0) return f.raw_type_override;
    if (f.compression == CabCompression::kLzx) {
      return static_cast<uint16_t>(3 | (f.lzx.window_bits << 8));
    }
    return static_cast<uint16_t>(f.compression);
  }
  static void Put16(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(static_cast<uint8_t>(x));
    v.push_back(static_cast<uint8_t>(x >> 8));
  }
  static void Put32(std::vector<uint8_t>& v, uint32_t x) {
    Put16(v, x & 0xFFFF);
    Put16(v, x >> 16);
  }
  static void PutString(std::vector<uint8_t>& v, const std::string& s) {
    v.insert(v.end(), s.begin(), s.end());
    v.push_back(0);
  }
};

}  // namespace fbme::testing

#endif  // FBME_TESTS_CAB_BUILDER_H_
