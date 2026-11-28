// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Assembles a Manifest from per-archive results.

#ifndef FBME_SRC_ENGINE_MANIFEST_BUILDER_H_
#define FBME_SRC_ENGINE_MANIFEST_BUILDER_H_

#include <memory>
#include <string_view>
#include <vector>

#include "fbme/fbme.h"
#include "src/core/arena.h"

namespace fbme {

namespace internal {
class ArchiveFormat;
}  // namespace internal

// The records of one input archive, with the arena their strings and
// ranges live in.
struct ArchiveResult {
  internal::Arena arena;
  std::vector<FileRecord> records;
  bool processed = false;  // The archive was read (even with no matches).
  // The format that read the directory, and what decoding needs from it.
  // The plan's type is private to the format.
  const internal::ArchiveFormat* format = nullptr;
  std::shared_ptr<void> plan;
  // Nested kinds: one result per inner archive, in directory order. Their
  // records follow this result's own in the Manifest.
  std::vector<ArchiveResult> inner;
};

class ManifestBuilder {
 public:
  // Moves the results, in input order, into one Manifest.
  static Manifest Build(std::vector<ArchiveResult>&& results);

  static Manifest Error(Status status);
};

namespace internal {

// Size of the arena every archive starts with; reading the directory may
// replace it with one sized from the directory.
inline constexpr size_t kMinArchiveReserve = size_t{1} << 20;

// Copies `s` into `arena` with a trailing NUL. Returns an empty view if
// the arena is out of memory.
std::string_view StoreString(Arena& arena, std::string_view s);

// The record for an input that was skipped or failed as a whole. `format`
// is null when the input's format is not known.
FileRecord ArchiveRecord(std::string_view source_file,
                         const ArchiveFormat* format, Status status);

}  // namespace internal

}  // namespace fbme

#endif  // FBME_SRC_ENGINE_MANIFEST_BUILDER_H_
