// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/formats/zip.h"

#include <algorithm>

#include "libdeflate.h"

#include "src/core/text.h"

namespace fbme::internal {

namespace {

constexpr size_t kEndRecordSize = 22;
constexpr size_t kZip64LocatorSize = 20;
constexpr size_t kZip64EndMinSize = 56;
constexpr uint16_t kZip64ExtraId = 0x0001;
constexpr uint16_t kNtfsExtraId = 0x000A;
constexpr uint16_t kExtendedTimeExtraId = 0x5455;
constexpr uint16_t kUnicodePathExtraId = 0x7075;
constexpr uint16_t kAesExtraId = 0x9901;

// Calls fn(id, data) for each well-formed extra field.
template <typename Fn>
void ForEachExtra(std::span<const uint8_t> extra, Fn&& fn) {
  size_t i = 0;
  while (i + 4 <= extra.size()) {
    const uint16_t id = Load16Le(extra.data() + i);
    const size_t size = Load16Le(extra.data() + i + 2);
    if (i + 4 + size > extra.size()) return;
    if (!fn(id, extra.subspan(i + 4, size))) return;
    i += 4 + size;
  }
}

bool HasSignatureAt(const Source& source, uint64_t offset, uint32_t sig) {
  uint8_t buf[4];
  if (!source.Read(offset, buf).ok()) return false;
  return Load32Le(buf) == sig;
}

// Reads the ZIP64 end record. `locator_pos` is the file offset of the
// ZIP64 locator; the record normally sits right before it.
bool ReadZip64End(const Source& source, std::span<const uint8_t> locator,
                  uint64_t locator_pos, uint64_t& record_pos,
                  uint8_t (&record)[kZip64EndMinSize]) {
  const uint64_t stored = Load64Le(locator.data() + 8);
  // The stored offset is wrong by the size of any prepended data; the
  // usual position (directly before the locator) is the fallback.
  const uint64_t candidates[2] = {stored, locator_pos >= kZip64EndMinSize
                                              ? locator_pos - kZip64EndMinSize
                                              : UINT64_MAX};
  for (uint64_t pos : candidates) {
    if (pos == UINT64_MAX || pos > locator_pos) continue;
    if (source.Read(pos, record).ok() &&
        Load32Le(record) == kZip64EndSignature) {
      record_pos = pos;
      return true;
    }
  }
  return false;
}

Method ZipMethod(uint16_t method) {
  switch (method) {
    case 0:
      return Method::kStored;
    case 8:
      return Method::kDeflate;
    case 9:
      return Method::kDeflate64;
    case 12:
      return Method::kBzip2;
    case 14:
      return Method::kLzma;
    case 20:  // Deprecated zstd id.
    case 93:
      return Method::kZstd;
    case 95:
      return Method::kXz;
    case 98:
      return Method::kPpmd;
    case 99:
      return Method::kAes;
    default:
      return Method::kOther;
  }
}

}  // namespace

Result<ZipLayout> ParseZipEnd(const Source& source,
                              std::span<const uint8_t> tail,
                              uint64_t file_size) {
  if (tail.size() < kEndRecordSize) return Status(StatusCode::kBadSignature);
  const uint64_t tail_start = file_size - tail.size();

  // Scan backwards; a fake signature inside the comment fails the checks
  // below and the scan continues.
  for (size_t pos = tail.size() - kEndRecordSize + 1; pos-- > 0;) {
    const uint8_t* r = tail.data() + pos;
    if (Load32Le(r) != kZipEndSignature) continue;
    const size_t comment_size = Load16Le(r + 20);
    if (pos + kEndRecordSize + comment_size > tail.size()) continue;

    const uint64_t end_pos = tail_start + pos;
    ZipLayout layout;
    uint32_t disk = Load16Le(r + 4);
    uint32_t cd_disk = Load16Le(r + 6);
    uint64_t entries_on_disk = Load16Le(r + 8);
    layout.entry_count = Load16Le(r + 10);
    layout.cd_size = Load32Le(r + 12);
    uint64_t cd_offset = Load32Le(r + 16);
    uint64_t cd_end_expected = end_pos;

    if (pos >= kZip64LocatorSize &&
        Load32Le(r - kZip64LocatorSize) == kZip64LocatorSignature) {
      uint8_t record[kZip64EndMinSize];
      uint64_t record_pos = 0;
      const auto locator =
          tail.subspan(pos - kZip64LocatorSize, kZip64LocatorSize);
      if (!ReadZip64End(source, locator, end_pos - kZip64LocatorSize,
                        record_pos, record)) {
        continue;
      }
      layout.zip64 = true;
      disk = Load32Le(record + 16);
      cd_disk = Load32Le(record + 20);
      entries_on_disk = Load64Le(record + 24);
      layout.entry_count = Load64Le(record + 32);
      layout.cd_size = Load64Le(record + 40);
      cd_offset = Load64Le(record + 48);
      cd_end_expected = record_pos;
    }

    if (disk != 0 || cd_disk != 0 || entries_on_disk != layout.entry_count) {
      return Status(StatusCode::kUnsupported);  // Multi-disk archive.
    }
    // Normally the directory ends where the end record starts. If its
    // stored offset does not point at a directory entry, data was
    // prepended to the archive and every stored offset is shifted.
    if (layout.cd_size > cd_end_expected) continue;
    const bool stored_ok =
        cd_offset <= cd_end_expected - layout.cd_size &&
        (layout.cd_size == 0 ||
         HasSignatureAt(source, cd_offset, kZipCentralSignature));
    if (!stored_ok) {
      const uint64_t real = cd_end_expected - layout.cd_size;
      if (real < cd_offset ||
          !HasSignatureAt(source, real, kZipCentralSignature)) {
        continue;
      }
      layout.delta = static_cast<int64_t>(real - cd_offset);
      cd_offset = real;
    }
    if (cd_offset + layout.cd_size > file_size) {
      return Status(StatusCode::kTruncated);
    }
    layout.cd_offset = cd_offset;
    return layout;
  }
  return Status(StatusCode::kBadSignature);
}

Status ApplyZip64Extra(ZipCentralEntry& entry) {
  const bool need_size = entry.uncompressed_size == 0xFFFFFFFF;
  const bool need_csize = entry.compressed_size == 0xFFFFFFFF;
  const bool need_offset = entry.local_offset == 0xFFFFFFFF;
  const bool need_disk = entry.disk_start == 0xFFFF;
  if (!need_size && !need_csize && !need_offset && !need_disk) {
    return Status::Ok();
  }
  Status status(StatusCode::kTruncated);
  ForEachExtra(entry.extra, [&](uint16_t id, std::span<const uint8_t> d) {
    if (id != kZip64ExtraId) return true;
    size_t i = 0;
    auto take64 = [&](uint64_t& out) {
      if (i + 8 > d.size()) return false;
      out = Load64Le(d.data() + i);
      i += 8;
      return true;
    };
    bool ok = true;
    if (need_size) ok = ok && take64(entry.uncompressed_size);
    if (need_csize) ok = ok && take64(entry.compressed_size);
    if (need_offset) ok = ok && take64(entry.local_offset);
    if (need_disk) {
      if (i + 4 > d.size()) {
        ok = false;
      } else {
        entry.disk_start = Load32Le(d.data() + i);
      }
    }
    if (ok) status = Status::Ok();
    return false;
  });
  return status;
}

std::span<const uint8_t> ZipUnicodePath(const ZipCentralEntry& entry) {
  std::span<const uint8_t> result;
  ForEachExtra(entry.extra, [&](uint16_t id, std::span<const uint8_t> d) {
    if (id != kUnicodePathExtraId) return true;
    if (d.size() >= 5 && d[0] == 1) {
      const uint32_t crc = Load32Le(d.data() + 1);
      if (crc == libdeflate_crc32(0, entry.name.data(), entry.name.size())) {
        result = d.subspan(5);
      }
    }
    return false;
  });
  return result;
}

ZipEntryDetails ZipDetails(const ZipCentralEntry& entry) {
  ZipEntryDetails d;
  d.raw_method = entry.method;
  d.method = ZipMethod(entry.method);
  d.is_encrypted = entry.is_encrypted();
  d.modified_time = DosToUnixTime(entry.dos_date, entry.dos_time);
  d.attributes = entry.external_attributes & 0xFFFF;
  const unsigned host = entry.version_made_by >> 8;
  if (host == 3 || host == 19) {  // Unix, OS X.
    d.unix_mode = entry.external_attributes >> 16;
  }

  bool have_ntfs_time = false;
  ForEachExtra(entry.extra, [&](uint16_t id, std::span<const uint8_t> x) {
    if (id == kNtfsExtraId && x.size() >= 4) {
      size_t i = 4;  // Reserved.
      while (i + 4 <= x.size()) {
        const uint16_t tag = Load16Le(x.data() + i);
        const uint16_t size = Load16Le(x.data() + i + 2);
        if (i + 4 + size > x.size()) break;
        if (tag == 1 && size >= 24) {
          d.modified_time = FileTimeToUnixTime(Load64Le(x.data() + i + 4));
          d.modified_time_is_utc = true;
          have_ntfs_time = true;
        }
        i += 4 + size;
      }
    } else if (id == kExtendedTimeExtraId && !have_ntfs_time && x.size() >= 5 &&
               (x[0] & 1)) {
      d.modified_time = Load32Le(x.data() + 1);
      d.modified_time_is_utc = true;
    } else if (id == kAesExtraId && x.size() >= 7) {
      d.method = Method::kAes;
      d.raw_method = Load16Le(x.data() + 5);  // The method under AES.
      d.is_encrypted = true;
    }
    return true;
  });
  return d;
}

namespace {

// Largest span of one merged header read.
constexpr uint64_t kMaxHeaderSpan = uint64_t{1} << 20;

Result<uint64_t> ParseLocalHeader(const uint8_t* h, uint64_t local_offset) {
  if (Load32Le(h) != kZipLocalSignature) {
    return Status(StatusCode::kBadSignature);
  }
  return local_offset + kZipLocalHeaderSize + Load16Le(h + 26) +
         Load16Le(h + 28);
}

}  // namespace

Result<uint64_t> ReadZipDataOffset(const Source& source,
                                   uint64_t local_offset) {
  uint8_t h[kZipLocalHeaderSize];
  const Status s = source.Read(local_offset, h);
  if (!s.ok()) return s;
  return ParseLocalHeader(h, local_offset);
}

void ReadZipDataOffsets(const Source& source, std::span<const uint64_t> locals,
                        uint64_t coalesce_gap,
                        std::span<Result<uint64_t>> out) {
  const uint64_t size = source.size();
  auto fits = [&](uint64_t local) {
    return local <= size && size - local >= kZipLocalHeaderSize;
  };
  if (source.has_view()) {
    for (size_t i = 0; i < locals.size(); ++i) {
      out[i] = fits(locals[i])
                   ? ParseLocalHeader(
                         source.View(locals[i], kZipLocalHeaderSize).data(),
                         locals[i])
                   : Result<uint64_t>(Status(StatusCode::kTruncated));
    }
    return;
  }
  std::vector<uint32_t> order(locals.size());
  for (size_t i = 0; i < order.size(); ++i) order[i] = static_cast<uint32_t>(i);
  std::sort(order.begin(), order.end(),
            [&](uint32_t a, uint32_t b) { return locals[a] < locals[b]; });
  thread_local std::vector<uint8_t> buffer;
  size_t i = 0;
  while (i < order.size()) {
    const uint64_t start = locals[order[i]];
    if (!fits(start)) {
      out[order[i++]] = Status(StatusCode::kTruncated);
      continue;
    }
    uint64_t end = start + kZipLocalHeaderSize;
    size_t j = i + 1;
    for (; j < order.size(); ++j) {
      const uint64_t local = locals[order[j]];
      if (!fits(local) ||
          local + kZipLocalHeaderSize - start > kMaxHeaderSpan ||
          (local > end && local - end > coalesce_gap)) {
        break;
      }
      end = std::max(end, local + kZipLocalHeaderSize);
    }
    buffer.resize(static_cast<size_t>(end - start));
    const Status s = source.Read(start, buffer);
    for (size_t k = i; k < j; ++k) {
      const uint64_t local = locals[order[k]];
      out[order[k]] =
          s.ok() ? ParseLocalHeader(buffer.data() + (local - start), local)
                 : Result<uint64_t>(s);
    }
    i = j;
  }
}

}  // namespace fbme::internal
