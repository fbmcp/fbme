// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// ZIP structure parsing: end of central directory (with ZIP64 and
// prepended data), central directory entries, extra fields and local
// headers (docs/features/archive-formats.md). Nothing here decompresses data.

#ifndef FBME_SRC_FORMATS_ZIP_H_
#define FBME_SRC_FORMATS_ZIP_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "fbme/fbme.h"
#include "fbme/status.h"
#include "src/core/compiler.h"
#include "src/engine/source.h"

namespace fbme::internal {

inline constexpr uint32_t kZipLocalSignature = 0x04034B50;      // PK\3\4
inline constexpr uint32_t kZipCentralSignature = 0x02014B50;    // PK\1\2
inline constexpr uint32_t kZipEndSignature = 0x06054B50;        // PK\5\6
inline constexpr uint32_t kZip64EndSignature = 0x06064B50;      // PK\6\6
inline constexpr uint32_t kZip64LocatorSignature = 0x07064B50;  // PK\6\7
inline constexpr size_t kZipCentralHeaderSize = 46;
inline constexpr size_t kZipLocalHeaderSize = 30;

// Where the central directory is, with every offset already corrected for
// data prepended to the archive (self-extracting stubs and similar).
struct ZipLayout {
  uint64_t cd_offset = 0;  // Real file offset of the central directory.
  uint64_t cd_size = 0;
  uint64_t entry_count = 0;  // As stated by the end record.
  int64_t delta = 0;         // Added to every stored offset.
  bool zip64 = false;
};

// Finds and checks the end of central directory record. `tail` holds the
// last tail.size() bytes of the input, which is `file_size` bytes long.
// The tail should be min(file_size, kZipMaxTail) bytes.
inline constexpr size_t kZipMaxTail = 22 + 65535 + 20;
Result<ZipLayout> ParseZipEnd(const Source& source,
                              std::span<const uint8_t> tail,
                              uint64_t file_size);

// One central directory entry, pointing into the directory buffer.
struct ZipCentralEntry {
  uint16_t version_made_by = 0;
  uint16_t flags = 0;
  uint16_t method = 0;
  uint16_t dos_time = 0;
  uint16_t dos_date = 0;
  uint32_t crc32 = 0;
  uint64_t compressed_size = 0;
  uint64_t uncompressed_size = 0;
  uint64_t local_offset = 0;  // As stored (not yet corrected by delta).
  uint32_t disk_start = 0;
  uint32_t external_attributes = 0;
  std::span<const uint8_t> name;
  std::span<const uint8_t> extra;

  bool is_utf8() const { return (flags & 0x0800) != 0; }
  bool is_encrypted() const { return (flags & 0x0001) != 0; }
};

// Calls fn(const ZipCentralEntry&) for each entry; only the fixed fields,
// name and extra are filled (ZIP64 values are applied later, only for the
// entries that match). Stops early if fn returns false.
template <typename Fn>
Status ForEachZipCentralEntry(std::span<const uint8_t> cd, Fn&& fn);

// Replaces 0xFFFFFFFF sizes/offset with their ZIP64 extra field values.
// Only the maxed-out fields are present in the extra, in a fixed order.
Status ApplyZip64Extra(ZipCentralEntry& entry);

// Name from the Info-ZIP Unicode Path extra field (0x7075), if present and
// its CRC matches the raw name. Empty otherwise.
std::span<const uint8_t> ZipUnicodePath(const ZipCentralEntry& entry);

struct ZipEntryDetails {
  int64_t modified_time = 0;
  bool modified_time_is_utc = false;
  Method method = Method::kStored;
  uint16_t raw_method = 0;
  bool is_encrypted = false;
  uint32_t attributes = 0;
  uint32_t unix_mode = 0;
};

// Timestamp, method, encryption and attributes from fields and extras.
ZipEntryDetails ZipDetails(const ZipCentralEntry& entry);

// Reads the local header at `local_offset` (already delta-corrected) and
// returns the file offset where the entry's data starts.
Result<uint64_t> ReadZipDataOffset(const Source& source, uint64_t local_offset);

// The same for many entries: out[i] is the data offset for locals[i].
// Headers less than `coalesce_gap` apart are fetched with one read, so a
// thousand matches cost a handful of reads instead of a thousand
// (docs/performance/io.md). Sources with a view are parsed in place.
void ReadZipDataOffsets(const Source& source, std::span<const uint64_t> locals,
                        uint64_t coalesce_gap, std::span<Result<uint64_t>> out);

// ---------------------------------------------------------------------------

template <typename Fn>
Status ForEachZipCentralEntry(std::span<const uint8_t> cd, Fn&& fn) {
  const uint8_t* p = cd.data();
  const uint8_t* const end = cd.data() + cd.size();
  while (end - p >= static_cast<ptrdiff_t>(kZipCentralHeaderSize)) {
    if (Load32Le(p) != kZipCentralSignature) {
      return Status(StatusCode::kBadSignature);
    }
    ZipCentralEntry e;
    e.version_made_by = Load16Le(p + 4);
    e.flags = Load16Le(p + 8);
    e.method = Load16Le(p + 10);
    e.dos_time = Load16Le(p + 12);
    e.dos_date = Load16Le(p + 14);
    e.crc32 = Load32Le(p + 16);
    e.compressed_size = Load32Le(p + 20);
    e.uncompressed_size = Load32Le(p + 24);
    const size_t name_size = Load16Le(p + 28);
    const size_t extra_size = Load16Le(p + 30);
    const size_t comment_size = Load16Le(p + 32);
    e.disk_start = Load16Le(p + 34);
    e.external_attributes = Load32Le(p + 38);
    e.local_offset = Load32Le(p + 42);
    const size_t total =
        kZipCentralHeaderSize + name_size + extra_size + comment_size;
    if (static_cast<size_t>(end - p) < total) {
      return Status(StatusCode::kTruncated);
    }
    e.name = {p + kZipCentralHeaderSize, name_size};
    e.extra = {p + kZipCentralHeaderSize + name_size, extra_size};
    p += total;
    if (!fn(static_cast<const ZipCentralEntry&>(e))) break;
  }
  return Status::Ok();
}

}  // namespace fbme::internal

#endif  // FBME_SRC_FORMATS_ZIP_H_
