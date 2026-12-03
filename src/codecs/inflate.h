// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Our own Deflate and Deflate64 decoder (docs/performance/decoders.md).
//
// libdeflate decodes whole buffers and is used for ordinary Deflate files
// that fit in memory. This decoder covers what libdeflate cannot:
//   - Deflate64 (64 KB window, length code 285 with 16 extra bits, distance
//     codes 30 and 31);
//   - streaming: input arrives in pieces and output leaves in pieces, so a
//     file of any size decodes in a fixed amount of memory.
//
// Corner cases follow libdeflate exactly (which incomplete codes are
// allowed, litlen symbols 286/287 and distance symbols 30/31 in plain
// Deflate), so both decoders accept and reject the same streams.
//
// Streaming keeps a sliding buffer: [history | chunk | slack]. Decoding
// runs until the chunk is full, the new bytes are pushed out, and the last
// 64 KB slide to the front as history. Matches never wrap around, so the
// copy loops stay simple and fast.

#ifndef FBME_SRC_CODECS_INFLATE_H_
#define FBME_SRC_CODECS_INFLATE_H_

#include <cstddef>
#include <cstdint>
#include <span>

#include "fbme/status.h"
#include "src/core/compiler.h"

namespace fbme::internal {

enum class InflateFormat : uint8_t { kDeflate, kDeflate64 };

// Streaming input: returns the next piece of compressed bytes, or an empty
// span at the end. The previous piece may be reused once this is called.
using InflatePullFn = std::span<const uint8_t> (*)(void* context);

// Streaming output: receives decoded bytes in order. Returning false stops
// decoding with kCancelled.
using InflatePushFn = bool (*)(void* context, std::span<const uint8_t> data);

class Inflater {
 public:
  // History kept between output pieces. Deflate needs 32 KB and Deflate64
  // 64 KB; keeping 64 KB for both costs nothing.
  static constexpr size_t kHistory = size_t{1} << 16;
  // The longest match: Deflate64 length code 285 is 3 + 65535.
  static constexpr size_t kMaxMatch = 65538;

  // Bytes of work buffer DecodeStream needs for pieces of `chunk` bytes.
  static constexpr size_t StreamBufferSize(size_t chunk) {
    return kHistory + chunk + kMaxMatch + kSlack;
  }

  Inflater() = default;
  Inflater(const Inflater&) = delete;
  Inflater& operator=(const Inflater&) = delete;

  // Decodes one complete stream from `in` into `out`. The stream must
  // produce exactly out.size() bytes; more or fewer is kDirectoryMismatch.
  // Bytes after the end of the stream are ignored.
  Status DecodeWhole(InflateFormat format, std::span<const uint8_t> in,
                     std::span<uint8_t> out);

  // Like DecodeWhole, but matches may also reach the `history` bytes right
  // before out.data(). MSZIP (CAB) uses this: each block is a complete
  // stream that may refer to the previous block's last 32 KB.
  Status DecodeWithHistory(InflateFormat format, std::span<const uint8_t> in,
                           std::span<uint8_t> out, size_t history);

  // Decodes one stream, pulling input with `pull` and pushing output in
  // pieces of about `chunk` bytes with `push`. `buffer` must hold at least
  // StreamBufferSize(chunk) bytes. Returns kCancelled if `push` said stop.
  Status DecodeStream(InflateFormat format, InflatePullFn pull,
                      InflatePushFn push, void* context,
                      std::span<uint8_t> buffer, size_t chunk);

  // Compressed bytes read up to the end of the last stream, counting every
  // byte of the final partial byte. Only meaningful after kOk.
  uint64_t input_consumed() const { return input_consumed_; }

  // Table sizes, from zlib's "enough" tool for these table bits.
  static constexpr unsigned kLitlenTableBits = 11;
  static constexpr unsigned kOffsetTableBits = 8;
  static constexpr unsigned kPrecodeTableBits = 7;
  static constexpr size_t kLitlenTableSize = 2342;
  static constexpr size_t kOffsetTableSize = 402;
  static constexpr size_t kPrecodeTableSize = size_t{1} << kPrecodeTableBits;
  static constexpr size_t kNumLitlenSyms = 288;
  static constexpr size_t kNumOffsetSyms = 32;

  // Input bits, with a 64-bit buffer refilled like LsbBitReader. Public
  // only so the decode loops in inflate.cc can use it.
  struct Bits {
    uint64_t buf = 0;
    unsigned left = 0;
    const uint8_t* next = nullptr;
    const uint8_t* end = nullptr;
    size_t overread = 0;
    uint64_t pulled = 0;  // Bytes of earlier pieces.
    const uint8_t* piece_begin = nullptr;
    InflatePullFn pull = nullptr;
    void* context = nullptr;
  };

  // Where decoded bytes go: history starts at `base`, new bytes are
  // written at `pos`. Streaming stops at `stop`; nothing is written past
  // `end`.
  struct Out {
    uint8_t* base;
    uint8_t* pos;
    uint8_t* stop;  // nullptr: never stop early (whole-buffer mode).
    uint8_t* end;
  };

 private:
  static constexpr size_t kSlack = 64;

  enum class State : uint8_t { kHeader, kStored, kHuffman, kDone };

  void Start(InflateFormat format);
  Status Step(Out& out);
  Status ReadBlockHeader();
  Status ReadDynamicHeader();
  Status CopyStored(Out& out);
  template <bool kDeflate64>
  Status DecodeHuffman(Out& out);
  uint64_t InputPosition() const;

  Bits bits_;
  InflateFormat format_ = InflateFormat::kDeflate;
  State state_ = State::kHeader;
  bool final_block_ = false;
  bool static_tables_loaded_ = false;
  uint32_t stored_left_ = 0;
  uint64_t input_consumed_ = 0;
  const uint32_t* litlen_results_ = nullptr;
  const uint32_t* offset_results_ = nullptr;

  uint32_t litlen_table_[kLitlenTableSize];
  uint32_t offset_table_[kOffsetTableSize];
  uint32_t precode_table_[kPrecodeTableSize];
  // Code lengths; 137 spare entries absorb the longest repeat overrun.
  uint8_t lens_[kNumLitlenSyms + kNumOffsetSyms + 137];
};

}  // namespace fbme::internal

#endif  // FBME_SRC_CODECS_INFLATE_H_
