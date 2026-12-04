// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// CRC-32 (the ZIP checksum). libdeflate's implementation already uses the
// fastest kernels the plan asks for: ARMv8 CRC32 instructions combined with
// PMULL folding on Apple Silicon, and PCLMULQDQ / VPCLMULQDQ folding on x86,
// chosen once at runtime. Measured at about 65 GB/s on an M4
// (bench: libdeflate/crc32).

#ifndef FBME_SRC_CODECS_CRC32_H_
#define FBME_SRC_CODECS_CRC32_H_

#include <cstddef>
#include <cstdint>
#include <span>

#include "libdeflate.h"

#include "src/codecs/libdeflate_once.h"

namespace fbme::internal {

// Continues `crc` (0 to start) over `data`.
inline uint32_t Crc32(uint32_t crc, std::span<const uint8_t> data) {
  PrepareLibdeflate();
  return libdeflate_crc32(crc, data.data(), data.size());
}

}  // namespace fbme::internal

#endif  // FBME_SRC_CODECS_CRC32_H_
