// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/engine/format_registry.h"

#include <algorithm>
#include <utility>

#include "src/engine/source.h"

namespace fbme::internal {

FormatRegistry::FormatRegistry() {
  Append(&ZipFormat());
  Append(&CabFormat());
}

void FormatRegistry::Append(const ArchiveFormat* format) {
  formats_.push_back(format);
  probe_bytes_ =
      std::clamp(format->probe_bytes(), probe_bytes_, kMaxProbeBytes);
}

Status FormatRegistry::Add(std::unique_ptr<ArchiveFormat> format) {
  if (format == nullptr || format->name().empty()) {
    return Status(StatusCode::kInvalidArgument);
  }
  if (Find(format->name()) != nullptr) {
    return Status(StatusCode::kAlreadyExists);
  }
  Append(format.get());
  owned_.push_back(std::move(format));
  return Status::Ok();
}

const ArchiveFormat* FormatRegistry::Find(std::string_view name) const {
  for (const ArchiveFormat* f : formats_) {
    if (f->name() == name) return f;
  }
  return nullptr;
}

const ArchiveFormat* FormatRegistry::Detect(std::span<const uint8_t> head,
                                            const Source& source) const {
  for (const ArchiveFormat* f : formats_) {
    const size_t n = std::min(head.size(), f->probe_bytes());
    if (f->ProbeHead(head.first(n))) return f;
  }
  for (const ArchiveFormat* f : formats_) {
    if (f->ProbeDeep(source)) return f;
  }
  return nullptr;
}

}  // namespace fbme::internal
