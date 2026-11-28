// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/core/bit_reader.h"

#include <cstdint>
#include <random>
#include <vector>

#include "gtest/gtest.h"

namespace fbme::internal {
namespace {

// Slow but obviously correct reference readers.
uint32_t ReferenceLsb(const std::vector<uint8_t>& data, size_t& bit,
                      unsigned n) {
  uint32_t v = 0;
  for (unsigned i = 0; i < n; ++i, ++bit) {
    const size_t byte = bit / 8;
    const uint32_t b = byte < data.size() ? (data[byte] >> (bit % 8)) & 1 : 0;
    v |= b << i;
  }
  return v;
}

uint32_t ReferenceMsbWord(const std::vector<uint8_t>& data, size_t& bit,
                          unsigned n) {
  uint32_t v = 0;
  for (unsigned i = 0; i < n; ++i, ++bit) {
    const size_t word = bit / 16;
    uint32_t w = 0;
    if (2 * word + 1 < data.size()) {
      w = data[2 * word] | (uint32_t{data[2 * word + 1]} << 8);
    }
    v = (v << 1) | ((w >> (15 - bit % 16)) & 1);
  }
  return v;
}

std::vector<uint8_t> RandomBytes(size_t n, uint32_t seed) {
  std::mt19937 rng(seed);
  std::vector<uint8_t> v(n);
  for (auto& b : v) b = static_cast<uint8_t>(rng());
  return v;
}

TEST(LsbBitReaderTest, MatchesReferenceThroughFastAndTailPaths) {
  for (uint32_t seed = 0; seed < 20; ++seed) {
    const auto data = RandomBytes(257 + seed * 13, seed);
    LsbBitReader reader(data.data(), data.data() + data.size());
    std::mt19937 rng(seed * 7 + 1);
    size_t ref_bit = 0;
    while (ref_bit + 32 <= data.size() * 8) {
      reader.Refill();
      ASSERT_GE(reader.bits_left(), LsbBitReader::kMinBitsAfterRefill);
      // Several reads per refill, as a decoder would do.
      unsigned budget = LsbBitReader::kMinBitsAfterRefill;
      while (budget > 0 && ref_bit + 32 <= data.size() * 8) {
        const unsigned n = 1 + rng() % std::min(budget, 25u);
        ASSERT_EQ(reader.Read(n), ReferenceLsb(data, ref_bit, n))
            << "seed " << seed << " bit " << ref_bit;
        budget -= n;
      }
    }
    EXPECT_FALSE(reader.IsOverrun());
  }
}

TEST(LsbBitReaderTest, DetectsOverrunOnlyWhenPastTheEnd) {
  const std::vector<uint8_t> data = {0xFF, 0x01};
  LsbBitReader reader(data.data(), data.data() + data.size());
  reader.Refill();
  EXPECT_EQ(reader.Read(9), 0x1FFu);
  reader.Read(7);
  EXPECT_FALSE(reader.IsOverrun());  // Exactly all 16 bits used.
  reader.Read(1);
  EXPECT_TRUE(reader.IsOverrun());
}

TEST(LsbBitReaderTest, BytePositionAfterAlign) {
  const auto data = RandomBytes(64, 3);
  LsbBitReader reader(data.data(), data.data() + data.size());
  reader.Refill();
  reader.Read(3);
  reader.AlignToByte();
  EXPECT_EQ(reader.BytePosition(), data.data() + 1);
  reader.Read(16);
  EXPECT_EQ(reader.BytePosition(), data.data() + 3);
  reader.Seek(data.data() + 10);
  reader.Refill();
  EXPECT_EQ(reader.Read(8), data[10]);
}

TEST(LsbBitReaderTest, BytePositionNearEnd) {
  const std::vector<uint8_t> data = {1, 2, 3};
  LsbBitReader reader(data.data(), data.data() + data.size());
  reader.Refill();  // Safe path: pads with zero bytes.
  reader.Read(8);
  EXPECT_EQ(reader.BytePosition(), data.data() + 1);
}

TEST(MsbWordBitReaderTest, MatchesReferenceThroughFastAndTailPaths) {
  for (uint32_t seed = 0; seed < 20; ++seed) {
    const auto data = RandomBytes(size_t{2} * (131 + seed * 7), seed + 100);
    MsbWordBitReader reader(data.data(), data.data() + data.size());
    std::mt19937 rng(seed * 11 + 5);
    size_t ref_bit = 0;
    while (ref_bit + 32 <= data.size() * 8) {
      reader.Refill();
      ASSERT_GE(reader.bits_left(), MsbWordBitReader::kMinBitsAfterRefill);
      unsigned budget = MsbWordBitReader::kMinBitsAfterRefill;
      while (budget > 0 && ref_bit + 32 <= data.size() * 8) {
        const unsigned n = 1 + rng() % std::min(budget, 17u);
        ASSERT_EQ(reader.Read(n), ReferenceMsbWord(data, ref_bit, n))
            << "seed " << seed << " bit " << ref_bit;
        budget -= n;
      }
    }
    EXPECT_FALSE(reader.IsOverrun());
  }
}

TEST(MsbWordBitReaderTest, AlignToWordAndPosition) {
  const auto data = RandomBytes(40, 9);
  MsbWordBitReader reader(data.data(), data.data() + data.size());
  reader.Refill();
  reader.Read(5);
  reader.AlignToWord();
  EXPECT_EQ(reader.BytePosition(), data.data() + 2);
  reader.Read(16);
  EXPECT_EQ(reader.BytePosition(), data.data() + 4);
}

TEST(MsbWordBitReaderTest, DetectsOverrun) {
  const std::vector<uint8_t> data = {0x34, 0x12};  // One word: 0x1234.
  MsbWordBitReader reader(data.data(), data.data() + data.size());
  reader.Refill();
  EXPECT_EQ(reader.Read(16), 0x1234u);
  EXPECT_FALSE(reader.IsOverrun());
  reader.Read(1);
  EXPECT_TRUE(reader.IsOverrun());
}

}  // namespace
}  // namespace fbme::internal
