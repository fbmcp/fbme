// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Folder + pattern matcher, compiled once per request
// (docs/features/matching.md).
//
// Matches(path) runs on raw entry names while the archive directory is
// walked, cheapest checks first:
//   1. directory entries (trailing separator) are rejected;
//   2. extensions: one 64-bit compare of the name's last 8 bytes;
//   3. folder prefix, treating '/' and '\' as equal;
//   4. no deeper separator when not recursive;
//   5. globs, only for entries that passed everything else.
//
// The extension test is exact for ASCII: the case bit is OR-ed in only at
// positions where the extension has a letter, and no other byte value
// turns into an ASCII letter that way.
//
// Names may be UTF-8 or a legacy code page. When every pattern is ASCII,
// raw bytes can be matched directly, because bytes >= 0x80 never equal an
// ASCII pattern byte. needs_utf8() tells the caller when names must be
// converted first.

#ifndef FBME_SRC_ENGINE_MATCHER_H_
#define FBME_SRC_ENGINE_MATCHER_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "fbme/fbme.h"
#include "fbme/status.h"

namespace fbme::internal {

class Matcher {
 public:
  static Result<Matcher> Create(std::string_view folder, const Match& match,
                                bool recursive);

  bool Matches(std::string_view path) const;

  bool needs_utf8() const { return needs_utf8_; }
  std::string_view folder() const { return folder_; }

 private:
  struct Extension {
    uint64_t value = 0;        // Folded bytes, right-aligned in 8 bytes.
    uint64_t length_mask = 0;  // Covers the last min(length, 8) bytes.
    uint64_t letter_mask = 0;  // 0x20 where the extension has a letter.
    std::string head;          // Bytes before the last 8, if longer.
    uint32_t length = 0;
  };

  bool MatchesExtension(const uint8_t* path, size_t size) const;
  bool MatchesFolder(const uint8_t* path, size_t size) const;

  std::string folder_;  // Normalised: '/' separators, folded, ends in '/'.
  std::vector<Extension> extensions_;
  std::vector<std::string> globs_;
  std::vector<std::string> path_globs_;
  bool recursive_ = true;
  bool case_sensitive_ = false;
  bool needs_utf8_ = false;
};

}  // namespace fbme::internal

#endif  // FBME_SRC_ENGINE_MATCHER_H_
