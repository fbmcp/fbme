// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// UTF-8 paths to the UTF-16 form the Windows file API needs.

#ifndef FBME_SRC_PLATFORM_WIN_PATH_H_
#define FBME_SRC_PLATFORM_WIN_PATH_H_

#include <string>
#include <string_view>

namespace fbme::internal {

// Converts a UTF-8 path to UTF-16 with '\' separators. Absolute paths get
// the "\\?\" prefix so paths longer than MAX_PATH work. Returns false for
// an empty path or invalid UTF-8.
bool Utf8ToWidePath(std::string_view utf8, std::wstring& wide);

}  // namespace fbme::internal

#endif  // FBME_SRC_PLATFORM_WIN_PATH_H_
