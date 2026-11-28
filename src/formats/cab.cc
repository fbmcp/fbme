// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/formats/cab.h"

#include <bit>
#include <cstring>

namespace fbme::internal {

namespace {

constexpr uint32_t kCabSignature = 0x4643534D;  // "MSCF"

// CabChecksum reads two words at a time as one 64-bit integer.
static_assert(std::endian::native == std::endian::little);

// Reads a NUL-terminated string at `pos`; false if `head` ends first.
bool ReadCString(std::span<const uint8_t> head, size_t& pos,
                 std::string_view& out) {
  const size_t start = pos;
  while (pos < head.size() && head[pos] != 0) ++pos;
  if (pos == head.size()) return false;
  out = std::string_view(reinterpret_cast<const char*>(head.data()) + start,
                         pos - start);
  ++pos;
  return true;
}

}  // namespace

Result<CabHeader> ParseCabHeader(std::span<const uint8_t> head,
                                 uint64_t file_size) {
  if (head.size() < kCabHeaderSize) return Status(StatusCode::kTruncated);
  const uint8_t* p = head.data();
  if (Load32Le(p) != kCabSignature || Load32Le(p + 4) != 0) {
    return Status(StatusCode::kBadSignature);
  }
  CabHeader h;
  h.cabinet_size = Load32Le(p + 8);
  h.files_offset = Load32Le(p + 16);
  // p[24], p[25]: format version 1.3; other versions are read the same way.
  h.folder_count = Load16Le(p + 26);
  h.file_count = Load16Le(p + 28);
  h.flags = Load16Le(p + 30);
  h.set_id = Load16Le(p + 32);
  h.cabinet_index = Load16Le(p + 34);
  if (h.files_offset > file_size || h.files_offset < kCabHeaderSize) {
    return Status(StatusCode::kBadSignature);
  }
  size_t pos = kCabHeaderSize;
  if ((h.flags & kCabReservePresent) != 0) {
    if (head.size() < pos + 4) return Status(StatusCode::kTruncated);
    h.header_reserve = Load16Le(p + pos);
    h.folder_reserve = p[pos + 2];
    h.data_reserve = p[pos + 3];
    pos += 4 + h.header_reserve;
  }
  std::string_view disk;
  if ((h.flags & kCabPrevCabinet) != 0) {
    if (!ReadCString(head, pos, h.prev_cabinet) ||
        !ReadCString(head, pos, disk)) {
      return Status(StatusCode::kTruncated);
    }
  }
  if ((h.flags & kCabNextCabinet) != 0) {
    if (!ReadCString(head, pos, h.next_cabinet) ||
        !ReadCString(head, pos, disk)) {
      return Status(StatusCode::kTruncated);
    }
  }
  h.folders_offset = static_cast<uint32_t>(pos);
  const uint64_t folders_end =
      pos + uint64_t{h.folder_count} * (kCabFolderSize + h.folder_reserve);
  if (folders_end > h.files_offset) return Status(StatusCode::kBadSignature);
  return h;
}

Status ParseCabFolders(std::span<const uint8_t> head, const CabHeader& header,
                       std::vector<CabFolder>& folders) {
  const size_t stride = kCabFolderSize + header.folder_reserve;
  const size_t end = header.folders_offset + stride * header.folder_count;
  if (head.size() < end) return Status(StatusCode::kTruncated);
  folders.clear();
  folders.reserve(header.folder_count);
  for (size_t pos = header.folders_offset; pos < end; pos += stride) {
    CabFolder f;
    f.data_offset = Load32Le(head.data() + pos);
    f.block_count = Load16Le(head.data() + pos + 4);
    f.compression = Load16Le(head.data() + pos + 6);
    folders.push_back(f);
  }
  return Status::Ok();
}

CabDataHeader ParseCabDataHeader(const uint8_t* p) {
  return {Load32Le(p), Load16Le(p + 4), Load16Le(p + 6)};
}

uint32_t CabChecksum(std::span<const uint8_t> data, uint32_t seed) {
  // XOR does not care about order, so whole words are folded 8 at a time
  // in two independent accumulators the compiler can vectorise.
  const uint8_t* p = data.data();
  size_t n = data.size();
  uint64_t a = 0;
  uint64_t b = 0;
  for (; n >= 16; n -= 16, p += 16) {
    uint64_t x;
    uint64_t y;
    std::memcpy(&x, p, 8);
    std::memcpy(&y, p + 8, 8);
    a ^= x;
    b ^= y;
  }
  a ^= b;
  // On a little-endian machine the two halves are two 32-bit words.
  uint32_t sum =
      seed ^ static_cast<uint32_t>(a) ^ static_cast<uint32_t>(a >> 32);
  for (; n >= 4; n -= 4, p += 4) sum ^= Load32Le(p);
  uint32_t tail = 0;
  switch (n) {
    case 3:
      tail |= uint32_t{*p++} << 16;
      [[fallthrough]];
    case 2:
      tail |= uint32_t{*p++} << 8;
      [[fallthrough]];
    case 1:
      tail |= *p;
      break;
    default:
      break;
  }
  return sum ^ tail;
}

bool CabBlockChecksumOk(std::span<const uint8_t> block, size_t reserve) {
  const CabDataHeader h = ParseCabDataHeader(block.data());
  if (h.checksum == 0) return true;
  const auto sizes = block.subspan(4, 4);
  const auto payload = block.subspan(kCabDataHeaderSize + reserve);
  if (CabChecksum(sizes, CabChecksum(payload, 0)) == h.checksum) return true;
  if (reserve == 0) return false;
  const auto with_reserve = block.subspan(kCabDataHeaderSize);
  return CabChecksum(sizes, CabChecksum(with_reserve, 0)) == h.checksum;
}

}  // namespace fbme::internal
