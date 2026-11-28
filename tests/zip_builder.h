// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Test-only ZIP writer. It builds archives in memory with exact control
// over the odd corners of the format: ZIP64, prepended data, code page
// names, extra fields and overlapping entries.

#ifndef FBME_TESTS_ZIP_BUILDER_H_
#define FBME_TESTS_ZIP_BUILDER_H_

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "libdeflate.h"
#include "tests/deflate_writer.h"

namespace fbme::testing {

struct ZipEntrySpec {
  std::string name;  // Raw bytes, as stored.
  std::string data;
  // 0 stored, 8 deflate, 9 deflate64; others are stored as given.
  uint16_t method = 0;
  bool utf8_flag = false;
  bool encrypted_flag = false;
  bool force_zip64 = false;  // Sizes and offset via the 0x0001 extra.
  std::string unicode_path;  // Adds an Info-ZIP 0x7075 extra if set.
  int64_t unix_mtime = -1;   // Adds a 0x5455 extra if >= 0.
  uint32_t unix_mode = 0;    // Made-by Unix with this st_mode if set.
  uint16_t dos_date = (45 << 9) | (6 << 5) | 15;   // 2025-06-15.
  uint16_t dos_time = (12 << 11) | (30 << 5) | 5;  // 12:30:10.
  // Point this entry's central record at another entry's local header.
  int local_header_of = -1;
  uint32_t crc_xor = 0;        // Corrupts the stored CRC.
  int64_t declared_size = -1;  // Overrides the stored uncompressed size.
  // Flag bit 3: the local header has zero sizes and CRC, and a data
  // descriptor (with or without its signature) follows the data.
  bool data_descriptor = false;
  bool descriptor_signature = true;
  // The local header says something else than the central directory.
  std::string local_name;  // If set.
  uint32_t local_crc_xor = 0;
};

struct ZipOptions {
  std::string prepend;  // Bytes before the archive; offsets not adjusted.
  std::string comment;
  bool force_zip64_end = false;
};

class ZipBuilder {
 public:
  static std::vector<uint8_t> Build(const std::vector<ZipEntrySpec>& entries,
                                    const ZipOptions& options = {}) {
    std::vector<uint8_t> out(options.prepend.begin(), options.prepend.end());
    const size_t base = out.size();
    std::vector<uint8_t> cd;
    std::vector<uint64_t> local_offsets;
    std::vector<std::string> payloads;
    for (const ZipEntrySpec& e : entries) {
      const std::string payload = Compress(e);
      payloads.push_back(payload);
      local_offsets.push_back(out.size() - base);
      const std::string& local_name =
          e.local_name.empty() ? e.name : e.local_name;
      const uint32_t crc = Crc(e.data) ^ e.crc_xor ^ e.local_crc_xor;
      const bool dd = e.data_descriptor;
      Put32(out, 0x04034B50);
      Put16(out, 20);
      Put16(out, Flags(e));
      Put16(out, e.method);
      Put16(out, e.dos_time);
      Put16(out, e.dos_date);
      Put32(out, dd ? 0 : crc);
      Put32(out, dd ? 0 : static_cast<uint32_t>(payload.size()));
      Put32(out, dd ? 0 : static_cast<uint32_t>(DeclaredSize(e)));
      Put16(out, static_cast<uint16_t>(local_name.size()));
      Put16(out, 0);
      PutBytes(out, local_name);
      PutBytes(out, payload);
      if (dd) {
        if (e.descriptor_signature) Put32(out, 0x08074B50);
        Put32(out, crc);
        Put32(out, static_cast<uint32_t>(payload.size()));
        Put32(out, static_cast<uint32_t>(DeclaredSize(e)));
      }
    }
    const uint64_t cd_offset = out.size() - base;
    for (size_t i = 0; i < entries.size(); ++i) {
      const ZipEntrySpec& e = entries[i];
      const uint64_t local = e.local_header_of >= 0
                                 ? local_offsets[e.local_header_of]
                                 : local_offsets[i];
      std::vector<uint8_t> extra;
      if (e.force_zip64) {
        Put16(extra, 0x0001);
        Put16(extra, 24);
        Put64(extra, DeclaredSize(e));
        Put64(extra, payloads[i].size());
        Put64(extra, local);
      }
      if (!e.unicode_path.empty()) {
        Put16(extra, 0x7075);
        Put16(extra, static_cast<uint16_t>(5 + e.unicode_path.size()));
        extra.push_back(1);
        Put32(extra, Crc(e.name));
        PutBytes(extra, e.unicode_path);
      }
      if (e.unix_mtime >= 0) {
        Put16(extra, 0x5455);
        Put16(extra, 5);
        extra.push_back(1);
        Put32(extra, static_cast<uint32_t>(e.unix_mtime));
      }
      Put32(cd, 0x02014B50);
      Put16(cd, e.unix_mode != 0 ? (3 << 8) | 20 : 20);
      Put16(cd, 20);
      Put16(cd, Flags(e));
      Put16(cd, e.method);
      Put16(cd, e.dos_time);
      Put16(cd, e.dos_date);
      Put32(cd, Crc(e.data) ^ e.crc_xor);
      const uint32_t max = 0xFFFFFFFF;
      Put32(cd,
            e.force_zip64 ? max : static_cast<uint32_t>(payloads[i].size()));
      Put32(cd, e.force_zip64 ? max : static_cast<uint32_t>(DeclaredSize(e)));
      Put16(cd, static_cast<uint16_t>(e.name.size()));
      Put16(cd, static_cast<uint16_t>(extra.size()));
      Put16(cd, 0);  // Comment.
      Put16(cd, 0);  // Disk.
      Put16(cd, 0);  // Internal attributes.
      Put32(cd, e.unix_mode << 16);
      Put32(cd, e.force_zip64 ? max : static_cast<uint32_t>(local));
      PutBytes(cd, e.name);
      cd.insert(cd.end(), extra.begin(), extra.end());
    }
    out.insert(out.end(), cd.begin(), cd.end());
    const uint64_t count = entries.size();
    if (options.force_zip64_end) {
      const uint64_t zip64_end = out.size() - base;
      Put32(out, 0x06064B50);
      Put64(out, 44);
      Put16(out, 45);
      Put16(out, 45);
      Put32(out, 0);
      Put32(out, 0);
      Put64(out, count);
      Put64(out, count);
      Put64(out, cd.size());
      Put64(out, cd_offset);
      Put32(out, 0x07064B50);
      Put32(out, 0);
      Put64(out, zip64_end);
      Put32(out, 1);
    }
    Put32(out, 0x06054B50);
    Put16(out, 0);
    Put16(out, 0);
    const uint16_t c16 =
        options.force_zip64_end ? 0xFFFF : static_cast<uint16_t>(count);
    Put16(out, c16);
    Put16(out, c16);
    Put32(out, options.force_zip64_end ? 0xFFFFFFFF
                                       : static_cast<uint32_t>(cd.size()));
    Put32(out, options.force_zip64_end ? 0xFFFFFFFF
                                       : static_cast<uint32_t>(cd_offset));
    Put16(out, static_cast<uint16_t>(options.comment.size()));
    PutBytes(out, options.comment);
    return out;
  }

