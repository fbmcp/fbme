// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// libFuzzer target: the LZX decoder on arbitrary input (docs/testing.md).
//
// Input: 1 byte window bits (15 + n % 7), 1 byte skip mask, 2 bytes output
// size / 16, then the compressed stream. The stream is decoded twice: once
// writing every frame, once skipping the frames the mask names (a CAB
// folder job skips frames nobody wants). Both runs must agree on every
// status and on the bytes of every frame they both write.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <span>
#include <vector>

#include "src/codecs/lzx.h"

namespace {

using fbme::internal::LzxDecoder;

struct Run {
  std::unique_ptr<uint8_t[]> window;
  std::unique_ptr<LzxDecoder> decoder = std::make_unique<LzxDecoder>();
  size_t pos = 0;
};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size < 4) return 0;
  const unsigned bits = LzxDecoder::kMinWindowBits + data[0] % 7;
  const uint8_t skip = data[1];
  const size_t total = static_cast<size_t>(data[2] | (data[3] << 8)) * 16;
  const std::span<const uint8_t> in(data + 4, size - 4);

  Run runs[2];
  for (Run& r : runs) {
    r.window = std::make_unique<uint8_t[]>(LzxDecoder::WindowBytes(bits));
    if (!r.decoder->Init(bits, {r.window.get(), LzxDecoder::WindowBytes(bits)})
             .ok()) {
      std::abort();
    }
  }
  std::vector<uint8_t> all(LzxDecoder::kFrameSize);
  std::vector<uint8_t> some(LzxDecoder::kFrameSize);
  for (size_t k = 0; k * LzxDecoder::kFrameSize < total; ++k) {
    const size_t frame =
        std::min(LzxDecoder::kFrameSize, total - k * LzxDecoder::kFrameSize);
    const bool skipped = (skip >> (k % 8)) & 1;
    const fbme::Status a =
        runs[0].decoder->DecodeFrame(in, runs[0].pos, frame, all.data());
    const fbme::Status b = runs[1].decoder->DecodeFrame(
        in, runs[1].pos, frame, skipped ? nullptr : some.data());
    if (a.code() != b.code() || runs[0].pos != runs[1].pos) std::abort();
    if (!a.ok()) break;
    if (runs[0].pos > in.size()) std::abort();
    if (!skipped && std::memcmp(all.data(), some.data(), frame) != 0) {
      std::abort();
    }
  }
  return 0;
}
