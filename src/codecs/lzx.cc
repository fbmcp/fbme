// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/codecs/lzx.h"

#include <algorithm>
#include <array>
#include <cstring>

#include "src/core/compiler.h"

namespace fbme::internal {

namespace {

constexpr unsigned kPreTreeSymbols = 20;
constexpr unsigned kNumSlots = 51;
constexpr unsigned kMinMatch = 2;
// E8 translation stops at this frame (1 GB of output).
constexpr uint32_t kE8FrameLimit = 32768;

// Position slots per window size, 2^15 .. 2^21.
constexpr unsigned kSlotsForWindow[7] = {30, 32, 34, 36, 38, 42, 50};

struct SlotTables {
  std::array<uint8_t, kNumSlots> extra_bits{};
  std::array<uint32_t, kNumSlots> base{};
};

// extra_bits: 0,0,0,0,1,1,2,2,...,16,16,17,17,17...; base: running sum.
constexpr SlotTables MakeSlotTables() {
  SlotTables t;
  unsigned j = 0;
  for (unsigned i = 0; i < kNumSlots; i += 2) {
    t.extra_bits[i] = static_cast<uint8_t>(j);
    if (i + 1 < kNumSlots) t.extra_bits[i + 1] = static_cast<uint8_t>(j);
    if (i != 0 && j < 17) ++j;
  }
  uint32_t base = 0;
  for (unsigned i = 0; i < kNumSlots; ++i) {
    t.base[i] = base;
    base += uint32_t{1} << t.extra_bits[i];
  }
  return t;
}

constexpr SlotTables kSlots = MakeSlotTables();
static_assert(kSlots.base[4] == 4 && kSlots.extra_bits[4] == 1);
static_assert(kSlots.extra_bits[36] == 17 && kSlots.extra_bits[50] == 17);

}  // namespace

template <unsigned kTableBits, unsigned kSymbols>
Status LzxHuffman<kTableBits, kSymbols>::Build(const uint8_t* lengths,
                                               unsigned symbols) {
  unsigned count[kMaxCodeBits + 1] = {};
  for (unsigned s = 0; s < symbols; ++s) {
    if (lengths[s] > kMaxCodeBits) return Status(StatusCode::kBadHuffmanTable);
    ++count[lengths[s]];
  }
  std::fill(std::begin(table_), std::end(table_), kEmpty);
  if (count[0] == symbols) return Status::Ok();  // No symbols at all.

  // The code must fill the code space exactly.
  int64_t left = 1;
  for (unsigned len = 1; len <= kMaxCodeBits; ++len) {
    left = (left << 1) - count[len];
    if (left < 0) return Status(StatusCode::kBadHuffmanTable);
  }
  if (left != 0) return Status(StatusCode::kBadHuffmanTable);

  // Canonical codes: shorter codes first, then in symbol order.
  uint32_t next[kMaxCodeBits + 1] = {};
  uint32_t code = 0;
  count[0] = 0;
  for (unsigned len = 1; len <= kMaxCodeBits; ++len) {
    code = (code + count[len - 1]) << 1;
    next[len] = code;
  }

  size_t next_sub = size_t{1} << kTableBits;
  for (unsigned s = 0; s < symbols; ++s) {
    const unsigned len = lengths[s];
    if (len == 0) continue;
    const uint32_t c = next[len]++;
    const uint32_t entry = (uint32_t{len} << 16) | s;
    if (len <= kTableBits) {
      const size_t start = size_t{c} << (kTableBits - len);
      std::fill_n(table_ + start, size_t{1} << (kTableBits - len), entry);
      continue;
    }
    const size_t prefix = c >> (len - kTableBits);
    if (table_[prefix] == kEmpty) {
      table_[prefix] = kSubtable | static_cast<uint32_t>(next_sub);
      next_sub += size_t{1} << kSubBits;
    }
    const size_t sub = table_[prefix] & 0xFFFF;
    const uint32_t low = c & ((uint32_t{1} << (len - kTableBits)) - 1);
    const size_t start = sub + (size_t{low} << (kMaxCodeBits - len));
    std::fill_n(table_ + start, size_t{1} << (kMaxCodeBits - len), entry);
  }
  return Status::Ok();
}

Status LzxDecoder::Init(unsigned window_bits, std::span<uint8_t> window) {
  if (window_bits < kMinWindowBits || window_bits > kMaxWindowBits) {
    return Status(StatusCode::kUnsupported);
  }
  if (window.size() < WindowBytes(window_bits)) {
    return Status(StatusCode::kInvalidArgument);
  }
  window_ = window.data();
  window_size_ = size_t{1} << window_bits;
  window_pos_ = 0;
  main_symbols_ = kNumChars + kSlotsForWindow[window_bits - 15] * 8;
  offset_ = 0;
  frame_index_ = 0;
  r0_ = r1_ = r2_ = 1;
  block_remaining_ = 0;
  block_length_ = 0;
  block_type_ = kNoBlock;
  header_read_ = false;
  intel_started_ = false;
  intel_size_ = 0;
  std::memset(main_lengths_, 0, sizeof(main_lengths_));
  std::memset(length_lengths_, 0, sizeof(length_lengths_));
  std::memset(aligned_lengths_, 0, sizeof(aligned_lengths_));
  return Status::Ok();
}

Status LzxDecoder::ReadLengths(MsbWordBitReader& bits, uint8_t* lengths,
                               unsigned first, unsigned last) {
  uint8_t pre[kPreTreeSymbols];
  for (uint8_t& p : pre) {
    bits.Refill();
    p = static_cast<uint8_t>(bits.Read(4));
  }
  if (Status s = pretree_.Build(pre); !s.ok()) return s;
  // Lengths are sent as differences mod 17 from the previous block's.
  auto delta = [](uint8_t old, uint32_t z) {
    return static_cast<uint8_t>((old + 17 - z) % 17);
  };
  // A run may end past `last`, as in libmspack; the arrays have room.
  for (unsigned x = first; x < last;) {
    bits.Refill();
    const uint32_t z = pretree_.Decode(bits);
    if (z == 17) {
      const unsigned run = bits.Read(4) + 4;
      std::memset(lengths + x, 0, run);
      x += run;
    } else if (z == 18) {
      const unsigned run = bits.Read(5) + 20;
      std::memset(lengths + x, 0, run);
      x += run;
    } else if (z == 19) {
      const unsigned run = bits.Read(1) + 4;
      bits.Refill();
      const uint32_t z2 = pretree_.Decode(bits);
      if (z2 > 16) return Status(StatusCode::kCorruptData);
      std::memset(lengths + x, delta(lengths[x], z2), run);
      x += run;
    } else if (z <= 16) {
      lengths[x] = delta(lengths[x], z);
      ++x;
    } else {
      return Status(StatusCode::kCorruptData);
    }
  }
  return Status::Ok();
}

Status LzxDecoder::ReadBlockHeader(MsbWordBitReader& bits, const uint8_t*& raw,
                                   const uint8_t* end, bool& raw_mode) {
  if (raw_mode) {
    // The previous block was uncompressed: skip its pad byte, then read
    // bits again from there.
    if ((block_length_ & 1) != 0) {
      if (raw == end) return Status(StatusCode::kTruncated);
      ++raw;
    }
    bits.Seek(raw);
    raw_mode = false;
  }
  bits.Refill();
  block_type_ = static_cast<uint8_t>(bits.Read(3));
  const uint32_t high = bits.Read(16);
  const uint32_t low = bits.Read(8);
  block_length_ = (high << 8) | low;
  block_remaining_ = block_length_;
  switch (block_type_) {
    case kAligned:
      for (uint8_t& a : aligned_lengths_) {
        bits.Refill();
        a = static_cast<uint8_t>(bits.Read(3));
      }
      if (Status s = aligned_.Build(aligned_lengths_); !s.ok()) return s;
      [[fallthrough]];
    case kVerbatim: {
      if (Status s = ReadLengths(bits, main_lengths_, 0, kNumChars); !s.ok()) {
        return s;
      }
      if (Status s = ReadLengths(bits, main_lengths_, kNumChars, main_symbols_);
          !s.ok()) {
        return s;
      }
      if (Status s = main_.Build(main_lengths_, main_symbols_); !s.ok()) {
        return s;
      }
      if (main_lengths_[0xE8] != 0) intel_started_ = true;
      if (Status s = ReadLengths(bits, length_lengths_, 0, kNumLengthSymbols);
          !s.ok()) {
        return s;
      }
      return length_.Build(length_lengths_);
    }
    case kUncompressed: {
      intel_started_ = true;
      // Skip to the next 16-bit boundary, or 16 bits if already on one.
      const bool on_boundary = (bits.bits_left() & 15) == 0;
      bits.AlignToWord();
      if (bits.IsOverrun()) return Status(StatusCode::kTruncated);
      raw = bits.BytePosition() + (on_boundary ? 2 : 0);
      if (raw > end || end - raw < 12) return Status(StatusCode::kTruncated);
      r0_ = Load32Le(raw);
      r1_ = Load32Le(raw + 4);
      r2_ = Load32Le(raw + 8);
      raw += 12;
      raw_mode = true;
      return Status::Ok();
    }
    default:
      return Status(StatusCode::kCorruptData);
  }
}

template <bool kAlignedBlock>
Status LzxDecoder::DecodeSymbols(MsbWordBitReader& bits, size_t& wpos,
                                 size_t target, size_t frame_end) {
  uint8_t* const window = window_;
  const size_t mask = window_size_ - 1;
  uint32_t r0 = r0_;
  uint32_t r1 = r1_;
  uint32_t r2 = r2_;
  size_t pos = wpos;
  Status status;
  while (pos < target) {
    bits.Refill();
    const uint32_t sym = main_.Decode(bits);
    if (sym < kNumChars) {
      window[pos++] = static_cast<uint8_t>(sym);
      continue;
    }
    if (FBME_UNLIKELY(sym >= main_symbols_)) {
      status = Status(StatusCode::kCorruptData);
      break;
    }
    const uint32_t m = sym - kNumChars;
    uint32_t length = m & 7;
    if (length == 7) {
      const uint32_t extra = length_.Decode(bits);
      if (FBME_UNLIKELY(extra >= kNumLengthSymbols)) {
        status = Status(StatusCode::kCorruptData);
        break;
      }
      length += extra;
    }
    length += kMinMatch;
    const uint32_t slot = m >> 3;
    uint32_t offset;
    if (slot == 0) {
      offset = r0;
    } else if (slot == 1) {
      offset = r1;
      r1 = r0;
      r0 = offset;
    } else if (slot == 2) {
      offset = r2;
      r2 = r0;
      r0 = offset;
    } else {
      const unsigned extra = kSlots.extra_bits[slot];
      offset = kSlots.base[slot] - 2;
      bits.Refill();
      if (kAlignedBlock && extra >= 3) {
        if (extra > 3) offset += bits.Read(extra - 3) << 3;
        bits.Refill();
        const uint32_t a = aligned_.Decode(bits);
        if (FBME_UNLIKELY(a >= 8)) {
          status = Status(StatusCode::kCorruptData);
          break;
        }
        offset += a;
      } else if (extra > 0) {
        offset += bits.Read(extra);
      } else {
        offset = 1;  // Slot 3.
      }
      r2 = r1;
      r1 = r0;
      r0 = offset;
    }
    // A match never runs past the frame, and never refers to bytes before
    // the start of the stream or farther back than the window.
    const uint64_t produced = offset_ + (pos - window_pos_);
    if (FBME_UNLIKELY(length > frame_end - pos || offset > produced ||
                      offset > window_size_)) {
      status = Status(StatusCode::kCorruptData);
      break;
    }
    // Copy exactly `length` bytes: the bytes after the match are the
    // oldest history, which later far matches may still need.
    const size_t src = (pos - offset) & mask;
    if (src + length <= window_size_ && (offset >= length || src > pos)) {
      // No wrap, and every byte read is an old one: one memmove.
      std::memmove(window + pos, window + src, length);
    } else {
      // The match repeats its own output, or wraps around the window.
      for (uint32_t i = 0; i < length; ++i) {
        window[pos + i] = window[(src + i) & mask];
      }
    }
    pos += length;
  }
  r0_ = r0;
  r1_ = r1;
  r2_ = r2;
  wpos = pos;
  return status;
}

Status LzxDecoder::DecodeFrame(std::span<const uint8_t> in, size_t& pos,
                               size_t size, uint8_t* out) {
  if (size == 0 || size > kFrameSize || window_pos_ + size > window_size_ ||
      pos > in.size()) {
    return Status(StatusCode::kCorruptData);
  }
  const uint8_t* const end = in.data() + in.size();
  MsbWordBitReader bits(in.data() + pos, end);
  const uint8_t* raw = in.data() + pos;
  bool raw_mode = block_type_ == kUncompressed;

  if (!header_read_) {
    bits.Refill();
    if (bits.Read(1) != 0) {
      const uint32_t high = bits.Read(16);
      bits.Refill();
      const uint32_t low = bits.Read(16);
      intel_size_ = static_cast<int32_t>((high << 16) | low);
    }
    header_read_ = true;
  }

  const size_t frame_start = window_pos_;
  const size_t frame_end = frame_start + size;
  size_t wpos = frame_start;
  while (wpos < frame_end) {
    if (block_remaining_ == 0) {
      if (Status s = ReadBlockHeader(bits, raw, end, raw_mode); !s.ok()) {
        return s;
      }
      if (block_remaining_ == 0) continue;  // An empty block.
    }
    const size_t run = std::min<size_t>(block_remaining_, frame_end - wpos);
    const size_t start = wpos;
    Status s;
    switch (block_type_) {
      case kVerbatim:
        s = DecodeSymbols<false>(bits, wpos, start + run, frame_end);
        break;
      case kAligned:
        s = DecodeSymbols<true>(bits, wpos, start + run, frame_end);
        break;
      case kUncompressed:
        if (static_cast<size_t>(end - raw) < run) {
          return Status(StatusCode::kTruncated);
        }
        std::memcpy(window_ + wpos, raw, run);
        raw += run;
        wpos += run;
        break;
      default:
        return Status(StatusCode::kCorruptData);
    }
    if (!s.ok()) return s;
    // A match must end inside its block and its frame (the frame is
    // checked while decoding), as in libmspack.
    const size_t produced = wpos - start;
    if (produced > block_remaining_) return Status(StatusCode::kCorruptData);
    block_remaining_ -= static_cast<uint32_t>(produced);
  }

  if (raw_mode) {
    pos = static_cast<size_t>(raw - in.data());
  } else {
    if (bits.IsOverrun()) return Status(StatusCode::kTruncated);
    bits.AlignToWord();
    pos = static_cast<size_t>(bits.BytePosition() - in.data());
  }

  if (out != nullptr) {
    std::memcpy(out, window_ + frame_start, size);
    if (intel_started_ && intel_size_ != 0 && frame_index_ < kE8FrameLimit &&
        size > 10) {
      TranslateE8(out, size);
    }
  }
  window_pos_ = frame_end == window_size_ ? 0 : frame_end;
  offset_ += size;
  ++frame_index_;
  return Status::Ok();
}

void LzxDecoder::TranslateE8(uint8_t* data, size_t size) const {
  // Positions are 32-bit, as in the format.
  const auto frame_pos = static_cast<int32_t>(offset_);
  const int32_t file_size = intel_size_;
  const size_t stop = size - 10;
  for (size_t i = 0; i < stop;) {
    const void* hit = std::memchr(data + i, 0xE8, stop - i);
    if (hit == nullptr) break;
    i = static_cast<size_t>(static_cast<const uint8_t*>(hit) - data);
    const int32_t cur = frame_pos + static_cast<int32_t>(i);
    const auto abs = static_cast<int32_t>(Load32Le(data + i + 1));
    if (abs >= -cur && abs < file_size) {
      const int32_t rel = abs >= 0 ? abs - cur : abs + file_size;
      const auto u = static_cast<uint32_t>(rel);
      data[i + 1] = static_cast<uint8_t>(u);
      data[i + 2] = static_cast<uint8_t>(u >> 8);
      data[i + 3] = static_cast<uint8_t>(u >> 16);
      data[i + 4] = static_cast<uint8_t>(u >> 24);
    }
    i += 5;
  }
}

template class LzxHuffman<8, 20>;
template class LzxHuffman<12, LzxDecoder::kMaxMainSymbols>;
template class LzxHuffman<12, LzxDecoder::kNumLengthSymbols>;
template class LzxHuffman<7, 8>;

}  // namespace fbme::internal