  static std::string Compress(const ZipEntrySpec& e) {
    if (e.method == 9) {
      DeflateWriterOptions options;
      options.deflate64 = true;
      const std::vector<uint8_t> z = DeflateWriter::Encode(e.data, options);
      return std::string(z.begin(), z.end());
    }
    if (e.method != 8) return e.data;
    libdeflate_compressor* c = libdeflate_alloc_compressor(6);
    std::string out(libdeflate_deflate_compress_bound(c, e.data.size()), '\0');
    out.resize(libdeflate_deflate_compress(c, e.data.data(), e.data.size(),
                                           out.data(), out.size()));
    libdeflate_free_compressor(c);
    return out;
  }

  static uint32_t Crc(const std::string& s) {
    return libdeflate_crc32(0, s.data(), s.size());
  }

 private:
  static uint64_t DeclaredSize(const ZipEntrySpec& e) {
    return e.declared_size >= 0 ? static_cast<uint64_t>(e.declared_size)
                                : e.data.size();
  }
  static uint16_t Flags(const ZipEntrySpec& e) {
    return static_cast<uint16_t>((e.utf8_flag ? 0x0800 : 0) |
                                 (e.encrypted_flag ? 0x0001 : 0) |
                                 (e.data_descriptor ? 0x0008 : 0));
  }
  static void Put16(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(static_cast<uint8_t>(x));
    v.push_back(static_cast<uint8_t>(x >> 8));
  }
  static void Put32(std::vector<uint8_t>& v, uint32_t x) {
    Put16(v, x & 0xFFFF);
    Put16(v, x >> 16);
  }
  static void Put64(std::vector<uint8_t>& v, uint64_t x) {
    Put32(v, static_cast<uint32_t>(x));
    Put32(v, static_cast<uint32_t>(x >> 32));
  }
  static void PutBytes(std::vector<uint8_t>& v, const std::string& s) {
    v.insert(v.end(), s.begin(), s.end());
  }
};

}  // namespace fbme::testing

#endif  // FBME_TESTS_ZIP_BUILDER_H_
