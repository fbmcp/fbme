// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/core/text.h"

#include <cstring>

namespace fbme::internal {

namespace {

// Unicode code points for bytes 0x80..0xFF of code page 437.
constexpr uint16_t kCp437High[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7,  //
    0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,  //
    0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9,  //
    0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192,  //
    0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA,  //
    0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,  //
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556,  //
    0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,  //
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F,  //
    0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,  //
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B,  //
    0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,  //
    0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4,  //
    0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,  //
    0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248,  //
    0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0,  //
};

// Code page 1252 for 0x80..0x9F (the rest matches Latin-1). Undefined
// bytes map to U+FFFD.
constexpr uint16_t kCp1252C1[32] = {
    0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,  //
    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD,  //
    0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,  //
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178,  //
};

size_t PutCodePoint(uint32_t cp, char* out) {
  if (cp < 0x80) {
    out[0] = static_cast<char>(cp);
    return 1;
  }
  if (cp < 0x800) {
    out[0] = static_cast<char>(0xC0 | (cp >> 6));
    out[1] = static_cast<char>(0x80 | (cp & 0x3F));
    return 2;
  }
  out[0] = static_cast<char>(0xE0 | (cp >> 12));
  out[1] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
  out[2] = static_cast<char>(0x80 | (cp & 0x3F));
  return 3;
}

// Days from 1970-01-01 to the given civil date (Howard Hinnant's method).
int64_t DaysFromCivil(int64_t y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const auto yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

}  // namespace

bool IsAscii(const uint8_t* data, size_t size) {
  size_t i = 0;
  for (; i + 8 <= size; i += 8) {
    if ((Load64Le(data + i) & 0x8080808080808080ull) != 0) return false;
  }
  for (; i < size; ++i) {
    if (data[i] & 0x80) return false;
  }
  return true;
}

size_t Cp437ToUtf8(const uint8_t* in, size_t size, char* out) {
  size_t n = 0;
  for (size_t i = 0; i < size; ++i) {
    const uint8_t c = in[i];
    n += c < 0x80 ? PutCodePoint(c, out + n)
                  : PutCodePoint(kCp437High[c - 0x80], out + n);
  }
  return n;
}

size_t Cp1252ToUtf8(const uint8_t* in, size_t size, char* out) {
  size_t n = 0;
  for (size_t i = 0; i < size; ++i) {
    const uint8_t c = in[i];
    const uint32_t cp = (c >= 0x80 && c < 0xA0) ? kCp1252C1[c - 0x80] : c;
    n += PutCodePoint(cp, out + n);
  }
  return n;
}

size_t SanitizeUtf8(const uint8_t* in, size_t size, char* out) {
  size_t n = 0;
  size_t i = 0;
  while (i < size) {
    const uint8_t c = in[i];
    if (c < 0x80) {
      out[n++] = static_cast<char>(c);
      ++i;
      continue;
    }
    // Length and the smallest code point the length may encode, which
    // rejects over-long forms.
    size_t len = 0;
    uint32_t cp = 0;
    uint32_t min = 0;
    if ((c & 0xE0) == 0xC0) {
      len = 2, cp = c & 0x1F, min = 0x80;
    } else if ((c & 0xF0) == 0xE0) {
      len = 3, cp = c & 0x0F, min = 0x800;
    } else if ((c & 0xF8) == 0xF0) {
      len = 4, cp = c & 0x07, min = 0x10000;
    }
    bool valid = len != 0 && i + len <= size;
    for (size_t k = 1; valid && k < len; ++k) {
      if ((in[i + k] & 0xC0) != 0x80) {
        valid = false;
      } else {
        cp = (cp << 6) | (in[i + k] & 0x3F);
      }
    }
    valid =
        valid && cp >= min && cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF);
    if (valid) {
      std::memcpy(out + n, in + i, len);
      n += len;
      i += len;
    } else {
      n += PutCodePoint(0xFFFD, out + n);
      ++i;
    }
  }
  return n;
}

int64_t DosToUnixTime(uint16_t dos_date, uint16_t dos_time) {
  const unsigned day = dos_date & 0x1F;
  const unsigned month = (dos_date >> 5) & 0x0F;
  const int64_t year = 1980 + (dos_date >> 9);
  const unsigned second = 2 * (dos_time & 0x1F);
  const unsigned minute = (dos_time >> 5) & 0x3F;
  const int64_t hour = dos_time >> 11;
  if (day == 0 || month == 0 || month > 12) return 0;  // Unset or invalid.
  return DaysFromCivil(year, month, day) * 86400 + hour * 3600 +
         int64_t{minute} * 60 + second;
}

int64_t FileTimeToUnixTime(uint64_t file_time) {
  constexpr int64_t kSecondsFrom1601To1970 = 11644473600;
  return static_cast<int64_t>(file_time / 10000000) - kSecondsFrom1601To1970;
}

}  // namespace fbme::internal
