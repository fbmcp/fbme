// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// The archive formats a Context knows: the built-in ones first, then the
// client's. Filled when the Context is created and never changed, so it
// needs no lock.

#ifndef FBME_SRC_ENGINE_FORMAT_REGISTRY_H_
#define FBME_SRC_ENGINE_FORMAT_REGISTRY_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "fbme/status.h"
#include "src/engine/archive_format.h"

namespace fbme::internal {

class FormatRegistry {
 public:
  // Holds the built-in formats.
  FormatRegistry();
  FormatRegistry(const FormatRegistry&) = delete;
  FormatRegistry& operator=(const FormatRegistry&) = delete;

  // Adds a format after the existing ones. kAlreadyExists if its name is
  // taken.
  Status Add(std::unique_ptr<ArchiveFormat> format);

  // The format with this name, or null.
  const ArchiveFormat* Find(std::string_view name) const;

  std::span<const ArchiveFormat* const> all() const { return formats_; }

  // The most leading bytes any format's ProbeHead looks at.
  size_t probe_bytes() const { return probe_bytes_; }

  // The format of an input whose first bytes are `head`: the first whose
  // ProbeHead matches, else the first whose ProbeDeep does, else null.
  const ArchiveFormat* Detect(std::span<const uint8_t> head,
                              const Source& source) const;

 private:
  void Append(const ArchiveFormat* format);

  std::vector<const ArchiveFormat*> formats_;
  std::vector<std::unique_ptr<ArchiveFormat>> owned_;
  size_t probe_bytes_ = 0;
};

}  // namespace fbme::internal

#endif  // FBME_SRC_ENGINE_FORMAT_REGISTRY_H_
