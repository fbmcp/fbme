// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/engine/out_path.h"

#include "src/core/text.h"

namespace fbme::internal {

bool IsSafeComponent(std::string_view name) {
  if (name.empty() || name == "." || name == ".." ||
      name.size() > kMaxComponentBytes) {
    return false;
  }
  for (const char ch : name) {
    const auto c = static_cast<uint8_t>(ch);
    if (c == '/' || c == '\\' || c == 0) return false;
  }
  return true;
}

bool CleanOutputPath(std::string_view path, std::string& out) {
  out.clear();
  size_t start = 0;
  while (start <= path.size()) {
    size_t end = path.find('/', start);
    if (end == std::string_view::npos) end = path.size();
    const std::string_view part = path.substr(start, end - start);
    start = end + 1;
    if (part.empty() || part == ".") continue;
    if (!IsSafeComponent(part)) return false;
    if (!out.empty()) out.push_back('/');
    out.append(part);
  }
  return !out.empty();
}

std::string_view PathBelowFolder(std::string_view path,
                                 std::string_view folder) {
  if (folder.empty() || path.size() < folder.size()) return path;
  for (size_t i = 0; i < folder.size(); ++i) {
    const auto c = static_cast<uint8_t>(path[i]);
    const auto f = static_cast<uint8_t>(folder[i]);
    // `folder` is folded unless the match is case-sensitive, and then the
    // path matched it exactly, so comparing folded bytes is right for both.
    if (FoldAscii(c) != FoldAscii(f)) return path;
  }
  return path.substr(folder.size());
}

std::string ArchiveFolderName(std::string_view source) {
  const size_t slash = source.find_last_of("/\\");
  std::string_view name =
      slash == std::string_view::npos ? source : source.substr(slash + 1);
  const size_t dot = name.rfind('.');
  if (dot != std::string_view::npos && dot != 0) name = name.substr(0, dot);
  std::string out(name);
  if (!IsSafeComponent(out)) return "archive";
  return out;
}

std::string NumberedName(std::string_view name, int n) {
  const size_t dot = name.rfind('.');
  const size_t split =
      (dot == std::string_view::npos || dot == 0) ? name.size() : dot;
  std::string out(name.substr(0, split));
  out += " (";
  out += std::to_string(n);
  out += ')';
  out.append(name.substr(split));
  return out;
}

std::string PathKey(std::string_view path) {
  std::string key(path);
  for (char& c : key) c = static_cast<char>(FoldAscii(static_cast<uint8_t>(c)));
  return key;
}

}  // namespace fbme::internal
