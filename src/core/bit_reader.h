// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Bit readers shared by the decoders.
//
// LsbBitReader: Deflate order. Bits come out of each byte starting with the
//   least significant bit.
// MsbWordBitReader: LZX order. The input is a series of 16-bit little-endian
//   words, and bits come out of each word starting with the most significant.
//
// Both keep a 64-bit bit buffer. The fast refill needs no branches and reads
// one unaligned word; it is only allowed while CanRefillFast() is true, which
// lets decoders run a fast loop without bounds checks and a careful tail loop
// for the last bytes. Past the end of the input both readers feed zero bits
// and count them, so a decoder checks IsOverrun() once at the end instead of
// on every read.

#ifndef FBME_SRC_CORE_BIT_READER_H_
#define FBME_SRC_CORE_BIT_READER_H_

#include <cstddef>
#include <cstdint>

#include "src/core/compiler.h"

namespace fbme::internal {

class LsbBitReader {
 public:
  // After any refill at least this many bits are available.
  static constexpr unsigned kMinBitsAfterRefill = 56;

  LsbBitReader(const uint8_t* begin, const uint8_t* end)
      : next_(begin), end_(end) {}

  // True while at least 8 input bytes remain, so RefillFast() is safe.
  FBME_ALWAYS_INLINE bool CanRefillFast() const { return end_ - next_ >= 8; }

  // Tops the buffer up to 56..63 bits with one unaligned 8-byte load. Bits
  // above bits_left_ may already hold the same input bits from an earlier
  // load; OR-ing identical bits again is harmless.
  FBME_ALWAYS_INLINE void RefillFast() {
    bit_buffer_ |= Load64Le(next_) << bits_left_;
    next_ += 7 - (bits_left_ >> 3);
    bits_left_ |= kMinBitsAfterRefill;
  }

  // Byte-at-a-time refill used near the end of the input.
  FBME_NOINLINE void RefillSafe() {
    while (bits_left_ <= kMinBitsAfterRefill) {
      uint64_t byte = 0;
      if (next_ < end_) {
        byte = *next_++;
      } else {
        ++overread_bytes_;
      }
      // Clear the bits first: an earlier fast refill may have left input
      // bits there, and past the end they must become zero.
      bit_buffer_ &= (uint64_t{1} << bits_left_) - 1;
      bit_buffer_ |= byte << bits_left_;
      bits_left_ += 8;
    }
  }

  FBME_ALWAYS_INLINE void Refill() {
    if (FBME_LIKELY(CanRefillFast())) {
      RefillFast();
    } else {
      RefillSafe();
    }
  }

  // The next `n` bits (n <= 56), without consuming them. Requires a refill
  // that guarantees `n` bits.
  FBME_ALWAYS_INLINE uint32_t Peek(unsigned n) const {
    return static_cast<uint32_t>(bit_buffer_ & ((uint64_t{1} << n) - 1));
  }

  FBME_ALWAYS_INLINE void Consume(unsigned n) {
    bit_buffer_ >>= n;
    bits_left_ -= n;
  }

  FBME_ALWAYS_INLINE uint32_t Read(unsigned n) {
    const uint32_t v = Peek(n);
    Consume(n);
    return v;
  }

  // The whole buffer, for table lookups that index by the low bits.
  FBME_ALWAYS_INLINE uint64_t bits() const { return bit_buffer_; }
  FBME_ALWAYS_INLINE unsigned bits_left() const { return bits_left_; }

  // Drops bits up to the next byte boundary.
  void AlignToByte() { Consume(bits_left_ & 7); }

  // Input position of the next unconsumed byte. Call after AlignToByte().
  const uint8_t* BytePosition() const {
    const size_t buffered = bits_left_ >> 3;
    const size_t real =
        buffered > overread_bytes_ ? buffered - overread_bytes_ : 0;
    return next_ - real;
  }

