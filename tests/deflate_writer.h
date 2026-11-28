// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Test-only Deflate and Deflate64 encoder. No Deflate64 encoder ships with
// the build machines, so the tests make their own streams. It is simple
// (greedy LZ77, fixed or hand-made dynamic codes, stored blocks), but it
// reaches every Deflate64 feature: distances up to 65536 (codes 30, 31),
// lengths up to 65538 (code 285 with 16 extra bits), and subtables.

#ifndef FBME_TESTS_DEFLATE_WRITER_H_
#define FBME_TESTS_DEFLATE_WRITER_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fbme::testing {

class BitWriter {
 public:
  void Put(uint32_t bits, unsigned n) {
    acc_ |= static_cast<uint64_t>(bits) << count_;
    count_ += n;
    while (count_ >= 8) {
      out_.push_back(static_cast<uint8_t>(acc_));
      acc_ >>= 8;
      count_ -= 8;
    }
  }
  void AlignToByte() {
    if (count_ != 0) Put(0, 8 - count_);
  }
  void PutByte(uint8_t b) { out_.push_back(b); }  // Only when aligned.
  std::vector<uint8_t> Finish() {
    AlignToByte();
    return out_;
  }

 private:
  std::vector<uint8_t> out_;
  uint64_t acc_ = 0;
  unsigned count_ = 0;
};

enum class DeflateBlock : uint8_t { kStored, kFixed, kDynamic };

struct DeflateWriterOptions {
  bool deflate64 = false;
  // Block kinds, used in turn for consecutive blocks.
  std::vector<DeflateBlock> blocks = {DeflateBlock::kDynamic};
  size_t tokens_per_block = 1 << 30;
  // Bytes that come before `data`: matches may refer to them, but they are
  // not encoded (an MSZIP block's 32 KB of history).
  std::string dictionary;
};

class DeflateWriter {
 public:
  static std::vector<uint8_t> Encode(const std::string& input,
                                     const DeflateWriterOptions& options) {
    const bool d64 = options.deflate64;
    const std::string data = options.dictionary + input;
    const std::vector<Token> tokens =
        Lz77(data, d64 ? 65536 : 32768, d64 ? 65538 : 258,
             options.dictionary.size());
    BitWriter w;
    size_t t = 0;
    size_t byte_pos = options.dictionary.size();
    size_t block_index = 0;
    do {
      const size_t t_end =
          std::min(tokens.size(), t + options.tokens_per_block);
      const bool final = t_end == tokens.size();
      const DeflateBlock kind =
          options.blocks[block_index++ % options.blocks.size()];
      size_t bytes = 0;
      for (size_t i = t; i < t_end; ++i) {
        bytes += tokens[i].len == 0 ? 1 : tokens[i].len;
      }
      if (kind == DeflateBlock::kStored) {
        WriteStored(w, data, byte_pos, bytes, final);
      } else {
        WriteHuffman(w, tokens, t, t_end, kind, d64, final);
      }
      byte_pos += bytes;
      t = t_end;
    } while (t < tokens.size());
    return w.Finish();
  }

 private:
  struct Token {
    uint32_t len = 0;  // 0 for a literal.
    uint32_t dist = 0;
    uint8_t literal = 0;
  };

  // Tokens for data[start..]; earlier bytes only serve as history.
  static std::vector<Token> Lz77(const std::string& data, size_t window,
                                 size_t max_len, size_t start = 0) {
    std::vector<Token> out;
    const size_t n = data.size();
    std::vector<int64_t> head(1 << 16, -1);
    std::vector<int64_t> prev(n, -1);
    auto hash = [&](size_t i) {
      return (static_cast<uint8_t>(data[i]) * 506832829u ^
              static_cast<uint8_t>(data[i + 1]) * 2654435761u ^
              static_cast<uint8_t>(data[i + 2]) * 40503u) &
             0xFFFF;
    };
    auto insert = [&](size_t i) {
      if (i + 3 > n) return;
      const uint32_t h = hash(i);
      prev[i] = head[h];
      head[h] = static_cast<int64_t>(i);
    };
    for (size_t i = 0; i < start; ++i) insert(i);
    for (size_t i = start; i < n;) {
      size_t best_len = 0;
      size_t best_dist = 0;
      if (i + 3 <= n) {
        int64_t cand = head[hash(i)];
        for (int depth = 0; cand >= 0 && depth < 32; ++depth) {
          const size_t c = static_cast<size_t>(cand);
          if (i - c > window) break;
          const size_t max = std::min(max_len, n - i);
          size_t l = 0;
          while (l < max && data[c + l] == data[i + l]) ++l;
          if (l > best_len) {
            best_len = l;
            best_dist = i - c;
            if (l == max) break;
          }
          cand = prev[c];
        }
      }
      if (best_len >= 3) {
        out.push_back({static_cast<uint32_t>(best_len),
                       static_cast<uint32_t>(best_dist), 0});
        for (size_t k = 0; k < best_len; ++k) insert(i + k);
        i += best_len;
      } else {
        out.push_back({0, 0, static_cast<uint8_t>(data[i])});
        insert(i);
        ++i;
      }
    }
    return out;
  }

