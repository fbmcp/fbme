// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Test-only LZX encoder for CAB folders. No LZX encoder ships on macOS, so
// the tests make their own streams, like the Deflate64 test writer. It is
// simple (greedy LZ77, Huffman codes from symbol counts), but it reaches
// every part of the format the decoder must handle:
//   - verbatim, aligned-offset and uncompressed blocks, blocks that span
//     frames, and trees delta-coded against the previous block with every
//     pre-tree code (0-16, and the runs 17, 18 and 19);
//   - repeat offsets R0/R1/R2, matches of 2 to 257 bytes, far offsets with
//     17 extra bits, and matches that wrap around the window;
//   - E8 call translation, applied to the input the way the compressor
//     does it, so the decoder has to undo it.
// The output is cut into one piece per 32 KB frame, as CAB data blocks
// hold it.

#ifndef FBME_TESTS_LZX_WRITER_H_
#define FBME_TESTS_LZX_WRITER_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <queue>
#include <string>
#include <vector>

namespace fbme::testing {

enum class LzxBlock : uint8_t {
  kVerbatim = 1,
  kAligned = 2,
  kUncompressed = 3
};

struct LzxWriterOptions {
  unsigned window_bits = 16;
  // Block kinds, used in turn, and the output bytes per block.
  std::vector<LzxBlock> blocks = {LzxBlock::kVerbatim};
  size_t block_size = 50000;
  // Non-zero: write the E8 header with this translation size and
  // translate the input like the compressor does.
  int32_t e8_size = 0;
  int chain_depth = 32;
};

class LzxWriter {
 public:
  static constexpr size_t kFrame = 32768;

  // Returns the compressed bytes of each frame.
  static std::vector<std::vector<uint8_t>> Encode(
      std::string data, const LzxWriterOptions& options) {
    LzxWriter w(options);
    if (options.e8_size != 0) TranslateE8(data, options.e8_size);
    w.Run(data);
    return std::move(w.frames_);
  }

  // The compressor's E8 step: relative CALL targets become absolute.
  static void TranslateE8(std::string& data, int32_t file_size) {
    for (size_t frame = 0; frame * kFrame < data.size() && frame < 32768;
         ++frame) {
      const size_t begin = frame * kFrame;
      const size_t size = std::min(kFrame, data.size() - begin);
      if (size <= 10) break;
      for (size_t i = 0; i < size - 10;) {
        if (static_cast<uint8_t>(data[begin + i]) != 0xE8) {
          ++i;
          continue;
        }
        const auto cur = static_cast<int32_t>(begin + i);
        int32_t rel;
        std::memcpy(&rel, data.data() + begin + i + 1, 4);
        if (rel >= -cur && rel < file_size) {
          const int32_t abs =
              rel < file_size - cur ? rel + cur : rel - file_size;
          std::memcpy(data.data() + begin + i + 1, &abs, 4);
        }
        i += 5;
      }
    }
  }

 private:
  struct Token {
    uint32_t length = 0;  // 0: literal.
    uint32_t offset = 0;
    uint8_t literal = 0;
  };

  explicit LzxWriter(const LzxWriterOptions& o) : options_(o) {
    static constexpr unsigned kSlots[7] = {30, 32, 34, 36, 38, 42, 50};
    slots_ = kSlots[o.window_bits - 15];
    main_symbols_ = 256 + slots_ * 8;
    window_ = size_t{1} << o.window_bits;
    unsigned j = 0;
    for (unsigned i = 0; i < 51; i += 2) {
      extra_[i] = j;
      if (i + 1 < 51) extra_[i + 1] = j;
      if (i != 0 && j < 17) ++j;
    }
    uint32_t base = 0;
    for (unsigned i = 0; i < 51; ++i) {
      base_[i] = base;
      base += uint32_t{1} << extra_[i];
    }
    main_prev_.assign(main_symbols_, 0);
    length_prev_.assign(249, 0);
  }

  // --- Bits: 16-bit little-endian words, most significant bit first. ---
  void Put(uint32_t value, unsigned n) {
    for (unsigned i = n; i-- > 0;) {
      acc_ = static_cast<uint16_t>((acc_ << 1) | ((value >> i) & 1));
      if (++acc_bits_ == 16) FlushWord();
    }
  }
  void FlushWord() {
    out_.push_back(static_cast<uint8_t>(acc_));
    out_.push_back(static_cast<uint8_t>(acc_ >> 8));
    acc_ = 0;
    acc_bits_ = 0;
  }
  void AlignWord() {
    if (acc_bits_ != 0) Put(0, 16 - acc_bits_);
  }
  void CutFrame() {
    frames_.push_back(out_);
    out_.clear();
  }