  // Restarts reading at `position` with an empty bit buffer.
  void Seek(const uint8_t* position) {
    next_ = position;
    bit_buffer_ = 0;
    bits_left_ = 0;
    overread_bytes_ = 0;
  }

  // True if the decoder consumed bits that lie past the end of the input.
  bool IsOverrun() const { return overread_bytes_ * 8 > bits_left_; }

 private:
  uint64_t bit_buffer_ = 0;
  unsigned bits_left_ = 0;
  const uint8_t* next_;
  const uint8_t* end_;
  size_t overread_bytes_ = 0;
};

class MsbWordBitReader {
 public:
  // After any refill at least this many bits are available.
  static constexpr unsigned kMinBitsAfterRefill = 32;

  MsbWordBitReader(const uint8_t* begin, const uint8_t* end)
      : next_(begin), end_(end) {}

  FBME_ALWAYS_INLINE bool CanRefillFast() const { return end_ - next_ >= 4; }

  // Adds two 16-bit words (32 bits) when 32 or fewer bits are buffered.
  // A little-endian 32-bit load gives (w1 << 16) | w0; the stream order
  // wants w0 first, so the halves are swapped with one rotate.
  FBME_ALWAYS_INLINE void RefillFast() {
    if (bits_left_ <= 32) {
      const uint32_t x = Load32Le(next_);
      const uint32_t words = (x << 16) | (x >> 16);
      bit_buffer_ |= static_cast<uint64_t>(words) << (32 - bits_left_);
      bits_left_ += 32;
      next_ += 4;
    }
  }

  FBME_NOINLINE void RefillSafe() {
    while (bits_left_ <= 48) {
      uint64_t word = 0;
      if (end_ - next_ >= 2) {
        word = Load16Le(next_);
        next_ += 2;
      } else {
        // A lone trailing byte cannot form a word; LZX streams are always
        // word aligned, so treat it as padding.
        next_ = end_;
        ++overread_words_;
      }
      bit_buffer_ |= word << (48 - bits_left_);
      bits_left_ += 16;
    }
  }

  FBME_ALWAYS_INLINE void Refill() {
    if (FBME_LIKELY(CanRefillFast())) {
      RefillFast();
    } else {
      RefillSafe();
    }
  }

  // The next `n` bits (1 <= n <= 32), without consuming them.
  FBME_ALWAYS_INLINE uint32_t Peek(unsigned n) const {
    return static_cast<uint32_t>(bit_buffer_ >> (64 - n));
  }

  FBME_ALWAYS_INLINE void Consume(unsigned n) {
    bit_buffer_ <<= n;
    bits_left_ -= n;
  }

  FBME_ALWAYS_INLINE uint32_t Read(unsigned n) {
    const uint32_t v = Peek(n);
    Consume(n);
    return v;
  }

  // The whole buffer, most significant bit first.
  FBME_ALWAYS_INLINE uint64_t bits() const { return bit_buffer_; }
  FBME_ALWAYS_INLINE unsigned bits_left() const { return bits_left_; }

  // Drops bits up to the next 16-bit word boundary (LZX uncompressed
  // blocks start on one).
  void AlignToWord() { Consume(bits_left_ & 15); }

  // Input position of the next unconsumed word. Call after AlignToWord().
  const uint8_t* BytePosition() const {
    const size_t buffered = bits_left_ >> 4;
    const size_t real =
        buffered > overread_words_ ? buffered - overread_words_ : 0;
    return next_ - 2 * real;
  }

  void Seek(const uint8_t* position) {
    next_ = position;
    bit_buffer_ = 0;
    bits_left_ = 0;
    overread_words_ = 0;
  }

  bool IsOverrun() const { return overread_words_ * 16 > bits_left_; }

 private:
  uint64_t bit_buffer_ = 0;
  unsigned bits_left_ = 0;
  const uint8_t* next_;
  const uint8_t* end_;
  size_t overread_words_ = 0;
};

}  // namespace fbme::internal

#endif  // FBME_SRC_CORE_BIT_READER_H_