  static void WriteStored(BitWriter& w, const std::string& data, size_t pos,
                          size_t size, bool final) {
    do {
      const size_t n = std::min<size_t>(size, 65535);
      const bool last = final && n == size;
      w.Put(last ? 1 : 0, 1);
      w.Put(0, 2);
      w.AlignToByte();
      w.Put(static_cast<uint32_t>(n), 16);
      w.Put(static_cast<uint32_t>(~n & 0xFFFF), 16);
      for (size_t i = 0; i < n; ++i) {
        w.PutByte(static_cast<uint8_t>(data[pos + i]));
      }
      pos += n;
      size -= n;
    } while (size > 0);
  }

  // Codes from lengths (RFC 1951 3.2.2), bit-reversed for LSB-first output.
  static std::vector<uint32_t> Codes(const std::vector<uint8_t>& lens) {
    uint32_t count[16] = {};
    for (uint8_t l : lens) ++count[l];
    count[0] = 0;
    uint32_t next[16] = {};
    uint32_t code = 0;
    for (int bits = 1; bits < 16; ++bits) {
      code = (code + count[bits - 1]) << 1;
      next[bits] = code;
    }
    std::vector<uint32_t> out(lens.size());
    for (size_t s = 0; s < lens.size(); ++s) {
      if (lens[s] == 0) continue;
      const uint32_t c = next[lens[s]]++;
      uint32_t r = 0;
      for (int i = 0; i < lens[s]; ++i) {
        r |= ((c >> i) & 1) << (lens[s] - 1 - i);
      }
      out[s] = r;
    }
    return out;
  }

  static void WriteHuffman(BitWriter& w, const std::vector<Token>& tokens,
                           size_t begin, size_t end, DeflateBlock kind,
                           bool d64, bool final) {
    std::vector<uint8_t> litlen(288);
    std::vector<uint8_t> offset(32, 5);
    w.Put(final ? 1 : 0, 1);
    if (kind == DeflateBlock::kFixed) {
      w.Put(1, 2);
      for (int i = 0; i < 288; ++i) {
        litlen[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
      }
    } else {
      w.Put(2, 2);
      // A complete code with lengths 8, 13 and 14, so the decoder needs
      // subtables: 255 symbols of 8 bits, 31 of 13 bits and 2 of 14 bits.
      for (int i = 0; i < 288; ++i) litlen[i] = 8;
      for (int i = 224; i < 255; ++i) litlen[i] = 13;
      litlen[255] = 14;
      litlen[287] = 14;
      // Precode: symbols 5, 8, 13 and 14, each 2 bits.
      constexpr uint8_t kOrder[19] = {16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                      11, 4,  12, 3, 13, 2, 14, 1, 15};
      std::vector<uint8_t> pre(19);
      pre[5] = pre[8] = pre[13] = pre[14] = 2;
      w.Put(288 - 257, 5);
      w.Put(32 - 1, 5);
      w.Put(17 - 4, 4);
      for (int i = 0; i < 17; ++i) w.Put(pre[kOrder[i]], 3);
      const std::vector<uint32_t> pre_codes = Codes(pre);
      for (uint8_t l : litlen) w.Put(pre_codes[l], 2);
      for (uint8_t l : offset) w.Put(pre_codes[l], 2);
    }
    const std::vector<uint32_t> lc = Codes(litlen);
    const std::vector<uint32_t> oc = Codes(offset);
    for (size_t i = begin; i < end; ++i) {
      const Token& t = tokens[i];
      if (t.len == 0) {
        w.Put(lc[t.literal], litlen[t.literal]);
        continue;
      }
      uint32_t sym;
      uint32_t extra_bits;
      uint32_t extra;
      LengthCode(t.len, d64, sym, extra_bits, extra);
      w.Put(lc[sym], litlen[sym]);
      w.Put(extra, extra_bits);
      OffsetCode(t.dist, sym, extra_bits, extra);
      w.Put(oc[sym], offset[sym]);
      w.Put(extra, extra_bits);
    }
    w.Put(lc[256], litlen[256]);
  }

  static void LengthCode(uint32_t len, bool d64, uint32_t& sym,
                         uint32_t& extra_bits, uint32_t& extra) {
    static constexpr uint16_t kBase[28] = {
        3,  4,  5,  6,  7,  8,  9,  10, 11, 13,  15,  17,  19,  23,
        27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227};
    if (d64 && len > 258) {
      sym = 285;
      extra_bits = 16;
      extra = len - 3;
      return;
    }
    if (!d64 && len == 258) {
      sym = 285;
      extra_bits = 0;
      extra = 0;
      return;
    }
    int i = 27;
    while (len < kBase[i]) --i;
    sym = 257 + static_cast<uint32_t>(i);
    extra_bits = i < 8 ? 0 : static_cast<uint32_t>(i / 4 - 1);
    extra = len - kBase[i];
  }

  static void OffsetCode(uint32_t dist, uint32_t& sym, uint32_t& extra_bits,
                         uint32_t& extra) {
    static constexpr uint32_t kBase[32] = {
        1,    2,    3,    4,    5,    7,     9,     13,    17,    25,   33,
        49,   65,   97,   129,  193,  257,   385,   513,   769,   1025, 1537,
        2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577, 32769, 49153};
    int i = 31;
    while (dist < kBase[i]) --i;
    sym = static_cast<uint32_t>(i);
    extra_bits = i < 4 ? 0 : static_cast<uint32_t>(i / 2 - 1);
    extra = dist - kBase[i];
  }
};

}  // namespace fbme::testing

#endif  // FBME_TESTS_DEFLATE_WRITER_H_
