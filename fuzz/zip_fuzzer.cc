// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// libFuzzer target: a whole request on an arbitrary "ZIP" in memory, in
// locations mode and in both callback modes, and as the outer archive of
// the nested kind (docs/testing.md). Checks that
// reported ranges stay inside the input, and that every file reported OK
// was delivered completely with the right CRC.

#include <cstdint>
#include <cstdlib>
#include <map>
#include <span>

#include "libdeflate.h"

#include "fbme/fbme.h"

namespace {

struct Delivered {
  uint64_t bytes = 0;
  uint32_t crc = 0;
  int lasts = 0;
};

// Files are told apart by their path storage: every record stores its own
// copy of the path, and the Manifest keeps the same pointers. (Names and
// even data offsets may repeat: two empty files can share one.)
uintptr_t Key(const fbme::FileRecord& r) {
  return reinterpret_cast<uintptr_t>(r.path.data());
}

void Check(const fbme::Manifest& m, size_t input_size,
           std::map<uintptr_t, Delivered>* delivered) {
  auto inside = [&](std::span<const fbme::ByteRange> ranges) {
    for (const fbme::ByteRange& range : ranges) {
      if (range.offset > input_size ||
          range.length > input_size - range.offset) {
        std::abort();
      }
    }
  };
  for (const fbme::FileRecord& r : m) {
    // kNested ranges count from the start of the decoded inner archive;
    // the inner archive's own location is in the input.
    if (r.location.kind != fbme::LocationKind::kNested) {
      inside(r.location.ranges);
    }
    if (r.inner != nullptr) inside(r.inner->location.ranges);
    if (delivered == nullptr || r.type != fbme::RecordType::kFile ||
        !r.status.ok()) {
      continue;
    }
    const Delivered& d = (*delivered)[Key(r)];
    if (d.lasts != 1 || d.bytes != r.uncompressed_size || d.crc != r.crc32) {
      std::abort();
    }
  }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  static fbme::Context* ctx = new fbme::Context({.threads = 1});
  fbme::Request req;
  req.archives = {fbme::ArchiveInput::FromMemory(
      "fuzz.zip", std::span<const uint8_t>(data, size))};
  req.limits.max_whole_file = 1 << 20;
  req.limits.max_total_output = 16 << 20;

  Check(fbme::Extract(*ctx, req), size, nullptr);

  for (bool whole : {true, false}) {
    std::map<uintptr_t, Delivered> delivered;
    req.output = fbme::Output::Callback(
        [&](const fbme::FileRecord& r, const fbme::Chunk& c) {
          Delivered& d = delivered[Key(r)];
          if (c.offset != d.bytes) std::abort();
          d.bytes += c.data.size();
          d.crc = libdeflate_crc32(d.crc, c.data.data(), c.data.size());
          if (c.last) ++d.lasts;
        },
        {.parallel = false, .whole_file = whole, .chunk_size = 1000});
    Check(fbme::Extract(*ctx, req), size, &delivered);
  }
  // The nested kind, finding inner archives by their first bytes.
  fbme::Request nested;
  nested.kind = fbme::ArchiveKind::kZipWithCab;
  nested.inner_detect = fbme::InnerDetect::kMagicAll;
  nested.archives = req.archives;
  nested.limits = req.limits;
  nested.limits.max_inner_archive = 4 << 20;
  Check(fbme::Extract(*ctx, nested), size, nullptr);
  nested.output = fbme::Output::Callback(
      [](const fbme::FileRecord&, fbme::ByteView) {}, {.parallel = false});
  Check(fbme::Extract(*ctx, nested), size, nullptr);
  return 0;
}
