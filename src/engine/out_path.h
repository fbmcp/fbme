// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Output paths for folder mode.
//
// An archive decides the names of the files fbme writes, so every name is
// checked before it touches the disk: a ".." component would let an archive
// write outside the output folder. Such files get kPathRejected.
//
// Collisions are found by comparing keys that ignore ASCII case, as the
// default macOS file system does.

#ifndef FBME_SRC_ENGINE_OUT_PATH_H_
#define FBME_SRC_ENGINE_OUT_PATH_H_

#include <string>
#include <string_view>

namespace fbme::internal {

// Longest file or folder name, in bytes, that fbme writes.
inline constexpr size_t kMaxComponentBytes = 255;

// True if `name` is safe as one file or folder name. Rejected: "", ".",
// "..", names longer than kMaxComponentBytes, and names holding '/', '\' or
// NUL.
bool IsSafeComponent(std::string_view name);

// Cleans a '/'-separated path from an archive into `out`: empty and "."
// components are dropped. Returns false if a component is unsafe or if
// nothing is left.
bool CleanOutputPath(std::string_view path, std::string& out);

// `path` without the request folder in front. `folder` is the matcher's
// normalised folder: '/' separators, ends in '/', ASCII-folded unless the
// match is case-sensitive. Returns `path` if it does not start with it.
std::string_view PathBelowFolder(std::string_view path,
                                 std::string_view folder);

// The folder name for one input in FolderLayout::kPerArchive: its file
// name without the extension ("drivers.zip" -> "drivers"). Falls back to
// "archive" when nothing safe is left.
std::string ArchiveFolderName(std::string_view source);

// "name (n).ext": the number goes before the extension. A leading dot
// does not start an extension (".profile" -> ".profile (1)").
std::string NumberedName(std::string_view name, int n);

// `path` with ASCII letters folded to lower case, for collision checks.
std::string PathKey(std::string_view path);

}  // namespace fbme::internal

#endif  // FBME_SRC_ENGINE_OUT_PATH_H_
