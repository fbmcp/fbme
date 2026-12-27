// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Glob matching for file names and relative paths.
//
// Supported: '*' (any run of characters), '?' (one character), '[abc]',
// '[a-z]', '[!a]' / '[^a]'. In path mode '*' and '?' stop at '/', and '**'
// crosses folders; "**/" may also match no folder at all. There are no
// escape characters, because '\' in text is treated as '/', the way many
// archives write their paths.

#ifndef FBME_SRC_ENGINE_GLOB_H_
#define FBME_SRC_ENGINE_GLOB_H_

#include <string_view>

namespace fbme::internal {

// Name mode: the whole text is one file name.
bool GlobMatch(std::string_view pattern, std::string_view text,
               bool case_sensitive);

// Path mode.
bool PathGlobMatch(std::string_view pattern, std::string_view text,
                   bool case_sensitive);

}  // namespace fbme::internal

#endif  // FBME_SRC_ENGINE_GLOB_H_
