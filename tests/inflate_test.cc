// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Our inflater against libdeflate (differential) and against streams from
// the test encoder (Deflate64).

#include "src/codecs/inflate.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "libdeflate.h"
#include "tests/deflate_writer.h"

namespace fbme::internal {
namespace {

using testing::DeflateBlock;
using testing::DeflateWriter;
using testing::DeflateWriterOptions;

std::string RandomBytes(size_t n, uint32_t seed) {
  std::mt19937 rng(seed);
  std::string s(n, '\0');
  for (char& c : s) c = static_cast<char>(rng());
  return s;
}

// Text-like data: words from a small vocabulary, so there are many matches
// at many distances.
std::string TextLike(size_t n, uint32_t seed) {
  static const char* const kWords[] = {
      "driver ", "system ", "x64 ",       "file ", "net ",
      "\n",      "0x1F ",   "setup.inf ", "the ",  "a "};
  std::mt19937 rng(seed);
  std::string s;
  while (s.size() < n) s += kWords[rng() % 10];
  s.resize(n);
  return s;
}

std::vector<uint8_t> LibdeflateCompress(const std::string& data, int level) {
  libdeflate_compressor* c = libdeflate_alloc_compressor(level);
  std::vector<uint8_t> out(libdeflate_deflate_compress_bound(c, data.size()));
  out.resize(libdeflate_deflate_compress(c, data.data(), data.size(),
                                         out.data(), out.size()));
  libdeflate_free_compressor(c);
  return out;
}

Status Whole(InflateFormat format, const std::vector<uint8_t>& in,
             std::string& out, size_t out_size) {
  auto inflater = std::make_unique<Inflater>();
  out.assign(out_size, '\0');
  return inflater->DecodeWhole(
      format, in, {reinterpret_cast<uint8_t*>(out.data()), out.size()});
}

// Feeds `in` in pieces of random size (1..max_piece) and collects the
// output, which arrives in pieces of about `chunk` bytes.
struct StreamState {
  const std::vector<uint8_t>* in;
  size_t pos = 0;
  size_t max_piece;
  std::mt19937 rng;
  std::vector<uint8_t> piece;
  std::string out;
  size_t stop_after = SIZE_MAX;
};

Status Stream(InflateFormat format, const std::vector<uint8_t>& in,
              std::string& out, size_t chunk, size_t max_piece, uint32_t seed) {
  StreamState st{&in, 0, max_piece, std::mt19937(seed), {}, {}};
  auto pull = [](void* ctx) -> std::span<const uint8_t> {
    auto& s = *static_cast<StreamState*>(ctx);
    if (s.pos >= s.in->size()) return {};
    const size_t n =
        std::min<size_t>(s.in->size() - s.pos, 1 + s.rng() % s.max_piece);
    // Copy into a reused buffer: the decoder must not rely on old pieces.
    s.piece.assign(s.in->begin() + static_cast<ptrdiff_t>(s.pos),
                   s.in->begin() + static_cast<ptrdiff_t>(s.pos + n));
    s.pos += n;
    return s.piece;
  };
  auto push = [](void* ctx, std::span<const uint8_t> data) {
    auto& s = *static_cast<StreamState*>(ctx);
    s.out.append(reinterpret_cast<const char*>(data.data()), data.size());
    return s.out.size() < s.stop_after;
  };
  auto inflater = std::make_unique<Inflater>();
  std::vector<uint8_t> buffer(Inflater::StreamBufferSize(chunk));
  const Status s =
      inflater->DecodeStream(format, pull, push, &st, buffer, chunk);
  out = std::move(st.out);
  return s;
}

TEST(InflateTest, MatchesLibdeflateOnAllLevels) {
  const std::vector<std::string> inputs = {
      "",
      "a",
      std::string(100000, 'z'),
      RandomBytes(70000, 1),
      TextLike(300000, 2),
      TextLike(5000, 3) + RandomBytes(5000, 4) + TextLike(5000, 5),
  };
  for (const std::string& data : inputs) {
    for (int level = 0; level <= 12; ++level) {
      const std::vector<uint8_t> z = LibdeflateCompress(data, level);
      std::string out;
      ASSERT_EQ(Whole(InflateFormat::kDeflate, z, out, data.size()),
                Status::Ok())
          << "size " << data.size() << " level " << level;
      EXPECT_EQ(out, data);
    }
  }
}

TEST(InflateTest, StreamingMatchesForAnyPieceAndChunkSize) {
  const std::string data = TextLike(400000, 7) + RandomBytes(100000, 8);
  const std::vector<uint8_t> z = LibdeflateCompress(data, 6);
  for (size_t chunk : {size_t{1}, size_t{100}, size_t{4096}, size_t{1 << 20}}) {
    for (size_t piece : {size_t{1}, size_t{7}, size_t{33}, size_t{65536}}) {
      std::string out;
      ASSERT_EQ(Stream(InflateFormat::kDeflate, z, out, chunk, piece, 9),
                Status::Ok())
          << chunk << " " << piece;
      EXPECT_EQ(out, data) << chunk << " " << piece;
    }
  }
}

TEST(InflateTest, WrongOutputSizeIsDirectoryMismatch) {
  const std::string data = TextLike(10000, 11);
  const std::vector<uint8_t> z = LibdeflateCompress(data, 6);
  std::string out;
  EXPECT_EQ(Whole(InflateFormat::kDeflate, z, out, data.size() - 1).code(),
            StatusCode::kDirectoryMismatch);
  EXPECT_EQ(Whole(InflateFormat::kDeflate, z, out, data.size() + 1).code(),
            StatusCode::kDirectoryMismatch);
}

TEST(InflateTest, EveryTruncationFails) {
  const std::string data = TextLike(3000, 12) + RandomBytes(300, 13);
  for (int level : {0, 1, 6}) {
    const std::vector<uint8_t> z = LibdeflateCompress(data, level);
    for (size_t cut = 0; cut < z.size(); ++cut) {
      const std::vector<uint8_t> part(z.begin(),
                                      z.begin() + static_cast<ptrdiff_t>(cut));
      std::string out;
      EXPECT_FALSE(Whole(InflateFormat::kDeflate, part, out, data.size()).ok())
          << "level " << level << " cut " << cut;
      EXPECT_FALSE(Stream(InflateFormat::kDeflate, part, out, 512, 16, 1).ok())
          << "level " << level << " cut " << cut;
    }
  }
}

TEST(InflateTest, TrailingBytesAreIgnoredAndCounted) {
  const std::string data = TextLike(5000, 14);
  std::vector<uint8_t> z = LibdeflateCompress(data, 6);
  const size_t size = z.size();
  z.insert(z.end(), {0xAA, 0xBB, 0xCC});
  auto inflater = std::make_unique<Inflater>();
  std::string out(data.size(), '\0');
  ASSERT_TRUE(
      inflater
          ->DecodeWhole(InflateFormat::kDeflate, z,
                        {reinterpret_cast<uint8_t*>(out.data()), out.size()})
          .ok());
  EXPECT_EQ(out, data);
  EXPECT_EQ(inflater->input_consumed(), size);
}

TEST(InflateTest, PushReturningFalseCancels) {
  const std::string data = TextLike(500000, 15);
  const std::vector<uint8_t> z = LibdeflateCompress(data, 6);
  StreamState st{&z, 0, 4096, std::mt19937(1), {}, {}, 1};
  auto pull = [](void* ctx) -> std::span<const uint8_t> {
    auto& s = *static_cast<StreamState*>(ctx);
    const size_t n = std::min<size_t>(s.in->size() - s.pos, s.max_piece);
    std::span<const uint8_t> piece(s.in->data() + s.pos, n);
    s.pos += n;
    return piece;
  };
  auto push = [](void* ctx, std::span<const uint8_t> data) {
    auto& s = *static_cast<StreamState*>(ctx);
    s.out.append(reinterpret_cast<const char*>(data.data()), data.size());
    return s.out.size() < s.stop_after;
  };
  auto inflater = std::make_unique<Inflater>();
  std::vector<uint8_t> buffer(Inflater::StreamBufferSize(1024));
  EXPECT_EQ(
      inflater
          ->DecodeStream(InflateFormat::kDeflate, pull, push, &st, buffer, 1024)
          .code(),
      StatusCode::kCancelled);
  EXPECT_LT(st.pos, z.size());
}

// Differential fuzzing: random corruptions of valid streams must give the
// same verdict and the same bytes as libdeflate.
TEST(InflateTest, CorruptStreamsAgreeWithLibdeflate) {
  libdeflate_decompressor* d = libdeflate_alloc_decompressor();
  auto inflater = std::make_unique<Inflater>();
  std::mt19937 rng(42);
  const std::string data = TextLike(4000, 16) + RandomBytes(500, 17);
  int agreed_ok = 0;
  for (int level : {1, 6, 12}) {
    const std::vector<uint8_t> z = LibdeflateCompress(data, level);
    for (int iter = 0; iter < 4000; ++iter) {
      std::vector<uint8_t> m = z;
      const int flips = 1 + static_cast<int>(rng() % 4);
      for (int f = 0; f < flips; ++f) {
        m[rng() % m.size()] ^= static_cast<uint8_t>(1u << (rng() % 8));
      }
      // Ask for the original size, or a size near it.
      const size_t out_size = data.size() + (rng() % 3) - 1;
      std::vector<uint8_t> a(out_size + 1);
      std::vector<uint8_t> b(out_size + 1);
      const libdeflate_result lr = libdeflate_deflate_decompress(
          d, m.data(), m.size(), a.data(), out_size, nullptr);
      const Status ours = inflater->DecodeWhole(InflateFormat::kDeflate, m,
                                                {b.data(), out_size});
      ASSERT_EQ(lr == LIBDEFLATE_SUCCESS, ours.ok())
          << "level " << level << " iter " << iter << " ours "
          << StatusCodeName(ours.code()) << " libdeflate " << lr;
      if (ours.ok()) {
        ++agreed_ok;
        ASSERT_EQ(std::memcmp(a.data(), b.data(), out_size), 0);
      }
    }
  }
  libdeflate_free_decompressor(d);
  RecordProperty("agreed_ok", agreed_ok);
}

TEST(InflateTest, OwnEncoderRoundTripsAsDeflate) {
  // The test encoder must itself be right: libdeflate checks its output.
  libdeflate_decompressor* d = libdeflate_alloc_decompressor();
  const std::string data = TextLike(100000, 18) + std::string(3000, 'q');
  DeflateWriterOptions options;
  options.blocks = {DeflateBlock::kDynamic, DeflateBlock::kFixed,
                    DeflateBlock::kStored};
  options.tokens_per_block = 2000;
  const std::vector<uint8_t> z = DeflateWriter::Encode(data, options);
  std::string a(data.size(), '\0');
  ASSERT_EQ(libdeflate_deflate_decompress(d, z.data(), z.size(), a.data(),
                                          a.size(), nullptr),
            LIBDEFLATE_SUCCESS);
  EXPECT_EQ(a, data);
  std::string b;
  ASSERT_TRUE(Whole(InflateFormat::kDeflate, z, b, data.size()).ok());
  EXPECT_EQ(b, data);
  libdeflate_free_decompressor(d);
}

// Data with the Deflate64-only features: repeats 40 KB and 50 KB back
// (distance codes 30 and 31) and matches longer than 258 (code 285).
std::string Deflate64Data() {
  const std::string a = RandomBytes(40000, 21);
  const std::string b = RandomBytes(50000, 22);
  return a + a + a + b + b + std::string(70000, 'r') + TextLike(20000, 23);
}

TEST(InflateTest, Deflate64WholeAndStreaming) {
  const std::string data = Deflate64Data();
  for (DeflateBlock kind : {DeflateBlock::kFixed, DeflateBlock::kDynamic}) {
    DeflateWriterOptions options;
    options.deflate64 = true;
    options.blocks = {kind};
    // Without stored blocks the long repeats must shrink the data a lot.
    ASSERT_LT(DeflateWriter::Encode(data, options).size(), data.size() / 2);
    options.blocks = {kind, kind, DeflateBlock::kStored};
    options.tokens_per_block = 5000;
    const std::vector<uint8_t> z = DeflateWriter::Encode(data, options);
    std::string out;
    ASSERT_EQ(Whole(InflateFormat::kDeflate64, z, out, data.size()),
              Status::Ok());
    EXPECT_EQ(out, data);
    for (size_t chunk : {size_t{1000}, size_t{70000}}) {
      ASSERT_EQ(Stream(InflateFormat::kDeflate64, z, out, chunk, 999, 3),
                Status::Ok());
      EXPECT_EQ(out, data);
    }
    // The same stream read as plain Deflate goes wrong (code 285 differs).
    EXPECT_NE(Whole(InflateFormat::kDeflate, z, out, data.size()),
              Status::Ok());
  }
}

TEST(InflateTest, Deflate64TruncationsFail) {
  const std::string data = Deflate64Data().substr(0, 150000);
  DeflateWriterOptions options;
  options.deflate64 = true;
  const std::vector<uint8_t> z = DeflateWriter::Encode(data, options);
  for (size_t cut = 0; cut < z.size(); cut += 1 + cut / 50) {
    const std::vector<uint8_t> part(z.begin(),
                                    z.begin() + static_cast<ptrdiff_t>(cut));
    std::string out;
    EXPECT_FALSE(Whole(InflateFormat::kDeflate64, part, out, data.size()).ok())
        << cut;
  }
}

// Writes a Huffman code, which is sent most significant bit first.
void PutCode(testing::BitWriter& w, uint32_t code, unsigned len) {
  for (unsigned i = len; i > 0; --i) w.Put((code >> (i - 1)) & 1, 1);
}

// A fixed-code block: literal 'a', then litlen `symbol` (280..287) with
// distance 1, then end of block.
std::vector<uint8_t> FixedBlockWithLength(unsigned symbol) {
  testing::BitWriter w;
  w.Put(1, 1);                         // Final block.
  w.Put(1, 2);                         // Fixed codes.
  PutCode(w, 0x30 + 'a', 8);           // Literal 'a'.
  PutCode(w, 0xC0 + symbol - 280, 8);  // Length symbol.
  PutCode(w, 0, 5);                    // Distance code 0: distance 1.
  PutCode(w, 0, 7);                    // End of block.
  return w.Finish();
}

TEST(InflateTest, RejectsInvalidBlockTypeAndBadStoredLength) {
  std::string out;
  EXPECT_EQ(Whole(InflateFormat::kDeflate, {0x07}, out, 0).code(),
            StatusCode::kCorruptData);  // BTYPE 3.
  EXPECT_EQ(Whole(InflateFormat::kDeflate, {0x01, 0x01, 0x00, 0x00, 0x00, 'x'},
                  out, 1)
                .code(),
            StatusCode::kCorruptData);  // NLEN is not ~LEN.
  EXPECT_EQ(Whole(InflateFormat::kDeflate, {0x03, 0x00}, out, 0),
            Status::Ok());  // An empty fixed block.
}

TEST(InflateTest, Symbols286And287FollowLibdeflate) {
  libdeflate_decompressor* d = libdeflate_alloc_decompressor();
  for (unsigned symbol : {285u, 286u, 287u}) {
    const std::vector<uint8_t> z = FixedBlockWithLength(symbol);
    std::string expected(259, 'a');
    std::string lib(259, '\0');
    ASSERT_EQ(libdeflate_deflate_decompress(d, z.data(), z.size(), lib.data(),
                                            lib.size(), nullptr),
              LIBDEFLATE_SUCCESS);
    EXPECT_EQ(lib, expected);
    std::string out;
    EXPECT_EQ(Whole(InflateFormat::kDeflate, z, out, 259), Status::Ok());
    EXPECT_EQ(out, expected);
    // In Deflate64, 286 and 287 are invalid.
    if (symbol != 285) {
      EXPECT_EQ(Whole(InflateFormat::kDeflate64, z, out, 259).code(),
                StatusCode::kCorruptData);
    }
  }
  libdeflate_free_decompressor(d);
}

TEST(InflateTest, StreamRequiresBigEnoughBuffer) {
  auto inflater = std::make_unique<Inflater>();
  std::vector<uint8_t> buffer(100);
  EXPECT_EQ(inflater
                ->DecodeStream(
                    InflateFormat::kDeflate,
                    [](void*) -> std::span<const uint8_t> { return {}; },
                    [](void*, std::span<const uint8_t>) { return true; },
                    nullptr, buffer, 1024)
                .code(),
            StatusCode::kInvalidArgument);
}

}  // namespace
}  // namespace fbme::internal
