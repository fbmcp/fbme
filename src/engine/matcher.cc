// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/engine/matcher.h"

#include <cstring>

#include "src/core/compiler.h"
#include "src/core/text.h"
#include "src/engine/glob.h"

namespace fbme::internal {

namespace {

constexpr size_t kMaxExtensionLength = 255;

bool HasNonAscii(std::string_view s) {
  return !IsAscii(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

// The last 8 bytes of [path, path + size), right-aligned, zero-padded.
FBME_ALWAYS_INLINE uint64_t LoadTail8(const uint8_t* path, size_t size) {
  if (FBME_LIKELY(size >= 8)) return Load64Le(path + size - 8);
  uint8_t buf[8] = {};
  std::memcpy(buf + 8 - size, path, size);
  return Load64Le(buf);
}

}  // namespace

Result<Matcher> Matcher::Create(std::string_view folder, const Match& match,
                                bool recursive) {
  Matcher m;
  m.recursive_ = recursive;
  m.case_sensitive_ = match.case_sensitive();
  const bool fold = !m.case_sensitive_;

  // Folder: '/' separators, no leading separators or "./", folded, and a
  // trailing '/' unless it is the root.
  std::string f;
  for (char c : folder) {
    auto u = static_cast<uint8_t>(c);
    if (u == '\\') u = '/';
    if (fold) u = FoldAscii(u);
    if (u == '/' && (f.empty() || f.back() == '/')) continue;  // Collapse.
    f.push_back(static_cast<char>(u));
  }
  while (f.size() >= 2 && f[0] == '.' && f[1] == '/') f.erase(0, 2);
  if (f == ".") f.clear();
  if (!f.empty() && f.back() != '/') f.push_back('/');
  m.folder_ = std::move(f);

  for (const std::string& raw : match.extensions()) {
    std::string ext = raw;
    if (ext.empty() || ext == ".") return Status(StatusCode::kInvalidArgument);
    if (ext[0] != '.') ext.insert(ext.begin(), '.');
    if (ext.size() > kMaxExtensionLength ||
        ext.find_first_of("/\\") != std::string::npos) {
      return Status(StatusCode::kInvalidArgument);
    }
    for (char& c : ext) {
      if (fold) c = static_cast<char>(FoldAscii(static_cast<uint8_t>(c)));
    }
    Extension e;
    e.length = static_cast<uint32_t>(ext.size());
    const size_t tail = ext.size() < 8 ? ext.size() : 8;
    const size_t tail_start = ext.size() - tail;
    for (size_t i = 0; i < tail; ++i) {
      const auto c = static_cast<uint8_t>(ext[tail_start + i]);
      const unsigned shift = static_cast<unsigned>(8 * (8 - tail + i));
      e.value |= uint64_t{c} << shift;
      e.length_mask |= uint64_t{0xFF} << shift;
      if (fold && c >= 'a' && c <= 'z') {
        e.letter_mask |= uint64_t{0x20} << shift;
      }
    }
    e.head = ext.substr(0, tail_start);
    m.extensions_.push_back(std::move(e));
    m.needs_utf8_ |= HasNonAscii(ext);
  }
  m.globs_ = match.globs();
  m.path_globs_ = match.path_globs();
  m.needs_utf8_ |= HasNonAscii(m.folder_);
  for (const auto& g : m.globs_) m.needs_utf8_ |= HasNonAscii(g);
  for (const auto& g : m.path_globs_) m.needs_utf8_ |= HasNonAscii(g);
  return m;
}

bool Matcher::MatchesExtension(const uint8_t* path, size_t size) const {
  const uint64_t tail = LoadTail8(path, size);
  for (const Extension& e : extensions_) {
    // The name needs at least one character before the extension, so a
    // file called just ".sys" has no extension.
    if (size <= e.length || IsSeparator(path[size - e.length - 1])) continue;
    if (((tail & e.length_mask) | e.letter_mask) != e.value) continue;
    if (e.head.empty()) return true;
    const uint8_t* head = path + size - e.length;
    bool same = true;
    for (size_t i = 0; i < e.head.size() && same; ++i) {
      const uint8_t c = case_sensitive_ ? head[i] : FoldAscii(head[i]);
      same = c == static_cast<uint8_t>(e.head[i]);
    }
    if (same) return true;
  }
  return false;
}

bool Matcher::MatchesFolder(const uint8_t* path, size_t size) const {
  const size_t n = folder_.size();
  if (size <= n) return false;
  const auto* f = reinterpret_cast<const uint8_t*>(folder_.data());
  if (case_sensitive_) {
    for (size_t i = 0; i < n; ++i) {
      const uint8_t c = path[i] == '\\' ? '/' : path[i];
      if (c != f[i]) return false;
    }
  } else {
    for (size_t i = 0; i < n; ++i) {
      const uint8_t c = path[i] == '\\' ? '/' : FoldAscii(path[i]);
      if (c != f[i]) return false;
    }
  }
  return true;
}

bool Matcher::Matches(std::string_view path_view) const {
  const auto* path = reinterpret_cast<const uint8_t*>(path_view.data());
  size_t size = path_view.size();
  // Skip leading separators: "/a/b" is matched as "a/b".
  while (size > 0 && IsSeparator(*path)) ++path, --size;
  if (size == 0 || IsSeparator(path[size - 1])) return false;  // Directory.

  if (!extensions_.empty() && !MatchesExtension(path, size)) return false;
  if (!folder_.empty() && !MatchesFolder(path, size)) return false;

  const size_t rest_start = folder_.size();
  const std::string_view rest(reinterpret_cast<const char*>(path) + rest_start,
                              size - rest_start);
  size_t name_start = 0;
  for (size_t i = rest.size(); i > 0; --i) {
    if (IsSeparator(static_cast<uint8_t>(rest[i - 1]))) {
      name_start = i;
      break;
    }
  }
  if (!recursive_ && name_start != 0) return false;

  if (!globs_.empty()) {
    const std::string_view name = rest.substr(name_start);
    bool any = false;
    for (const std::string& g : globs_) {
      if (GlobMatch(g, name, case_sensitive_)) {
        any = true;
        break;
      }
    }
    if (!any) return false;
  }
  if (!path_globs_.empty()) {
    bool any = false;
    for (const std::string& g : path_globs_) {
      if (PathGlobMatch(g, rest, case_sensitive_)) {
        any = true;
        break;
      }
    }
    if (!any) return false;
  }
  return true;
}

}  // namespace fbme::internal
