// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Entry names from archive directories, turned into the Manifest's form:
// UTF-8, '/' separators, no leading separator (shared by ZIP and CAB).

#ifndef FBME_SRC_ENGINE_ENTRY_NAME_H_
#define FBME_SRC_ENGINE_ENTRY_NAME_H_

#include <cstdint>
#include <span>
#include <string_view>

#include "fbme/fbme.h"
#include "src/core/arena.h"

namespace fbme::internal {

// How a name that is not UTF-8 is encoded.
enum class LegacyCodePage : uint8_t {
  kCp437,   // ZIP's default.
  kCp1252,  // Most CAB tools.
};

// Converts `raw` to the Manifest form and stores it in `arena`. Invalid
// UTF-8 becomes U+FFFD. Sets `has_nul` if the raw name contains a NUL.
std::string_view NormalizeEntryName(Arena& arena, std::span<const uint8_t> raw,
                                    bool is_utf8, LegacyCodePage code_page,
                                    bool& has_nul);

// Sets the record's folder, name and extension from its path. Name and
// extension are suffixes of the path, so they share its NUL; the folder is
// a prefix and gets its own NUL-terminated copy.
void SplitPath(Arena& arena, FileRecord& r);

// The raw name as the matcher wants it: as is, or converted to UTF-8 (in
// `scratch`) when the patterns need UTF-8 and the name is not ASCII.
std::string_view MatchableName(std::span<const uint8_t> raw, bool is_utf8,
                               LegacyCodePage code_page, bool needs_utf8,
                               std::string& scratch);

}  // namespace fbme::internal

#endif  // FBME_SRC_ENGINE_ENTRY_NAME_H_
