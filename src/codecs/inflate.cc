// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/codecs/inflate.h"

#include <algorithm>
#include <cstring>

namespace fbme::internal {

namespace {

// Decode table entries are 32 bits:
//   31-16  value: literal byte, length or offset base, or subtable start
//   15     literal
//   14     exceptional: end of block, subtable pointer or invalid symbol
//   13     subtable pointer
//   12     end of block
//   11-8   codeword length (subtable pointer: subtable bits)
//   7-0    codeword length + extra bits (subtable pointer: main table bits)
// One lookup gives everything needed to consume a symbol and its extra
// bits in one shift.
constexpr uint32_t kLiteral = 1u << 15;
constexpr uint32_t kExceptional = 1u << 14;
constexpr uint32_t kSubtable = 1u << 13;
constexpr uint32_t kEndOfBlock = 1u << 12;

constexpr unsigned kMaxCodewordLen = 15;
constexpr unsigned kNumPrecodeSyms = 19;

// The fast loop needs this much room: three literals, the longest Deflate
// match (258) and the 39-byte overshoot of the match copy.
constexpr size_t kFastRoom = 320;
// The fast loop refills at most twice (7 bytes each) per round.
constexpr ptrdiff_t kFastInput = 32;

constexpr uint32_t Entry(uint32_t value, uint32_t extra_bits) {
  return (value << 16) | extra_bits;
}

struct ResultTables {
  uint32_t litlen[Inflater::kNumLitlenSyms];
  uint32_t offset[Inflater::kNumOffsetSyms];
};

constexpr ResultTables MakeResults(bool deflate64) {
  ResultTables t{};
  for (uint32_t i = 0; i < 256; ++i) t.litlen[i] = (i << 16) | kLiteral;
  t.litlen[256] = kExceptional | kEndOfBlock;
  constexpr uint16_t kLengthBase[28] = {
      3,  4,  5,  6,  7,  8,  9,  10, 11, 13,  15,  17,  19,  23,
      27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227};
  for (uint32_t i = 0; i < 28; ++i) {
    t.litlen[257 + i] = Entry(kLengthBase[i], i < 8 ? 0 : i / 4 - 1);
  }
  if (deflate64) {
    t.litlen[285] = Entry(3, 16);
    t.litlen[286] = kExceptional;  // Invalid.
    t.litlen[287] = kExceptional;
  } else {
    // 286 and 287 are not real symbols; libdeflate treats them as 258.
    t.litlen[285] = Entry(258, 0);
    t.litlen[286] = Entry(258, 0);
    t.litlen[287] = Entry(258, 0);
  }
  constexpr uint16_t kOffsetBase[30] = {
      1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
      33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
      1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
  for (uint32_t i = 0; i < 30; ++i) {
    t.offset[i] = Entry(kOffsetBase[i], i < 4 ? 0 : i / 2 - 1);
  }
  if (deflate64) {
    t.offset[30] = Entry(32769, 14);
    t.offset[31] = Entry(49153, 14);
  } else {
    // Like libdeflate: unused codes 30 and 31 repeat code 29.
    t.offset[30] = Entry(24577, 13);
    t.offset[31] = Entry(24577, 13);
  }
  return t;
}

constexpr ResultTables kDeflateResults = MakeResults(false);
constexpr ResultTables kDeflate64Results = MakeResults(true);

constexpr uint32_t kPrecodeResults[kNumPrecodeSyms] = {
    0 << 16,  1 << 16,  2 << 16,  3 << 16,  4 << 16,  5 << 16,  6 << 16,
    7 << 16,  8 << 16,  9 << 16,  10 << 16, 11 << 16, 12 << 16, 13 << 16,
    14 << 16, 15 << 16, 16 << 16, 17 << 16, 18 << 16};

constexpr uint8_t kPrecodeOrder[kNumPrecodeSyms] = {
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

FBME_ALWAYS_INLINE uint64_t LowBits(uint64_t v, unsigned n) {
  return v & ((uint64_t{1} << n) - 1);
}

// Builds a decode table for a canonical Huffman code (zlib's algorithm,
// filling subtables for codes longer than `table_bits`). Accepts the same
// codes as libdeflate: complete codes, plus an empty code or a code with a
// single 1-bit codeword, both mapped to a complete code.
bool BuildTable(const uint8_t* lens, unsigned num_syms, const uint32_t* results,
                unsigned table_bits, uint32_t* table, size_t table_size) {
  uint16_t count[kMaxCodewordLen + 1] = {};
  for (unsigned s = 0; s < num_syms; ++s) ++count[lens[s]];
  count[0] = 0;

  uint32_t codespace = 0;
  for (unsigned len = 1; len <= kMaxCodewordLen; ++len) {
    codespace = (codespace << 1) + count[len];
  }
  constexpr uint32_t kFull = uint32_t{1} << kMaxCodewordLen;
  if (codespace > kFull) return false;  // Over-subscribed.
  if (codespace < kFull) {
    unsigned sym = 0;
    if (codespace != 0) {
      if (codespace != kFull / 2 || count[1] != 1) return false;
      while (lens[sym] != 1) ++sym;
    }
    const uint32_t entry = results[sym] + (1u << 8) + 1;
    for (size_t i = 0; i < (size_t{1} << table_bits); ++i) table[i] = entry;
    return true;
  }

  // Symbols sorted by codeword length, then by value.
  uint16_t offsets[kMaxCodewordLen + 2] = {};
  for (unsigned len = 1; len <= kMaxCodewordLen; ++len) {
    offsets[len + 1] = static_cast<uint16_t>(offsets[len] + count[len]);
  }
  uint16_t sorted[Inflater::kNumLitlenSyms];
  for (unsigned s = 0; s < num_syms; ++s) {
    if (lens[s] != 0) sorted[offsets[lens[s]]++] = static_cast<uint16_t>(s);
  }

  unsigned max = kMaxCodewordLen;
  while (count[max] == 0) --max;
  unsigned len = 1;
  while (count[len] == 0) ++len;

  const unsigned root = table_bits;
  const uint32_t mask = (uint32_t{1} << root) - 1;
  uint32_t huff = 0;  // The current codeword, bit-reversed.
  unsigned curr = root;
  unsigned drop = 0;
  uint32_t low = UINT32_MAX;
  size_t used = size_t{1} << root;
  uint32_t* next = table;
  unsigned i = 0;
  for (;;) {
    const uint32_t here =
        results[sorted[i]] + ((len - drop) << 8) + (len - drop);
    const uint32_t incr = uint32_t{1} << (len - drop);
    uint32_t fill = uint32_t{1} << curr;
    do {
      fill -= incr;
      next[(huff >> drop) + fill] = here;
    } while (fill != 0);

    // Next codeword: increment the reversed code.
    uint32_t bit = uint32_t{1} << (len - 1);
    while ((huff & bit) != 0) bit >>= 1;
    huff = bit != 0 ? (huff & (bit - 1)) + bit : 0;

    ++i;
    if (--count[len] == 0) {
      if (len == max) break;
      len = lens[sorted[i]];
    }
    if (len > root && (huff & mask) != low) {
      // Start a subtable sized to fit the remaining codes with this prefix.
      if (drop == 0) drop = root;
      next += size_t{1} << curr;
      curr = len - drop;
      int left = 1 << curr;
      while (curr + drop < max) {
        left -= count[curr + drop];
        if (left <= 0) break;
        ++curr;
        left <<= 1;
      }
      used += size_t{1} << curr;
      if (used > table_size) return false;
      low = huff & mask;
      table[low] = (static_cast<uint32_t>(next - table) << 16) | kExceptional |
                   kSubtable | (curr << 8) | root;
    }
  }
  return true;
}

// --- Bit input ---------------------------------------------------------

using Bits = Inflater::Bits;

FBME_ALWAYS_INLINE void Consume(Bits& b, unsigned n) {
  b.buf >>= n;
  b.left -= n;
}

// Tops the buffer up to 56..63 bits with one unaligned load. Needs 8 bytes
// of input. Bits above `left` may hold copies of the next input bits.
FBME_ALWAYS_INLINE void RefillFast(Bits& b) {
  b.buf |= Load64Le(b.next) << b.left;
  b.next += 7 - (b.left >> 3);
  b.left |= 56;
}

FBME_NOINLINE void Pull(Bits& b) {
  b.pulled += static_cast<uint64_t>(b.end - b.piece_begin);
  const std::span<const uint8_t> piece = b.pull(b.context);
  if (piece.empty()) {
    b.pull = nullptr;
    b.piece_begin = b.end;
    b.next = b.end;
    return;
  }
  b.piece_begin = piece.data();
  b.next = piece.data();
  b.end = piece.data() + piece.size();
}

// Byte-at-a-time refill. Pulls the next piece when one runs out; past the
// end of the input it adds zero bytes and counts them.
FBME_NOINLINE void RefillSlow(Bits& b) {
  while (b.left < 56) {
    if (b.next == b.end && b.pull != nullptr) Pull(b);
    uint64_t byte = 0;
    if (b.next != b.end) {
      byte = *b.next++;
    } else {
      ++b.overread;
    }
    b.buf &= (uint64_t{1} << b.left) - 1;
    b.buf |= byte << b.left;
    b.left += 8;
  }
}

FBME_ALWAYS_INLINE void Refill(Bits& b) {
  if (FBME_LIKELY(b.end - b.next >= 8)) {
    RefillFast(b);
  } else {
    RefillSlow(b);
  }
}

// True if the decoder used bits from past the end of the input.
FBME_ALWAYS_INLINE bool IsOverrun(const Bits& b) {
  return b.overread * 8 > b.left;
}

// Copies up to `n` bytes from a byte-aligned position. Returns how many
// were copied; fewer than `n` only at the end of the input.
size_t TakeBytes(Bits& b, uint8_t* dst, size_t n) {
  size_t done = 0;
  // Whole bytes still in the bit buffer come first. The last `overread`
  // of them are padding, not input.
  while (done < n && b.left >= 8) {
    if ((b.left >> 3) <= b.overread) return done;
    dst[done++] = static_cast<uint8_t>(b.buf);
    Consume(b, 8);
  }
  if (done == n) return n;
  if (b.overread != 0) return done;
  b.buf = 0;  // Drop copies of input bits; `next` is the next byte.
  while (done < n) {
    if (b.next == b.end) {
      if (b.pull == nullptr) break;
      Pull(b);
      continue;
    }
    const size_t k = std::min(n - done, static_cast<size_t>(b.end - b.next));
    std::memcpy(dst + done, b.next, k);
    b.next += k;
    done += k;
  }
  return done;
}

// --- Match copies -------------------------------------------------------

// Copies a match of `len` bytes from `dist` bytes back. May write up to 39
// bytes past the end of the match. The first chunks are copied without a
// loop test, since most matches are short.
FBME_ALWAYS_INLINE void CopyMatchFast(uint8_t* dst, uint32_t dist,
                                      uint32_t len) {
  const uint8_t* src = dst - dist;
  uint8_t* const end = dst + len;
  if (FBME_LIKELY(dist >= 16)) {
    std::memcpy(dst, src, 16);
    std::memcpy(dst + 16, src + 16, 16);
    dst += 32;
    src += 32;
    while (dst < end) {
      std::memcpy(dst, src, 16);
      dst += 16;
      src += 16;
    }
  } else if (dist >= 8) {
    std::memcpy(dst, src, 8);
    std::memcpy(dst + 8, src + 8, 8);
    std::memcpy(dst + 16, src + 16, 8);
    std::memcpy(dst + 24, src + 24, 8);
    std::memcpy(dst + 32, src + 32, 8);
    dst += 40;
    src += 40;
    while (dst < end) {
      std::memcpy(dst, src, 8);
      dst += 8;
      src += 8;
    }
  } else if (dist == 1) {
    const uint64_t v = 0x0101010101010101ull * *src;
    do {
      std::memcpy(dst, &v, 8);
      std::memcpy(dst + 8, &v, 8);
      dst += 16;
    } while (dst < end);
  } else {
    dst[0] = src[0];
    dst[1] = src[1];
    dst[2] = src[2];
    dst += 3;
    src += 3;
    while (dst < end) *dst++ = *src++;
  }
}

// Copies a match exactly, writing nothing past its end. The copied block
// doubles each step, so short distances stay fast for long matches.
void CopyMatchExact(uint8_t* dst, size_t dist, size_t len) {
  const uint8_t* const src = dst - dist;
  if (dist == 1) {
    std::memset(dst, *src, len);
    return;
  }
  while (len > 0) {
    const size_t n = std::min(len, static_cast<size_t>(dst - src));
    std::memcpy(dst, src, n);
    dst += n;
    len -= n;
  }
}

}  // namespace

// --- Inflater ------------------------------------------------------------

void Inflater::Start(InflateFormat format) {
  format_ = format;
  const ResultTables& results =
      format == InflateFormat::kDeflate64 ? kDeflate64Results : kDeflateResults;
  litlen_results_ = results.litlen;
  offset_results_ = results.offset;
  state_ = State::kHeader;
  final_block_ = false;
  static_tables_loaded_ = false;
  stored_left_ = 0;
  input_consumed_ = 0;
  bits_ = Bits{};
}

uint64_t Inflater::InputPosition() const {
  const size_t buffered = bits_.left >> 3;
  const size_t real = buffered > bits_.overread ? buffered - bits_.overread : 0;
  return bits_.pulled + static_cast<uint64_t>(bits_.next - bits_.piece_begin) -
         real;
}

Status Inflater::ReadBlockHeader() {
  Refill(bits_);
  final_block_ = (bits_.buf & 1) != 0;
  const unsigned type = static_cast<unsigned>(bits_.buf >> 1) & 3;
  Consume(bits_, 3);
  switch (type) {
    case 0: {
      Consume(bits_, bits_.left & 7);
      uint8_t header[4];
      if (TakeBytes(bits_, header, 4) != 4) {
        return Status(StatusCode::kTruncated);
      }
      const uint16_t len = Load16Le(header);
      const uint16_t nlen = Load16Le(header + 2);
      if (len != static_cast<uint16_t>(~nlen)) {
        return Status(StatusCode::kCorruptData);
      }
      stored_left_ = len;
      state_ = State::kStored;
      return Status::Ok();
    }
    case 1: {
      if (!static_tables_loaded_) {
        std::memset(lens_, 8, 144);
        std::memset(lens_ + 144, 9, 112);
        std::memset(lens_ + 256, 7, 24);
        std::memset(lens_ + 280, 8, 8);
        std::memset(lens_ + kNumLitlenSyms, 5, kNumOffsetSyms);
        if (!BuildTable(lens_ + kNumLitlenSyms, kNumOffsetSyms, offset_results_,
                        kOffsetTableBits, offset_table_, kOffsetTableSize) ||
            !BuildTable(lens_, kNumLitlenSyms, litlen_results_,
                        kLitlenTableBits, litlen_table_, kLitlenTableSize)) {
          return Status(StatusCode::kBadHuffmanTable);
        }
        static_tables_loaded_ = true;
      }
      state_ = State::kHuffman;
      return Status::Ok();
    }
    case 2: {
      static_tables_loaded_ = false;
      const Status s = ReadDynamicHeader();
      if (!s.ok()) return s;
      state_ = State::kHuffman;
      return Status::Ok();
    }
    default:
      return Status(StatusCode::kCorruptData);
  }
}

Status Inflater::ReadDynamicHeader() {
  Refill(bits_);
  const unsigned num_litlen = 257 + static_cast<unsigned>(bits_.buf & 31);
  const unsigned num_offset = 1 + static_cast<unsigned>((bits_.buf >> 5) & 31);
  const unsigned num_precode =
      4 + static_cast<unsigned>((bits_.buf >> 10) & 15);
  Consume(bits_, 14);

  uint8_t precode_lens[kNumPrecodeSyms] = {};
  for (unsigned i = 0; i < num_precode; ++i) {
    if (bits_.left < 3) Refill(bits_);
    precode_lens[kPrecodeOrder[i]] = static_cast<uint8_t>(bits_.buf & 7);
    Consume(bits_, 3);
  }
  if (!BuildTable(precode_lens, kNumPrecodeSyms, kPrecodeResults,
                  kPrecodeTableBits, precode_table_, kPrecodeTableSize)) {
    return Status(StatusCode::kBadHuffmanTable);
  }

  const unsigned total = num_litlen + num_offset;
  unsigned i = 0;
  while (i < total) {
    if (bits_.left < 14) Refill(bits_);
    if (IsOverrun(bits_)) return Status(StatusCode::kTruncated);
    const uint32_t e = precode_table_[bits_.buf & (kPrecodeTableSize - 1)];
    Consume(bits_, e & 0xFF);
    const unsigned sym = e >> 16;
    if (sym < 16) {
      lens_[i++] = static_cast<uint8_t>(sym);
      continue;
    }
    // Runs may overshoot `total`; lens_ has room for the longest one.
    if (sym == 16) {
      if (i == 0) return Status(StatusCode::kBadHuffmanTable);
      const unsigned n = 3 + static_cast<unsigned>(bits_.buf & 3);
      Consume(bits_, 2);
      std::memset(lens_ + i, lens_[i - 1], n);
      i += n;
    } else if (sym == 17) {
      const unsigned n = 3 + static_cast<unsigned>(bits_.buf & 7);
      Consume(bits_, 3);
      std::memset(lens_ + i, 0, n);
      i += n;
    } else {
      const unsigned n = 11 + static_cast<unsigned>(bits_.buf & 127);
      Consume(bits_, 7);
      std::memset(lens_ + i, 0, n);
      i += n;
    }
  }
  if (i != total) return Status(StatusCode::kBadHuffmanTable);
  if (IsOverrun(bits_)) return Status(StatusCode::kTruncated);

  if (!BuildTable(lens_ + num_litlen, num_offset, offset_results_,
                  kOffsetTableBits, offset_table_, kOffsetTableSize) ||
      !BuildTable(lens_, num_litlen, litlen_results_, kLitlenTableBits,
                  litlen_table_, kLitlenTableSize)) {
    return Status(StatusCode::kBadHuffmanTable);
  }
  return Status::Ok();
}

Status Inflater::CopyStored(Out& out) {
  while (stored_left_ > 0) {
    size_t room;
    if (out.stop != nullptr) {
      if (out.pos >= out.stop) return Status::Ok();  // Output piece full.
      room = static_cast<size_t>(out.stop - out.pos);
    } else {
      room = static_cast<size_t>(out.end - out.pos);
      if (stored_left_ > room) return Status(StatusCode::kDirectoryMismatch);
    }
    const size_t want = std::min<size_t>(stored_left_, room);
    const size_t got = TakeBytes(bits_, out.pos, want);
    out.pos += got;
    stored_left_ -= static_cast<uint32_t>(got);
    if (got < want) return Status(StatusCode::kTruncated);
  }
  state_ = final_block_ ? State::kDone : State::kHeader;
  return Status::Ok();
}

template <bool kDeflate64>
Status Inflater::DecodeHuffman(Out& out) {
  constexpr uint64_t kLitlenMask = (uint64_t{1} << kLitlenTableBits) - 1;
  constexpr uint64_t kOffsetMask = (uint64_t{1} << kOffsetTableBits) - 1;
  constexpr unsigned kMaxOffsetBits = kMaxCodewordLen + (kDeflate64 ? 14 : 13);

  Bits b = bits_;
  uint8_t* pos = out.pos;
  uint8_t* const base = out.base;
  uint8_t* const end = out.end;
  const uint32_t* const litlen = litlen_table_;
  const uint32_t* const offset = offset_table_;
  uint8_t* fast_end;
  if (out.stop != nullptr) {
    fast_end = out.stop;  // The buffer has kMaxMatch + kSlack after it.
  } else {
    fast_end =
        static_cast<size_t>(end - pos) > kFastRoom ? end - kFastRoom : pos;
  }
  Status status;

  for (;;) {
    // Fast loop: no bounds checks; room for any match is guaranteed. Like
    // libdeflate, it keeps the next litlen entry preloaded, so the table
    // lookup overlaps the match copy, and it subtracts whole entries from
    // `left`, whose low byte alone is meaningful here.
    if (pos < fast_end && b.end - b.next >= kFastInput) {
      uint64_t buf = b.buf;
      uint32_t left = b.left;
      const uint8_t* next = b.next;
      auto refill = [&]() FBME_ALWAYS_INLINE_LAMBDA {
        buf |= Load64Le(next) << static_cast<uint8_t>(left);
        next += 7 - (static_cast<uint8_t>(left) >> 3);
        left |= 56;
      };
      auto consume = [&](uint32_t entry) FBME_ALWAYS_INLINE_LAMBDA {
        buf >>= static_cast<uint8_t>(entry);
        left -= entry;
      };
      // After a refill all 64 bits of `buf` are real input, even those
      // above `left`. So a few lookups may run before the next refill as
      // long as at most 64 - 11 bits were consumed since it.
      refill();
      uint32_t e = litlen[buf & kLitlenMask];
      do {
        uint64_t saved = buf;
        consume(e);
        if (e & kLiteral) {
          uint32_t lit = e >> 16;
          e = litlen[buf & kLitlenMask];
          saved = buf;
          consume(e);
          *pos++ = static_cast<uint8_t>(lit);
          if (e & kLiteral) {
            lit = e >> 16;
            if constexpr (!kDeflate64) {
              // Deflate lengths take at most 20 bits, so a third symbol
              // still fits: 15 + 15 + 20 <= 56.
              e = litlen[buf & kLitlenMask];
              saved = buf;
              consume(e);
              *pos++ = static_cast<uint8_t>(lit);
              if (e & kLiteral) {
                lit = e >> 16;
                e = litlen[buf & kLitlenMask];
                refill();
                *pos++ = static_cast<uint8_t>(lit);
                continue;
              }
            } else {
              // Deflate64 lengths take up to 31 bits: refill first.
              e = litlen[buf & kLitlenMask];
              refill();
              *pos++ = static_cast<uint8_t>(lit);
              continue;
            }
          }
        }
        if (FBME_UNLIKELY(e & kExceptional)) {
          if (e & kEndOfBlock) goto fast_end_of_block;
          if (!(e & kSubtable)) goto fast_invalid;
          // The main table bits are consumed; look up the rest.
          e = litlen[(e >> 16) + LowBits(buf, (e >> 8) & 0xF)];
          saved = buf;
          consume(e);
          if (e & kLiteral) {
            *pos++ = static_cast<uint8_t>(e >> 16);
            e = litlen[buf & kLitlenMask];
            refill();
            continue;
          }
          if (e & kEndOfBlock) goto fast_end_of_block;
          if (e & kExceptional) goto fast_invalid;
        }
        {
          const uint32_t len =
              (e >> 16) +
              static_cast<uint32_t>(LowBits(saved, static_cast<uint8_t>(e)) >>
                                    ((e >> 8) & 0xF));
          e = offset[buf & kOffsetMask];
          // Enough bits for the offset and the next litlen lookup.
          if (static_cast<uint8_t>(left) < kMaxOffsetBits + kLitlenTableBits) {
            refill();
          }
          if (FBME_UNLIKELY(e & kExceptional)) {
            consume(e);
            e = offset[(e >> 16) + LowBits(buf, (e >> 8) & 0xF)];
          }
          saved = buf;
          consume(e);
          const uint32_t dist =
              (e >> 16) +
              static_cast<uint32_t>(LowBits(saved, static_cast<uint8_t>(e)) >>
                                    ((e >> 8) & 0xF));
          if (FBME_UNLIKELY(dist > static_cast<size_t>(pos - base))) {
            goto fast_invalid;
          }
          e = litlen[buf & kLitlenMask];
          refill();
          if (kDeflate64 && FBME_UNLIKELY(len > 258)) {
            if (len > static_cast<size_t>(end - pos)) goto fast_too_long;
            CopyMatchExact(pos, dist, len);
          } else {
            CopyMatchFast(pos, dist, len);
          }
          pos += len;
        }
      } while (pos < fast_end && b.end - next >= kFastInput);
      // The preloaded entry is dropped; its bits are still in `buf`.
      b.buf = buf;
      b.left = static_cast<uint8_t>(left);
      b.next = next;
      goto careful;

    fast_end_of_block:
      b.buf = buf;
      b.left = static_cast<uint8_t>(left);
      b.next = next;
      state_ = final_block_ ? State::kDone : State::kHeader;
      goto done;
    fast_invalid:
      b.buf = buf;
      b.left = static_cast<uint8_t>(left);
      b.next = next;
      status = Status(StatusCode::kCorruptData);
      goto done;
    fast_too_long:
      b.buf = buf;
      b.left = static_cast<uint8_t>(left);
      b.next = next;
      status = Status(StatusCode::kDirectoryMismatch);
      goto done;
    }

  careful:
    // Careful path: one symbol with full checks, then back to the top.
    if (out.stop != nullptr && pos >= out.stop) goto done;  // Piece full.
    if (FBME_UNLIKELY(IsOverrun(b))) {
      status = Status(StatusCode::kTruncated);
      goto done;
    }
    Refill(b);
    {
      uint32_t e = litlen[b.buf & kLitlenMask];
      if (e & kSubtable) {
        Consume(b, e & 0xFF);
        e = litlen[(e >> 16) + LowBits(b.buf, (e >> 8) & 0xF)];
      }
      if (e & kLiteral) {
        if (FBME_UNLIKELY(pos >= end)) {
          status = Status(StatusCode::kDirectoryMismatch);
          goto done;
        }
        Consume(b, e & 0xFF);
        *pos++ = static_cast<uint8_t>(e >> 16);
        continue;
      }
      if (e & kEndOfBlock) {
        Consume(b, e & 0xFF);
        state_ = final_block_ ? State::kDone : State::kHeader;
        goto done;
      }
      if (e & kExceptional) {
        status = Status(StatusCode::kCorruptData);
        goto done;
      }
      unsigned total = e & 0xFF;
      const uint32_t len =
          (e >> 16) +
          static_cast<uint32_t>(LowBits(b.buf, total) >> ((e >> 8) & 0xF));
      Consume(b, total);

      Refill(b);
      uint32_t d = offset[b.buf & kOffsetMask];
      if (d & kExceptional) {
        Consume(b, d & 0xFF);
        d = offset[(d >> 16) + LowBits(b.buf, (d >> 8) & 0xF)];
      }
      total = d & 0xFF;
      const uint32_t dist =
          (d >> 16) +
          static_cast<uint32_t>(LowBits(b.buf, total) >> ((d >> 8) & 0xF));
      Consume(b, total);
      if (IsOverrun(b)) {
        status = Status(StatusCode::kTruncated);
        goto done;
      }
      if (dist > static_cast<size_t>(pos - base)) {
        status = Status(StatusCode::kCorruptData);
        goto done;
      }
      if (len > static_cast<size_t>(end - pos)) {
        status = Status(StatusCode::kDirectoryMismatch);
        goto done;
      }
      CopyMatchExact(pos, dist, len);
      pos += len;
    }
  }

done:
  bits_ = b;
  out.pos = pos;
  return status;
}

Status Inflater::Step(Out& out) {
  for (;;) {
    switch (state_) {
      case State::kHeader: {
        const Status s = ReadBlockHeader();
        if (!s.ok()) return s;
        if (IsOverrun(bits_)) return Status(StatusCode::kTruncated);
        break;
      }
      case State::kStored: {
        const Status s = CopyStored(out);
        if (!s.ok() || state_ == State::kStored) return s;
        break;
      }
      case State::kHuffman: {
        const Status s = format_ == InflateFormat::kDeflate64
                             ? DecodeHuffman<true>(out)
                             : DecodeHuffman<false>(out);
        if (!s.ok() || state_ == State::kHuffman) return s;
        break;
      }
      case State::kDone:
        return Status::Ok();
    }
  }
}

Status Inflater::DecodeWhole(InflateFormat format, std::span<const uint8_t> in,
                             std::span<uint8_t> out) {
  return DecodeWithHistory(format, in, out, 0);
}

Status Inflater::DecodeWithHistory(InflateFormat format,
                                   std::span<const uint8_t> in,
                                   std::span<uint8_t> out, size_t history) {
  Start(format);
  bits_.piece_begin = in.data();
  bits_.next = in.data();
  bits_.end = in.data() + in.size();
  Out o{out.data() - history, out.data(), nullptr, out.data() + out.size()};
  const Status s = Step(o);
  if (!s.ok()) return s;
  if (IsOverrun(bits_)) return Status(StatusCode::kTruncated);
  if (o.pos != o.end) return Status(StatusCode::kDirectoryMismatch);
  input_consumed_ = InputPosition();
  return Status::Ok();
}

Status Inflater::DecodeStream(InflateFormat format, InflatePullFn pull,
                              InflatePushFn push, void* context,
                              std::span<uint8_t> buffer, size_t chunk) {
  if (chunk == 0 || buffer.size() < StreamBufferSize(chunk)) {
    return Status(StatusCode::kInvalidArgument);
  }
  Start(format);
  bits_.pull = pull;
  bits_.context = context;
  uint8_t* const base = buffer.data();
  uint8_t* const stop = base + kHistory + chunk;
  Out o{base, base, stop, stop + kMaxMatch + kSlack};
  uint8_t* emit = base;
  for (;;) {
    const Status s = Step(o);
    if (!s.ok()) return s;
    const bool done = state_ == State::kDone;
    if (done && IsOverrun(bits_)) return Status(StatusCode::kTruncated);
    if (o.pos > emit &&
        !push(context, {emit, static_cast<size_t>(o.pos - emit)})) {
      return Status(StatusCode::kCancelled);
    }
    if (done) {
      input_consumed_ = InputPosition();
      return Status::Ok();
    }
    // Keep the last kHistory bytes as the window for the next piece.
    const size_t keep = std::min(static_cast<size_t>(o.pos - base), kHistory);
    std::memmove(base, o.pos - keep, keep);
    o.pos = base + keep;
    emit = o.pos;
  }
}

}  // namespace fbme::internal
