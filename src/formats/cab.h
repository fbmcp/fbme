// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// CAB structure parsing (docs/features/archive-formats.md): the header,
// the folder table, the file table, data block headers and the block
// checksum. Nothing here decompresses data.
//
// A CAB is a header, then folders, then files, then data blocks. A folder
// is one compressed stream; its files sit back to back in the decoded
// stream. Each data block (CFDATA) decodes to at most 32 KB.

#ifndef FBME_SRC_FORMATS_CAB_H_
#define FBME_SRC_FORMATS_CAB_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "fbme/status.h"
#include "src/core/compiler.h"

namespace fbme::internal {

inline constexpr size_t kCabHeaderSize = 36;
inline constexpr size_t kCabFolderSize = 8;      // Without its reserve.
inline constexpr size_t kCabFileSize = 16;       // Without its name.
inline constexpr size_t kCabDataHeaderSize = 8;  // Without its reserve.
inline constexpr uint32_t kCabMaxBlockOutput = 32768;

// CFHEADER flags.
inline constexpr uint16_t kCabPrevCabinet = 0x0001;
inline constexpr uint16_t kCabNextCabinet = 0x0002;
inline constexpr uint16_t kCabReservePresent = 0x0004;

// CFFILE folder indexes that point into another cabinet of a set.
inline constexpr uint16_t kCabContinuedFromPrev = 0xFFFD;
inline constexpr uint16_t kCabContinuedToNext = 0xFFFE;
inline constexpr uint16_t kCabContinuedPrevAndNext = 0xFFFF;

// CFFILE attribute: the name is UTF-8 (else a legacy code page).
inline constexpr uint16_t kCabNameIsUtf8 = 0x80;

// Compression types (the low 4 bits of typeCompress).
enum class CabMethod : uint8_t {
  kNone = 0,
  kMszip = 1,
  kQuantum = 2,
  kLzx = 3
};

struct CabHeader {
  uint32_t cabinet_size = 0;
  uint32_t files_offset = 0;  // coffFiles: start of the file table.
  uint16_t folder_count = 0;
  uint16_t file_count = 0;
  uint16_t flags = 0;
  uint16_t set_id = 0;
  uint16_t cabinet_index = 0;
  uint16_t header_reserve = 0;
  uint8_t folder_reserve = 0;
  uint8_t data_reserve = 0;
  // Multi-cabinet set neighbours (empty when absent). Views into `head`.
  std::string_view prev_cabinet;
  std::string_view next_cabinet;
  uint32_t folders_offset = 0;  // Start of the folder table.
};

// Parses the header from the start of the file. `head` must hold the first
// min(file_size, files_offset) bytes; the first call may pass only
// kCabHeaderSize bytes to learn files_offset, then a second call checks the
// rest. Returns kTruncated if `head` is too short for what it describes.
Result<CabHeader> ParseCabHeader(std::span<const uint8_t> head,
                                 uint64_t file_size);

struct CabFolder {
  uint32_t data_offset = 0;  // coffCabStart: the first CFDATA block.
  uint16_t block_count = 0;
  uint16_t compression = 0;  // typeCompress, with the LZX window bits.

  CabMethod method() const {
    return static_cast<CabMethod>(compression & 0x000F);
  }
  // LZX window size as a power of two (15..21 when valid).
  unsigned lzx_window_bits() const { return (compression >> 8) & 0x1F; }
};

// Reads the folder table; `head` is the same buffer ParseCabHeader saw.
Status ParseCabFolders(std::span<const uint8_t> head, const CabHeader& header,
                       std::vector<CabFolder>& folders);

struct CabFile {
  uint32_t size = 0;
  uint32_t folder_offset = 0;  // uoffFolderStart: in the decoded folder.
  uint16_t folder = 0;         // iFolder, or a kCabContinued* value.
  uint16_t dos_date = 0;
  uint16_t dos_time = 0;
  uint16_t attributes = 0;
  std::span<const uint8_t> name;  // Without the NUL.
};

// Calls fn(const CabFile&) for each of `count` entries of the file table.
// `fn` returns false to stop early.
template <typename Fn>
Status ForEachCabFile(std::span<const uint8_t> table, uint32_t count, Fn&& fn);

struct CabDataHeader {
  uint32_t checksum = 0;      // 0: no checksum.
  uint16_t compressed = 0;    // cbData
  uint16_t uncompressed = 0;  // cbUncomp; 0 marks a block split across
                              // cabinets.
};

CabDataHeader ParseCabDataHeader(const uint8_t* p);

// The CAB checksum: XOR of little-endian 32-bit words, with the last 1-3
// bytes packed high byte first, starting from `seed`.
uint32_t CabChecksum(std::span<const uint8_t> data, uint32_t seed);

// True if a block's stored checksum matches. `block` holds the whole
// block: header, reserve and payload. Both the payload alone and reserve
// plus payload are accepted, since tools differ on the reserve.
bool CabBlockChecksumOk(std::span<const uint8_t> block, size_t reserve);

// --- Template implementation ------------------------------------------

template <typename Fn>
Status ForEachCabFile(std::span<const uint8_t> table, uint32_t count, Fn&& fn) {
  size_t pos = 0;
  for (uint32_t i = 0; i < count; ++i) {
    if (table.size() - pos < kCabFileSize + 1) {
      return Status(StatusCode::kTruncated);
    }
    const uint8_t* p = table.data() + pos;
    CabFile f;
    f.size = Load32Le(p);
    f.folder_offset = Load32Le(p + 4);
    f.folder = Load16Le(p + 8);
    f.dos_date = Load16Le(p + 10);
    f.dos_time = Load16Le(p + 12);
    f.attributes = Load16Le(p + 14);
    const size_t name_start = pos + kCabFileSize;
    size_t end = name_start;
    while (end < table.size() && table[end] != 0) ++end;
    if (end == table.size()) return Status(StatusCode::kTruncated);
    f.name = table.subspan(name_start, end - name_start);
    pos = end + 1;
    if (!fn(f)) break;
  }
  return Status::Ok();
}

}  // namespace fbme::internal

#endif  // FBME_SRC_FORMATS_CAB_H_
