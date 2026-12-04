// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// libFuzzer target: our inflater against libdeflate, and streaming against
// whole-buffer decoding (docs/testing.md).
//
// Input: 2 bytes output size / 4, 1 byte piece size, 1 byte flags, then the
// compressed stream. Any disagreement aborts.

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <span>
#include <vector>

#include "libdeflate.h"

#include "src/codecs/inflate.h"

namespace {

using fbme::internal::InflateFormat;
using fbme::internal::Inflater;

struct StreamIo {
  std::span<const uint8_t> in;
  size_t pos = 0;
  size_t piece = 1;
  size_t limit = 0;
  std::vector<uint8_t> out;
};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size < 4) return 0;
  static Inflater* inflater = new Inflater;
  static libdeflate_decompressor* lib = libdeflate_alloc_decompressor();
  const size_t out_size = static_cast<size_t>(data[0] | (data[1] << 8)) * 4;
  const size_t piece = 1 + data[2];
  const InflateFormat format =
      (data[3] & 1) ? InflateFormat::kDeflate64 : InflateFormat::kDeflate;
  const std::span<const uint8_t> in(data + 4, size - 4);

  std::vector<uint8_t> ours(out_size + 1);
  const bool ok =
      inflater->DecodeWhole(format, in, {ours.data(), out_size}).ok();
  if (format == InflateFormat::kDeflate) {
    std::vector<uint8_t> theirs(out_size + 1);
    const bool lib_ok =
        libdeflate_deflate_decompress(lib, in.data(), in.size(), theirs.data(),
                                      out_size, nullptr) == LIBDEFLATE_SUCCESS;
    if (lib_ok != ok) std::abort();
    if (ok && std::memcmp(ours.data(), theirs.data(), out_size) != 0) {
      std::abort();
    }
  }

  // Streaming, in small pieces, must give the same bytes.
  StreamIo io{in, 0, piece, out_size + 1, {}};
  std::vector<uint8_t> work(Inflater::StreamBufferSize(4096));
  const bool stream_ok =
      inflater
          ->DecodeStream(
              format,
              [](void* c) -> std::span<const uint8_t> {
                auto& s = *static_cast<StreamIo*>(c);
                const size_t n = std::min(s.piece, s.in.size() - s.pos);
                const auto p = s.in.subspan(s.pos, n);
                s.pos += n;
                return p;
              },
              [](void* c, std::span<const uint8_t> d) {
                auto& s = *static_cast<StreamIo*>(c);
                s.out.insert(s.out.end(), d.begin(), d.end());
                return s.out.size() <= s.limit;  // Stop runaway output.
              },
              &io, work, 4096)
          .ok();
  if (ok) {
    // memcmp with an empty vector's null data() is undefined (glibc).
    if (!stream_ok || io.out.size() != out_size ||
        (out_size != 0 &&
         std::memcmp(io.out.data(), ours.data(), out_size) != 0)) {
      std::abort();
    }
  } else if (stream_ok && io.out.size() == out_size) {
    std::abort();  // Streaming accepted what whole-buffer rejected.
  }
  return 0;
}
