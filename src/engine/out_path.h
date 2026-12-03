// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Output paths for folder mode (docs/features/output-modes.md).
//
// An archive decides the names of the files fbme writes, so every name is
// checked before it touches the disk: a ".." component or (on Windows) a
// device name or reserved character would let an archive write outside
// the output folder or fail in odd ways. Such files get kPathRejected.
//
// Collisions are found by comparing keys that ignore ASCII case, as the
// default macOS and Windows file systems do.

#ifndef FBME_SRC_ENGINE_OUT_PATH_H_
#define FBME_SRC_ENGINE_OUT_PATH_H_

#include <string>
#include <string_view>

namespace fbme::internal {

#if defined(_WIN32)
inline constexpr bool kWindowsPathRules = true;
#else
inline constexpr bool kWindowsPathRules = false;
#endif

// Longest file or folder name, in bytes, that fbme writes.
inline constexpr size_t kMaxComponentBytes = 255;

// True if `name` is safe as one file or folder name. Always rejected: "",
// ".", "..", names longer than kMaxComponentBytes, and names holding '/',
// '\' or NUL. With `windows_rules`, also: control characters, any of
// <>:"|?*, a trailing dot or space, and device names such as CON, NUL,
// COM1 or LPT1, with or without an extension.
bool IsSafeComponent(std::string_view name, bool windows_rules);

// Cleans a '/'-separated path from an archive into `out`: empty and "."
// components are dropped. Returns false if a component is unsafe or if
// nothing is left.
bool CleanOutputPath(std::string_view path, bool windows_rules,
                     std::string& out);

// `path` without the request folder in front. `folder` is the matcher's
// normalised folder: '/' separators, ends in '/', ASCII-folded unless the
// match is case-sensitive. Returns `path` if it does not start with it.
std::string_view PathBelowFolder(std::string_view path,
                                 std::string_view folder);

// The folder name for one input in FolderLayout::kPerArchive: its file
// name without the extension ("drivers.zip" -> "drivers"). Falls back to
// "archive" when nothing safe is left.
std::string ArchiveFolderName(std::string_view source, bool windows_rules);

// "name (n).ext": the number goes before the extension. A leading dot
// does not start an extension (".profile" -> ".profile (1)").
std::string NumberedName(std::string_view name, int n);

// `path` with ASCII letters folded to lower case, for collision checks.
std::string PathKey(std::string_view path);

}  // namespace fbme::internal

#endif  // FBME_SRC_ENGINE_OUT_PATH_H_
