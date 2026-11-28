// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/engine/out_path.h"

#include <cstring>

#include "src/core/text.h"

namespace fbme::internal {

namespace {

// True if `s` equals the lower-case ASCII `word`, ignoring ASCII case.
bool EqualsFolded(std::string_view s, std::string_view word) {
  if (s.size() != word.size()) return false;
  for (size_t i = 0; i < word.size(); ++i) {
    if (FoldAscii(static_cast<uint8_t>(s[i])) !=
        static_cast<uint8_t>(word[i])) {
      return false;
    }
  }
  return true;
}

// CON, PRN, AUX, NUL, COM1-9 and LPT1-9 (also with the superscript digits
// Windows treats the same), ignoring case and any extension.
bool IsWindowsDeviceName(std::string_view name) {
  std::string_view base = name.substr(0, name.find('.'));
  // "CON .txt" is a device too: Windows drops trailing spaces of the base.
  while (!base.empty() && base.back() == ' ') base.remove_suffix(1);
  if (EqualsFolded(base, "con") || EqualsFolded(base, "prn") ||
      EqualsFolded(base, "aux") || EqualsFolded(base, "nul")) {
    return true;
  }
  if (base.size() < 4) return false;
  const std::string_view head = base.substr(0, 3);
  if (!EqualsFolded(head, "com") && !EqualsFolded(head, "lpt")) return false;
  const std::string_view digit = base.substr(3);
  if (digit.size() == 1) return digit[0] >= '0' && digit[0] <= '9';
  // U+00B9, U+00B2 and U+00B3 in UTF-8.
  return digit == "\xC2\xB9" || digit == "\xC2\xB2" || digit == "\xC2\xB3";
}

}  // namespace

bool IsSafeComponent(std::string_view name, bool windows_rules) {
  if (name.empty() || name == "." || name == ".." ||
      name.size() > kMaxComponentBytes) {
    return false;
  }
  for (const char ch : name) {
    const auto c = static_cast<uint8_t>(ch);
    if (c == '/' || c == '\\' || c == 0) return false;
    if (windows_rules && (c < 0x20 || std::strchr("<>:\"|?*", ch) != nullptr)) {
      return false;
    }
  }
  if (windows_rules) {
    if (name.back() == '.' || name.back() == ' ') return false;
    if (IsWindowsDeviceName(name)) return false;
  }
  return true;
}

bool CleanOutputPath(std::string_view path, bool windows_rules,
                     std::string& out) {
  out.clear();
  size_t start = 0;
  while (start <= path.size()) {
    size_t end = path.find('/', start);
    if (end == std::string_view::npos) end = path.size();
    const std::string_view part = path.substr(start, end - start);
    start = end + 1;
    if (part.empty() || part == ".") continue;
    if (!IsSafeComponent(part, windows_rules)) return false;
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

std::string ArchiveFolderName(std::string_view source, bool windows_rules) {
  const size_t slash = source.find_last_of("/\\");
  std::string_view name =
      slash == std::string_view::npos ? source : source.substr(slash + 1);
  const size_t dot = name.rfind('.');
  if (dot != std::string_view::npos && dot != 0) name = name.substr(0, dot);
  std::string out(name);
  if (windows_rules) {
    // Trailing dots and spaces are dropped by Windows anyway.
    while (!out.empty() && (out.back() == '.' || out.back() == ' ')) {
      out.pop_back();
    }
  }
  if (!IsSafeComponent(out, windows_rules)) return "archive";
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
