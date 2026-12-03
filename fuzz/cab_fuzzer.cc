// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// libFuzzer target: a whole kCab request on an arbitrary "CAB" in memory,
// in locations mode and in both callback modes, and as the outer archive
// of kCabWithZip (docs/testing.md). Checks that
// reported ranges stay inside the input, and that every file reported OK
// was delivered exactly once and completely. (CAB files have no CRC.)
// For kCabWithZip it also compares streaming with materializing.

#include <cstdint>
#include <cstdlib>
#include <map>
#include <set>
#include <span>
#include <string>
#include <tuple>

#include "fbme/fbme.h"

namespace {

struct Delivered {
  uint64_t bytes = 0;
  int lasts = 0;
};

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
    if (d.lasts != 1 || d.bytes != r.uncompressed_size) std::abort();
  }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  static fbme::Context* ctx = new fbme::Context({.threads = 1});
  fbme::Request req;
  req.kind = fbme::ArchiveKind::kCab;
  req.archives = {fbme::ArchiveInput::FromMemory(
      "fuzz.cab", std::span<const uint8_t>(data, size))};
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
          if (c.last) ++d.lasts;
        },
        {.parallel = false, .whole_file = whole, .chunk_size = 1000});
    Check(fbme::Extract(*ctx, req), size, &delivered);
  }
  // The nested kind, finding inner archives by their first bytes. A file
  // that streaming reports OK must also be OK, with the same size and CRC,
  // when the inner ZIP is decoded into memory instead: streaming only
  // delivers what the central directory confirms.
  fbme::Request nested;
  nested.kind = fbme::ArchiveKind::kCabWithZip;
  nested.inner_detect = fbme::InnerDetect::kMagicAll;
  nested.archives = req.archives;
  nested.limits = req.limits;
  nested.limits.max_inner_archive = 4 << 20;
  Check(fbme::Extract(*ctx, nested), size, nullptr);
  // CABs inside the CAB, read in place or decoded into memory.
  nested.kind = fbme::ArchiveKind::kCabWithCab;
  Check(fbme::Extract(*ctx, nested), size, nullptr);
  nested.kind = fbme::ArchiveKind::kCabWithZip;
  std::multiset<std::tuple<std::string, uint64_t, uint32_t>> ok[2];
  bool limited = false;
  for (fbme::InnerZipMode mode :
       {fbme::InnerZipMode::kStream, fbme::InnerZipMode::kMaterialize}) {
    std::map<uintptr_t, Delivered> delivered;
    nested.inner_zip_mode = mode;
    nested.output = fbme::Output::Callback(
        [&](const fbme::FileRecord& r, const fbme::Chunk& c) {
          Delivered& d = delivered[Key(r)];
          // A fallback after a broken entry starts that entry again.
          if (c.offset == 0 && d.lasts == 0) d.bytes = 0;
          if (c.offset != d.bytes) std::abort();
          d.bytes += c.data.size();
          if (c.last) ++d.lasts;
        },
        {.parallel = false, .chunk_size = 1000});
    const fbme::Manifest m = fbme::Extract(*ctx, nested);
    Check(m, size, &delivered);
    for (const fbme::FileRecord& r : m) {
      if (r.status.code() == fbme::StatusCode::kLimitExceeded) limited = true;
      if (r.type != fbme::RecordType::kFile || !r.status.ok()) continue;
      const std::string inner(r.inner != nullptr ? r.inner->path : "");
      ok[mode == fbme::InnerZipMode::kStream ? 0 : 1].emplace(
          inner + "|" + std::string(r.path), r.uncompressed_size, r.crc32);
    }
  }
  if (!limited) {
    for (const auto& file : ok[0]) {
      if (ok[0].count(file) > ok[1].count(file)) std::abort();
    }
  }
  return 0;
}