  // --- Huffman code lengths, at most `limit` bits, always complete. ---
  static std::vector<uint8_t> Lengths(std::vector<uint64_t> freq,
                                      unsigned limit) {
    const size_t n = freq.size();
    size_t used = 0;
    for (uint64_t f : freq) used += f != 0;
    if (used == 0) return std::vector<uint8_t>(n, 0);
    // A complete code needs two symbols.
    for (size_t i = 0; used < 2 && i < n; ++i) {
      if (freq[i] == 0) freq[i] = 1, ++used;
    }
    for (;;) {
      std::vector<uint8_t> len(n, 0);
      struct Node {
        uint64_t f;
        int left, right;
      };
      std::vector<Node> nodes;
      using Item = std::pair<uint64_t, int>;
      std::priority_queue<Item, std::vector<Item>, std::greater<>> q;
      for (size_t i = 0; i < n; ++i) {
        if (freq[i] == 0) continue;
        nodes.push_back({freq[i], -1, static_cast<int>(i)});
        q.push({freq[i], static_cast<int>(nodes.size() - 1)});
      }
      while (q.size() > 1) {
        const Item a = q.top();
        q.pop();
        const Item b = q.top();
        q.pop();
        nodes.push_back({a.first + b.first, a.second, b.second});
        q.push({a.first + b.first, static_cast<int>(nodes.size() - 1)});
      }
      unsigned max = 0;
      std::vector<std::pair<int, unsigned>> stack = {{q.top().second, 0}};
      while (!stack.empty()) {
        auto [node, depth] = stack.back();
        stack.pop_back();
        if (nodes[node].left < 0) {
          len[nodes[node].right] = static_cast<uint8_t>(depth);
          max = std::max(max, depth);
        } else {
          stack.push_back({nodes[node].left, depth + 1});
          stack.push_back({nodes[node].right, depth + 1});
        }
      }
      if (max <= limit) return len;
      for (uint64_t& f : freq) {
        if (f != 0) f = f / 2 + 1;
      }
    }
  }

  static std::vector<uint32_t> Codes(const std::vector<uint8_t>& len) {
    uint32_t count[17] = {};
    for (uint8_t l : len) ++count[l];
    count[0] = 0;
    uint32_t next[17] = {};
    uint32_t code = 0;
    for (int b = 1; b <= 16; ++b) {
      code = (code + count[b - 1]) << 1;
      next[b] = code;
    }
    std::vector<uint32_t> out(len.size());
    for (size_t s = 0; s < len.size(); ++s) {
      if (len[s] != 0) out[s] = next[len[s]]++;
    }
    return out;
  }

  // Writes new lengths for [first, last) of `prev` through a pre-tree.
  void WriteLengths(std::vector<uint8_t>& prev, const std::vector<uint8_t>& now,
                    size_t first, size_t last) {
    struct Code {
      uint32_t sym, extra, extra_bits, sym2;
    };
    std::vector<Code> codes;
    for (size_t x = first; x < last;) {
      size_t run = 1;
      while (x + run < last && now[x + run] == now[x]) ++run;
      if (now[x] == 0 && run >= 20) {
        const size_t r = std::min<size_t>(run, 51);
        codes.push_back({18, static_cast<uint32_t>(r - 20), 5, 0});
        x += r;
      } else if (now[x] == 0 && run >= 4) {
        const size_t r = std::min<size_t>(run, 19);
        codes.push_back({17, static_cast<uint32_t>(r - 4), 4, 0});
        x += r;
      } else if (run >= 4) {
        const size_t r = std::min<size_t>(run, 5);
        const uint32_t z = (prev[x] + 17 - now[x]) % 17;
        codes.push_back({19, static_cast<uint32_t>(r - 4), 1, z});
        x += r;
      } else {
        codes.push_back({(prev[x] + 17u - now[x]) % 17, 0, 0, 0});
        ++x;
      }
    }
    std::vector<uint64_t> freq(20, 0);
    for (const Code& c : codes) {
      ++freq[c.sym];
      if (c.sym == 19) ++freq[c.sym2];
    }
    const std::vector<uint8_t> pre = Lengths(freq, 15);
    const std::vector<uint32_t> pc = Codes(pre);
    for (uint8_t l : pre) Put(l, 4);
    for (const Code& c : codes) {
      Put(pc[c.sym], pre[c.sym]);
      Put(c.extra, c.extra_bits);
      if (c.sym == 19) Put(pc[c.sym2], pre[c.sym2]);
    }
    for (size_t x = first; x < last; ++x) prev[x] = now[x];
  }

