// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Archive type detection from magic bytes. The file extension is never
// trusted (docs/features/archive-formats.md).

#ifndef FBME_SRC_FORMATS_DETECT_H_
#define FBME_SRC_FORMATS_DETECT_H_

#include <cstdint>
#include <span>

#include "fbme/fbme.h"

namespace fbme::internal {

// Looks at the first bytes of an input. kUnknown does not rule out a ZIP
// with prepended data (a self-extracting .exe); the caller then looks for
// a ZIP end record at the end of the input.
DetectedKind DetectFromHead(std::span<const uint8_t> head);

}  // namespace fbme::internal

#endif  // FBME_SRC_FORMATS_DETECT_H_
