// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Small text helpers for archive names and timestamps.

#ifndef FBME_SRC_CORE_TEXT_H_
#define FBME_SRC_CORE_TEXT_H_

#include <cstddef>
#include <cstdint>

#include "src/core/compiler.h"

namespace fbme::internal {

FBME_ALWAYS_INLINE constexpr uint8_t FoldAscii(uint8_t c) {
  return (c >= 'A' && c <= 'Z') ? static_cast<uint8_t>(c | 0x20) : c;
}

FBME_ALWAYS_INLINE constexpr bool IsSeparator(uint8_t c) {
  return c == '/' || c == '\\';
}

bool IsAscii(const uint8_t* data, size_t size);

// Worst-case output size of the converters below: 3 bytes per input byte.
constexpr size_t MaxUtf8Size(size_t input_size) { return input_size * 3; }

// Converts code page 437 (the original IBM PC set, the ZIP default) to
// UTF-8. Returns the number of bytes written.
size_t Cp437ToUtf8(const uint8_t* in, size_t size, char* out);

// Code page 1252 (Windows Western), used by many CAB tools.
size_t Cp1252ToUtf8(const uint8_t* in, size_t size, char* out);

// Copies UTF-8, replacing every invalid sequence with U+FFFD, so the
// result is always valid UTF-8. Returns the number of bytes written.
size_t SanitizeUtf8(const uint8_t* in, size_t size, char* out);

// MS-DOS date and time (2-second steps, no time zone) to seconds since
// 1970-01-01, reading the fields as if they were UTC.
int64_t DosToUnixTime(uint16_t dos_date, uint16_t dos_time);

// Windows FILETIME (100 ns units since 1601-01-01 UTC) to Unix seconds.
int64_t FileTimeToUnixTime(uint64_t file_time);

}  // namespace fbme::internal

#endif  // FBME_SRC_CORE_TEXT_H_