  // --- LZ77, one block at a time. ---
  void Insert(const std::string& d, size_t i) {
    if (i + 3 > d.size()) return;
    const uint32_t h = Hash(d, i);
    prev_pos_[i] = head_[h];
    head_[h] = static_cast<int64_t>(i);
  }
  static uint32_t Hash(const std::string& d, size_t i) {
    return (static_cast<uint8_t>(d[i]) * 506832829u ^
            static_cast<uint8_t>(d[i + 1]) * 2654435761u ^
            static_cast<uint8_t>(d[i + 2]) * 40503u) &
           0xFFFF;
  }

  std::vector<Token> Tokens(const std::string& d, size_t begin, size_t end) {
    std::vector<Token> out;
    uint32_t r[3] = {r_[0], r_[1], r_[2]};
    for (size_t i = begin; i < end;) {
      // A match never crosses the block or a frame boundary.
      const size_t frame_end = (i / kFrame + 1) * kFrame;
      const size_t max = std::min<size_t>({257, end - i, frame_end - i});
      size_t best_len = 0;
      uint32_t best_off = 0;
      // Repeat offsets first: cheap, and they reach length 2.
      for (uint32_t off : r) {
        if (off > i) continue;
        size_t l = 0;
        while (l < max && d[i - off + l] == d[i + l]) ++l;
        if (l >= 2 && l > best_len) best_len = l, best_off = off;
      }
      if (i + 3 <= d.size()) {
        int64_t c = head_[Hash(d, i)];
        for (int depth = 0; c >= 0 && depth < options_.chain_depth; ++depth) {
          const size_t cand = static_cast<size_t>(c);
          if (i - cand > window_ - 3) break;
          size_t l = 0;
          while (l < max && d[cand + l] == d[i + l]) ++l;
          if (l >= 3 && l > best_len + 1) {
            best_len = l;
            best_off = static_cast<uint32_t>(i - cand);
          }
          c = prev_pos_[cand];
        }
      }
      if (best_len >= 2) {
        // Track the repeat offsets the way the decoder will.
        if (best_off == r[1]) {
          std::swap(r[0], r[1]);
        } else if (best_off == r[2]) {
          std::swap(r[0], r[2]);
        } else if (best_off != r[0]) {
          r[2] = r[1];
          r[1] = r[0];
          r[0] = best_off;
        }
        out.push_back({static_cast<uint32_t>(best_len), best_off, 0});
        for (size_t k = 0; k < best_len; ++k) Insert(d, i + k);
        i += best_len;
      } else {
        out.push_back({0, 0, static_cast<uint8_t>(d[i])});
        Insert(d, i);
        ++i;
      }
    }
    return out;
  }

  // Main symbol, length footer and offset bits of one match; updates R.
  struct Coded {
    uint32_t main;
    int length_sym;  // -1: none.
    uint32_t verbatim;
    unsigned verbatim_bits;
    int aligned;  // -1: none.
  };
  Coded CodeMatch(const Token& t, uint32_t* r, bool aligned_block) {
    Coded c{};
    c.length_sym = -1;
    c.aligned = -1;
    const uint32_t len = t.length - 2;
    const uint32_t header = std::min<uint32_t>(len, 7);
    if (len >= 7) c.length_sym = static_cast<int>(len - 7);
    unsigned slot;
    if (t.offset == r[0]) {
      slot = 0;
    } else if (t.offset == r[1]) {
      slot = 1;
      std::swap(r[0], r[1]);
    } else if (t.offset == r[2]) {
      slot = 2;
      std::swap(r[0], r[2]);
    } else {
      const uint32_t formatted = t.offset + 2;
      slot = 50;
      while (base_[slot] > formatted) --slot;
      const uint32_t extra = formatted - base_[slot];
      const unsigned bits = extra_[slot];
      if (aligned_block && bits >= 3) {
        c.verbatim = extra >> 3;
        c.verbatim_bits = bits - 3;
        c.aligned = static_cast<int>(extra & 7);
      } else {
        c.verbatim = extra;
        c.verbatim_bits = bits;
      }
      r[2] = r[1];
      r[1] = r[0];
      r[0] = t.offset;
    }
    c.main = 256 + (slot << 3) + header;
    return c;
  }

