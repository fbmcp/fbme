// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// LZX decoder for CAB folders (docs/performance/decoders.md).
//
// LZX is LZ77 with Huffman codes over a window of 32 KB to 2 MB. The
// output comes in frames of 32 KB; in a CAB, each data block holds one
// frame. Decoder state (trees, repeat offsets, the window) carries over
// from frame to frame across the whole folder, so a folder is always
// decoded from its start.
//
// Stream layout, as libmspack reads it (the de-facto reference):
//   - once, at the start: 1 bit "E8 translation"; if set, 32 bits of
//     translation size (high 16 bits first);
//   - blocks: 3 bits type (1 verbatim, 2 aligned offset, 3 uncompressed)
//     and 24 bits size (16 high bits, then 8 low bits);
//   - verbatim and aligned blocks carry Huffman trees: aligned blocks first
//     8 aligned-offset lengths of 3 bits each; then the main tree (256
//     literals, then 8 symbols per position slot) and the length tree
//     (249 symbols), each delta-coded against the previous block's lengths
//     through a 20-symbol pre-tree;
//   - uncompressed blocks: skip to the next 16-bit boundary (a whole 16
//     bits if already on one), 12 bytes of R0/R1/R2, the raw bytes, and a
//     pad byte if the size is odd;
//   - after each frame the bit stream skips to the next 16-bit boundary.
// Bits come from 16-bit little-endian words, most significant bit first.
//
// E8 translation: x86 CALL instructions (0xE8) store absolute targets in
// the compressed data; frames before the 32768th are turned back to
// relative targets on a copy of the output, never in the window, since
// later matches refer to the untranslated bytes.

#ifndef FBME_SRC_CODECS_LZX_H_
#define FBME_SRC_CODECS_LZX_H_

#include <cstddef>
#include <cstdint>
#include <span>

#include "fbme/status.h"
#include "src/core/bit_reader.h"

namespace fbme::internal {

// A canonical Huffman code read most significant bit first: a primary
// table indexed by `kTableBits` bits, and second-level tables for longer
// codes (at most 16 bits).
template <unsigned kTableBits, unsigned kSymbols>
class LzxHuffman {
 public:
  static constexpr unsigned kMaxCodeBits = 16;

  // Builds the table from the first `symbols` (at most kSymbols) lengths.
  // A code must be complete, or have no symbols at all (then every decode
  // fails). Over-subscribed or incomplete codes are kBadHuffmanTable, as in
  // libmspack.
  Status Build(const uint8_t* lengths, unsigned symbols = kSymbols);

  // Decodes one symbol; returns kSymbols on invalid input. `bits` must
  // hold at least 16 bits (any refill guarantees 32).
  FBME_ALWAYS_INLINE uint32_t Decode(MsbWordBitReader& bits) const {
    uint32_t e = table_[bits.Peek(kTableBits)];
    if (FBME_UNLIKELY(e & kSubtable)) {
      // kEmpty has the subtable bit too: it must not be followed.
      if (e == kEmpty) return kSymbols;
      e = table_[(e & 0xFFFF) +
                 (bits.Peek(kMaxCodeBits) & ((1u << kSubBits) - 1))];
    }
    if (FBME_UNLIKELY(e == kEmpty)) return kSymbols;
    bits.Consume(e >> 16);
    return e & 0xFFFF;
  }

 private:
  static constexpr unsigned kSubBits = kMaxCodeBits - kTableBits;
  static constexpr uint32_t kSubtable = 0x80000000u;
  static constexpr uint32_t kEmpty = 0xFFFFFFFFu;
  // Every long code has its own prefix in the worst case.
  static constexpr size_t kSize =
      (size_t{1} << kTableBits) + (size_t{kSymbols} << kSubBits);

  uint32_t table_[kSize];
};

class LzxDecoder {
 public:
  static constexpr size_t kFrameSize = 32768;
  static constexpr unsigned kMinWindowBits = 15;
  static constexpr unsigned kMaxWindowBits = 21;

  // Memory Init needs for a window of 2^window_bits bytes.
  static constexpr size_t WindowBytes(unsigned window_bits) {
    return (size_t{1} << window_bits) + kSlack;
  }

  LzxDecoder() = default;
  LzxDecoder(const LzxDecoder&) = delete;
  LzxDecoder& operator=(const LzxDecoder&) = delete;

  // Starts a new stream. `window` must hold WindowBytes(window_bits) and
  // stay valid while decoding. kUnsupported for a window size LZX in CABs
  // does not have.
  Status Init(unsigned window_bits, std::span<uint8_t> window);

  // Decodes the next frame of `size` bytes (at most kFrameSize). `in`
  // holds compressed bytes and the frame starts at in[pos]; on success
  // `pos` is where the next frame starts. `in` may hold more than the
  // frame needs; if it holds less, the result is kTruncated. When `out` is
  // not null, the frame's bytes (E8 translation undone) are written there;
  // pass null to skip frames nobody wants.
  Status DecodeFrame(std::span<const uint8_t> in, size_t& pos, size_t size,
                     uint8_t* out);

  // Decoded bytes so far.
  uint64_t output_position() const { return offset_; }

  static constexpr unsigned kNumChars = 256;
  static constexpr unsigned kMaxMainSymbols = kNumChars + 50 * 8;
  static constexpr unsigned kNumLengthSymbols = 249;

 private:
  enum : uint8_t {
    kNoBlock = 0,
    kVerbatim = 1,
    kAligned = 2,
    kUncompressed = 3,
  };
  static constexpr size_t kSlack = 64;
  // Room past `last` for runs from the pre-tree (20 + 31 zeros at most).
  static constexpr size_t kLengthSlack = 64;

  Status ReadLengths(MsbWordBitReader& bits, uint8_t* lengths, unsigned first,
                     unsigned last);
  Status ReadBlockHeader(MsbWordBitReader& bits, const uint8_t*& raw,
                         const uint8_t* end, bool& raw_mode);
  template <bool kAlignedBlock>
  Status DecodeSymbols(MsbWordBitReader& bits, size_t& wpos, size_t target,
                       size_t frame_end);
  void TranslateE8(uint8_t* data, size_t size) const;

  uint8_t* window_ = nullptr;
  size_t window_size_ = 0;
  size_t window_pos_ = 0;
  unsigned main_symbols_ = 0;
  uint64_t offset_ = 0;  // Output bytes before the current frame.
  uint32_t frame_index_ = 0;
  uint32_t r0_ = 1;
  uint32_t r1_ = 1;
  uint32_t r2_ = 1;
  uint32_t block_remaining_ = 0;
  uint32_t block_length_ = 0;
  uint8_t block_type_ = kNoBlock;
  bool header_read_ = false;
  bool intel_started_ = false;
  int32_t intel_size_ = 0;

  uint8_t main_lengths_[kMaxMainSymbols + kLengthSlack];
  uint8_t length_lengths_[kNumLengthSymbols + kLengthSlack];
  uint8_t aligned_lengths_[8];
  LzxHuffman<8, 20> pretree_;
  LzxHuffman<12, kMaxMainSymbols> main_;
  LzxHuffman<12, kNumLengthSymbols> length_;
  LzxHuffman<7, 8> aligned_;
};

}  // namespace fbme::internal

#endif  // FBME_SRC_CODECS_LZX_H_
