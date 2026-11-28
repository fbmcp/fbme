// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// The LZX decoder against the test encoder: every window size and block
// type, frame alignment, repeat and far offsets, window wrap-around, E8
// translation, and broken input.

#include "src/codecs/lzx.h"

#include <memory>
#include <random>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "tests/lzx_writer.h"

namespace fbme::internal {
namespace {

using testing::LzxBlock;
using testing::LzxWriter;
using testing::LzxWriterOptions;

constexpr size_t kFrame = LzxDecoder::kFrameSize;

std::string Text(size_t n, uint32_t seed) {
  static constexpr const char* kWords[] = {"driver ", "net ",  "sys ",   "x64 ",
                                           "the ",    "file ", "cab ",   "LZX ",
                                           "window ", "\n",    "frame ", "E8 "};
  std::mt19937 rng(seed);
  std::string s;
  while (s.size() < n) s += kWords[rng() % 12];
  s.resize(n);
  return s;
}

std::string Noise(size_t n, uint32_t seed) {
  std::mt19937 rng(seed);
  std::string s(n, '\0');
  for (char& c : s) c = static_cast<char>(rng());
  return s;
}

// Looks like x86 code: many CALLs (0xE8) with targets near and far.
std::string Calls(size_t n, uint32_t seed) {
  std::mt19937 rng(seed);
  std::string s;
  while (s.size() < n) {
    if (rng() % 3 == 0) {
      s.push_back(static_cast<char>(0xE8));
      const int32_t target = static_cast<int32_t>(rng() % 200000) - 100000;
      for (int k = 0; k < 4; ++k) {
        s.push_back(
            static_cast<char>(static_cast<uint32_t>(target) >> (8 * k)));
      }
    } else {
      s += "\x55\x48\x89\xE5";
    }
  }
  s.resize(n);
  return s;
}

struct Decoded {
  Status status;
  std::string data;
  bool frames_aligned = true;  // Each frame ended where the encoder cut.
};

Decoded Decode(const std::vector<std::vector<uint8_t>>& frames,
               unsigned window_bits, size_t total) {
  std::vector<uint8_t> in;
  std::vector<size_t> ends;
  for (const auto& f : frames) {
    in.insert(in.end(), f.begin(), f.end());
    ends.push_back(in.size());
  }
  auto window =
      std::make_unique<uint8_t[]>(LzxDecoder::WindowBytes(window_bits));
  auto decoder = std::make_unique<LzxDecoder>();
  Decoded d;
  d.status = decoder->Init(
      window_bits, {window.get(), LzxDecoder::WindowBytes(window_bits)});
  if (!d.status.ok()) return d;
  d.data.resize(total);
  size_t pos = 0;
  for (size_t k = 0; k * kFrame < total; ++k) {
    const size_t size = std::min(kFrame, total - k * kFrame);
    d.status = decoder->DecodeFrame(
        in, pos, size, reinterpret_cast<uint8_t*>(d.data.data()) + k * kFrame);
    if (!d.status.ok()) return d;
    if (k < ends.size() && pos != ends[k]) d.frames_aligned = false;
  }
  return d;
}

void RoundTrip(const std::string& data, const LzxWriterOptions& o) {
  const auto frames = LzxWriter::Encode(data, o);
  ASSERT_EQ(frames.size(), (data.size() + kFrame - 1) / kFrame);
  const Decoded d = Decode(frames, o.window_bits, data.size());
  ASSERT_TRUE(d.status.ok()) << StatusCodeName(d.status.code());
  EXPECT_TRUE(d.frames_aligned);
  ASSERT_EQ(d.data.size(), data.size());
  EXPECT_TRUE(d.data == data)
      << "first difference at "
      << std::mismatch(d.data.begin(), d.data.end(), data.begin()).first -
             d.data.begin();
}

TEST(LzxTest, EveryWindowSizeAndBlockType) {
  const std::string data = Text(300000, 1) + Noise(20000, 2) + Text(90000, 3);
  for (unsigned bits = 15; bits <= 21; ++bits) {
    for (const LzxBlock kind :
         {LzxBlock::kVerbatim, LzxBlock::kAligned, LzxBlock::kUncompressed}) {
      SCOPED_TRACE(::testing::Message()
                   << "window " << bits << " block " << static_cast<int>(kind));
      LzxWriterOptions o;
      o.window_bits = bits;
      o.blocks = {kind};
      RoundTrip(data, o);
    }
  }
}

TEST(LzxTest, MixedBlocksWithOddSizesSpanFrames) {
  const std::string data = Text(200000, 4) + Noise(5001, 5) + Text(100001, 6);
  LzxWriterOptions o;
  o.window_bits = 16;
  o.blocks = {LzxBlock::kVerbatim, LzxBlock::kUncompressed, LzxBlock::kAligned,
              LzxBlock::kUncompressed};
  for (const size_t block : {size_t{777}, size_t{32767}, size_t{32768},
                             size_t{33333}, size_t{100001}}) {
    SCOPED_TRACE(block);
    o.block_size = block;
    RoundTrip(data, o);
  }
}

TEST(LzxTest, FarOffsetsAndWindowWrap) {
  // A block of noise repeated 1.5 MB later: offsets need 17 extra bits.
  const std::string noise = Noise(40000, 7);
  const std::string data = noise + Text(1500000, 8) + noise;
  LzxWriterOptions o;
  o.window_bits = 21;
  o.blocks = {LzxBlock::kAligned, LzxBlock::kVerbatim};
  o.block_size = 200000;
  RoundTrip(data, o);
  // A 32 KB window over 400 KB: the window wraps many times.
  o.window_bits = 15;
  RoundTrip(Text(400000, 9), o);
}

TEST(LzxTest, E8Translation) {
  const std::string data = Calls(200000, 10) + Text(50000, 11);
  for (const LzxBlock kind :
       {LzxBlock::kVerbatim, LzxBlock::kAligned, LzxBlock::kUncompressed}) {
    LzxWriterOptions o;
    o.window_bits = 17;
    o.blocks = {kind};
    o.e8_size = 12000000;
    RoundTrip(data, o);
  }
  // A last frame of 10 bytes or less is never translated.
  LzxWriterOptions o;
  o.e8_size = 1000;
  RoundTrip(Calls(kFrame + 9, 12), o);
}

TEST(LzxTest, TinyAndExactFrameSizes) {
  LzxWriterOptions o;
  for (const size_t n : {size_t{1}, size_t{2}, size_t{100}, kFrame - 1, kFrame,
                         kFrame + 1, 3 * kFrame}) {
    SCOPED_TRACE(n);
    RoundTrip(Text(n, 13), o);
  }
}

TEST(LzxTest, BrokenInputFailsCleanly) {
  const std::string data = Text(150000, 14) + Calls(30000, 15);
  LzxWriterOptions o;
  o.blocks = {LzxBlock::kAligned, LzxBlock::kUncompressed, LzxBlock::kVerbatim};
  o.block_size = 40000;
  o.e8_size = 5000000;
  const auto frames = LzxWriter::Encode(data, o);
  std::mt19937 rng(16);
  int failures = 0;
  for (int trial = 0; trial < 3000; ++trial) {
    auto broken = frames;
    auto& f = broken[rng() % broken.size()];
    if (f.empty()) continue;
    if (trial % 3 == 0) {
      f.resize(rng() % f.size());  // Truncated.
    } else {
      f[rng() % f.size()] ^= static_cast<uint8_t>(1u << (rng() % 8));
    }
    const Decoded d = Decode(broken, o.window_bits, data.size());
    failures += d.status.ok() ? 0 : 1;
  }
  // Most damage is detected; the rest must still not crash (ASan checks).
  EXPECT_GT(failures, 1000);
}

// A tree whose lengths are all zero has no codes. Decoding with it must
// fail at once, not follow its empty entries as links into a second-level
// table (found by fbme_lzx_fuzzer).
TEST(LzxTest, EmptyTreeFailsCleanly) {
  auto tree = std::make_unique<LzxHuffman<8, 20>>();
  const uint8_t lengths[20] = {};
  ASSERT_TRUE(tree->Build(lengths).ok());
  const uint8_t ones[8] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  MsbWordBitReader bits(ones, ones + sizeof(ones));
  bits.Refill();
  EXPECT_EQ(tree->Decode(bits), 20u);

  // The same through the decoder: no E8 header, a verbatim block of 32 KB,
  // and a pre-tree of twenty zero lengths.
  std::vector<uint8_t> in(64, 0);
  in[0] = 0x08;
  in[1] = 0x10;
  auto window = std::make_unique<uint8_t[]>(LzxDecoder::WindowBytes(15));
  auto decoder = std::make_unique<LzxDecoder>();
  ASSERT_TRUE(
      decoder->Init(15, {window.get(), LzxDecoder::WindowBytes(15)}).ok());
  std::vector<uint8_t> out(kFrame);
  size_t pos = 0;
  EXPECT_EQ(decoder->DecodeFrame(in, pos, kFrame, out.data()).code(),
            StatusCode::kCorruptData);
}

TEST(LzxTest, RejectsBadWindowSizes) {
  LzxDecoder decoder;
  uint8_t window[64];
  EXPECT_EQ(decoder.Init(14, window).code(), StatusCode::kUnsupported);
  EXPECT_EQ(decoder.Init(22, window).code(), StatusCode::kUnsupported);
  EXPECT_EQ(decoder.Init(15, window).code(), StatusCode::kInvalidArgument);
}

}  // namespace
}  // namespace fbme::internal
