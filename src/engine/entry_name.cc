// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/engine/entry_name.h"

#include <cstring>
#include <string>

#include "src/core/text.h"
#include "src/engine/manifest_builder.h"

namespace fbme::internal {

namespace {

size_t ToUtf8(std::span<const uint8_t> raw, bool is_utf8,
              LegacyCodePage code_page, char* out) {
  if (is_utf8) return SanitizeUtf8(raw.data(), raw.size(), out);
  return code_page == LegacyCodePage::kCp437
             ? Cp437ToUtf8(raw.data(), raw.size(), out)
             : Cp1252ToUtf8(raw.data(), raw.size(), out);
}

}  // namespace

std::string_view NormalizeEntryName(Arena& arena, std::span<const uint8_t> raw,
                                    bool is_utf8, LegacyCodePage code_page,
                                    bool& has_nul) {
  thread_local std::string buffer;
  buffer.resize(MaxUtf8Size(raw.size()));
  const size_t n = ToUtf8(raw, is_utf8, code_page, buffer.data());
  has_nul = std::memchr(raw.data(), 0, raw.size()) != nullptr;
  for (size_t i = 0; i < n; ++i) {
    if (buffer[i] == '\\') buffer[i] = '/';
  }
  size_t start = 0;
  while (start < n && buffer[start] == '/') ++start;
  return StoreString(arena, std::string_view(buffer.data() + start, n - start));
}

void SplitPath(Arena& arena, FileRecord& r) {
  const size_t slash = r.path.rfind('/');
  const size_t name_start = slash == std::string_view::npos ? 0 : slash + 1;
  r.folder = StoreString(arena, r.path.substr(0, name_start));
  r.name = r.path.substr(name_start);
  const size_t dot = r.name.rfind('.');
  r.extension = (dot == std::string_view::npos || dot == 0)
                    ? std::string_view()
                    : r.name.substr(dot);
}

std::string_view MatchableName(std::span<const uint8_t> raw, bool is_utf8,
                               LegacyCodePage code_page, bool needs_utf8,
                               std::string& scratch) {
  if (is_utf8 || !needs_utf8 || IsAscii(raw.data(), raw.size())) {
    return {reinterpret_cast<const char*>(raw.data()), raw.size()};
  }
  scratch.resize(MaxUtf8Size(raw.size()));
  scratch.resize(ToUtf8(raw, false, code_page, scratch.data()));
  return scratch;
}

}  // namespace fbme::internal