  void Run(const std::string& d) {
    head_.assign(1 << 16, -1);
    prev_pos_.assign(d.size(), -1);
    // E8 header.
    Put(options_.e8_size != 0 ? 1 : 0, 1);
    if (options_.e8_size != 0) {
      Put(static_cast<uint32_t>(options_.e8_size) >> 16, 16);
      Put(static_cast<uint32_t>(options_.e8_size) & 0xFFFF, 16);
    }
    size_t pos = 0;
    size_t block_index = 0;
    bool pending_pad = false;
    while (pos < d.size()) {
      const LzxBlock kind =
          options_.blocks[block_index++ % options_.blocks.size()];
      const size_t end = std::min(d.size(), pos + options_.block_size);
      if (pending_pad) {
        out_.push_back(0);
        pending_pad = false;
      }
      Put(static_cast<uint32_t>(kind), 3);
      const auto size = static_cast<uint32_t>(end - pos);
      Put(size >> 8, 16);
      Put(size & 0xFF, 8);
      if (kind == LzxBlock::kUncompressed) {
        // Skip to the next 16-bit boundary, 16 bits if already on one.
        if (acc_bits_ == 0) {
          Put(0, 16);
        } else {
          AlignWord();
        }
        for (uint32_t v : r_) {
          for (int k = 0; k < 4; ++k) {
            out_.push_back(static_cast<uint8_t>(v >> (8 * k)));
          }
        }
        for (size_t i = pos; i < end; ++i) {
          out_.push_back(static_cast<uint8_t>(d[i]));
          Insert(d, i);
          if ((i + 1) % kFrame == 0 || i + 1 == d.size()) CutFrame();
        }
        pending_pad = (size & 1) != 0;
        pos = end;
        continue;
      }
      const bool aligned = kind == LzxBlock::kAligned;
      const std::vector<Token> tokens = Tokens(d, pos, end);
      uint32_t r[3] = {r_[0], r_[1], r_[2]};
      std::vector<Coded> coded;
      std::vector<uint64_t> main_freq(main_symbols_, 0), len_freq(249, 0),
          al_freq(8, 0);
      for (const Token& t : tokens) {
        if (t.length == 0) {
          ++main_freq[t.literal];
          coded.push_back({t.literal, -1, 0, 0, -1});
          continue;
        }
        const Coded c = CodeMatch(t, r, aligned);
        ++main_freq[c.main];
        if (c.length_sym >= 0) ++len_freq[c.length_sym];
        if (c.aligned >= 0) ++al_freq[c.aligned];
        coded.push_back(c);
      }
      std::vector<uint8_t> al_len;
      if (aligned) {
        al_len = Lengths(al_freq, 7);
        for (uint8_t l : al_len) Put(l, 3);
      }
      const std::vector<uint8_t> main_len = Lengths(main_freq, 16);
      std::vector<uint8_t> len_len = Lengths(len_freq, 16);
      WriteLengths(main_prev_, main_len, 0, 256);
      WriteLengths(main_prev_, main_len, 256, main_symbols_);
      WriteLengths(length_prev_, len_len, 0, 249);
      const std::vector<uint32_t> mc = Codes(main_len);
      const std::vector<uint32_t> lc = Codes(len_len);
      const std::vector<uint32_t> ac =
          aligned ? Codes(al_len) : std::vector<uint32_t>();
      size_t out_pos = pos;
      for (size_t k = 0; k < tokens.size(); ++k) {
        const Coded& c = coded[k];
        Put(mc[c.main], main_len[c.main]);
        if (tokens[k].length != 0) {
          if (c.length_sym >= 0) Put(lc[c.length_sym], len_len[c.length_sym]);
          Put(c.verbatim, c.verbatim_bits);
          if (c.aligned >= 0) Put(ac[c.aligned], al_len[c.aligned]);
        }
        out_pos += tokens[k].length == 0 ? 1 : tokens[k].length;
        if (out_pos % kFrame == 0 || out_pos == d.size()) {
          AlignWord();
          CutFrame();
        }
      }
      r_[0] = r[0];
      r_[1] = r[1];
      r_[2] = r[2];
      pos = end;
    }
  }

  LzxWriterOptions options_;
  unsigned slots_ = 0;
  unsigned main_symbols_ = 0;
  size_t window_ = 0;
  unsigned extra_[51] = {};
  uint32_t base_[51] = {};
  uint32_t r_[3] = {1, 1, 1};
  std::vector<uint8_t> main_prev_;
  std::vector<uint8_t> length_prev_;
  std::vector<int64_t> head_;
  std::vector<int64_t> prev_pos_;
  uint16_t acc_ = 0;
  unsigned acc_bits_ = 0;
  std::vector<uint8_t> out_;
  std::vector<std::vector<uint8_t>> frames_;
};

}  // namespace fbme::testing

#endif  // FBME_TESTS_LZX_WRITER_H_
