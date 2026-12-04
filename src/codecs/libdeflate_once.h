// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// libdeflate picks its CPU-specific CRC-32 and Deflate code on first use and
// stores the choice in globals without a lock. Two threads that make the first
// call at the same time race on those globals (ThreadSanitizer reports it).
// PrepareLibdeflate() makes that first call once, before any other.

#ifndef FBME_SRC_CODECS_LIBDEFLATE_ONCE_H_
#define FBME_SRC_CODECS_LIBDEFLATE_ONCE_H_

#include <cstdint>

#include "libdeflate.h"

namespace fbme::internal {

inline void PrepareLibdeflate() {
  // A function-local static is set up once, and every later caller sees it
  // finished: the globals libdeflate wrote are visible to every thread.
  static const bool kReady = [] {
    // A final fixed-Huffman block with no data: it decodes to nothing.
    static constexpr uint8_t kEmptyBlock[] = {0x03, 0x00};
    libdeflate_crc32(0, kEmptyBlock, sizeof(kEmptyBlock));
    if (libdeflate_decompressor* d = libdeflate_alloc_decompressor()) {
      uint8_t out = 0;
      libdeflate_deflate_decompress(d, kEmptyBlock, sizeof(kEmptyBlock), &out,
                                    0, nullptr);
      libdeflate_free_decompressor(d);
    }
    return true;
  }();
  (void)kReady;
}

}  // namespace fbme::internal

#endif  // FBME_SRC_CODECS_LIBDEFLATE_ONCE_H_
