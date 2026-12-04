// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Whole-buffer Deflate with libdeflate, the primary decoder for ordinary
// ZIP entries that fit in memory (docs/performance/decoders.md).

#ifndef FBME_SRC_CODECS_DEFLATE_H_
#define FBME_SRC_CODECS_DEFLATE_H_

#include <cstdint>
#include <span>

#include "libdeflate.h"

#include "fbme/status.h"
#include "src/codecs/libdeflate_once.h"

namespace fbme::internal {

// Decodes the raw Deflate stream `in` into `out`, which must be exactly the
// decoded size. Wrong sizes are kDirectoryMismatch, bad data kCorruptData.
inline Status InflateWithLibdeflate(libdeflate_decompressor* decompressor,
                                    std::span<const uint8_t> in,
                                    std::span<uint8_t> out) {
  PrepareLibdeflate();
  switch (libdeflate_deflate_decompress(decompressor, in.data(), in.size(),
                                        out.data(), out.size(), nullptr)) {
    case LIBDEFLATE_SUCCESS:
      return Status::Ok();
    case LIBDEFLATE_SHORT_OUTPUT:
    case LIBDEFLATE_INSUFFICIENT_SPACE:
      return Status(StatusCode::kDirectoryMismatch);
    case LIBDEFLATE_BAD_DATA:
      break;
  }
  return Status(StatusCode::kCorruptData);
}

}  // namespace fbme::internal

#endif  // FBME_SRC_CODECS_DEFLATE_H_
