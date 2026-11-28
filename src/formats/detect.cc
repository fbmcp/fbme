// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/formats/detect.h"

#include "src/core/compiler.h"

namespace fbme::internal {

DetectedKind DetectFromHead(std::span<const uint8_t> head) {
  if (head.size() < 4) return DetectedKind::kUnknown;
  const uint32_t magic = Load32Le(head.data());
  // "MSCF" followed by a reserved field that must be zero.
  if (magic == 0x4643534D && head.size() >= 8 &&
      Load32Le(head.data() + 4) == 0) {
    return DetectedKind::kCab;
  }
  // Local header, empty-archive end record, or the spanning marker that
  // some tools write before the first local header.
  if (magic == 0x04034B50 || magic == 0x06054B50 || magic == 0x08074B50 ||
      magic == 0x30304B50) {
    return DetectedKind::kZip;
  }
  return DetectedKind::kUnknown;
}

}  // namespace fbme::internal
