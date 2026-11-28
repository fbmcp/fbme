// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/engine/glob.h"

#include <cstddef>
#include <cstdint>
#include <vector>

#include "src/core/text.h"

namespace fbme::internal {

namespace {

uint8_t Normalize(char c, bool case_sensitive) {
  auto u = static_cast<uint8_t>(c);
  if (u == '\\') u = '/';
  return case_sensitive ? u : FoldAscii(u);
}

// Matches one character class starting at pattern[p] == '['. Sets `end`
// to the index after ']'. Returns false in `valid` if there is no closing
// ']', in which case '[' is an ordinary character.
bool MatchClass(std::string_view pattern, size_t p, uint8_t c,
                bool case_sensitive, size_t& end, bool& valid) {
  size_t i = p + 1;
  bool negate = false;
  if (i < pattern.size() && (pattern[i] == '!' || pattern[i] == '^')) {
    negate = true;
    ++i;
  }
  bool matched = false;
  bool first = true;
  while (i < pattern.size() && (pattern[i] != ']' || first)) {
    first = false;
    const uint8_t lo = Normalize(pattern[i], case_sensitive);
    if (i + 2 < pattern.size() && pattern[i + 1] == '-' &&
        pattern[i + 2] != ']') {
      const uint8_t hi = Normalize(pattern[i + 2], case_sensitive);
      if (c >= lo && c <= hi) matched = true;
      i += 3;
    } else {
      if (c == lo) matched = true;
      ++i;
    }
  }
  if (i >= pattern.size()) {
    valid = false;
    return false;
  }
  valid = true;
  end = i + 1;
  return matched != negate;
}

// Matches one non-star pattern element at pattern[p] against `c`. Sets
// `next` to the following pattern index.
bool MatchOne(std::string_view pattern, size_t p, uint8_t c,
              bool case_sensitive, bool path_mode, size_t& next) {
  const char pc = pattern[p];
  if (pc == '?') {
    next = p + 1;
    return !(path_mode && c == '/');
  }
  if (pc == '[') {
    bool valid = false;
    const bool m = MatchClass(pattern, p, c, case_sensitive, next, valid);
    if (valid) return m && !(path_mode && c == '/');
  }
  next = p + 1;
  return Normalize(pc, case_sensitive) == c;
}

}  // namespace

bool GlobMatch(std::string_view pattern, std::string_view text,
               bool case_sensitive) {
  // Classic greedy matcher with one backtrack point per '*': linear in
  // practice, O(pattern * text) in the worst case.
  size_t p = 0;
  size_t t = 0;
  size_t star_p = std::string_view::npos;
  size_t star_t = 0;
  while (t < text.size()) {
    if (p < pattern.size() && pattern[p] == '*') {
      while (p < pattern.size() && pattern[p] == '*') ++p;
      star_p = p;
      star_t = t;
      continue;
    }
    size_t next = 0;
    if (p < pattern.size() &&
        MatchOne(pattern, p, Normalize(text[t], case_sensitive), case_sensitive,
                 false, next)) {
      p = next;
      ++t;
      continue;
    }
    if (star_p == std::string_view::npos) return false;
    p = star_p;
    t = ++star_t;
  }
  while (p < pattern.size() && pattern[p] == '*') ++p;
  return p == pattern.size();
}

bool PathGlobMatch(std::string_view pattern, std::string_view text,
                   bool case_sensitive) {
  // Dynamic programming over (pattern position, text position), so '**'
  // never causes exponential backtracking. `row[p]` is true if
  // pattern[0..p) matches text[0..t).
  const size_t m = pattern.size();
  thread_local std::vector<uint8_t> cur;
  thread_local std::vector<uint8_t> nxt;
  cur.assign(m + 1, 0);
  nxt.assign(m + 1, 0);

  // Closure over stars at the current text position: from a match at p,
  // a star can match empty, and "**/" can match no folder.
  auto close = [&](std::vector<uint8_t>& row) {
    for (size_t p = 0; p < m; ++p) {
      if (!row[p] || pattern[p] != '*') continue;
      const bool globstar = p + 1 < m && pattern[p + 1] == '*';
      if (globstar) {
        row[p + 2] = 1;
        if (p + 2 < m && pattern[p + 2] == '/') row[p + 3] = 1;
      } else {
        row[p + 1] = 1;
      }
    }
  };

  cur[0] = 1;
  close(cur);
  for (size_t t = 0; t < text.size(); ++t) {
    const uint8_t c = Normalize(text[t], case_sensitive);
    std::fill(nxt.begin(), nxt.end(), 0);
    bool any = false;
    for (size_t p = 0; p < m; ++p) {
      if (!cur[p]) continue;
      if (pattern[p] == '*') {
        // "**" absorbs any character, '/' included; '*' stops at '/'.
        const bool globstar = p + 1 < m && pattern[p + 1] == '*';
        if (globstar || c != '/') {
          nxt[p] = 1;
          any = true;
        }
        continue;
      }
      size_t next = 0;
      if (MatchOne(pattern, p, c, case_sensitive, true, next)) {
        nxt[next] = 1;
        any = true;
      }
    }
    if (!any) return false;
    close(nxt);
    cur.swap(nxt);
  }
  return cur[m] != 0;
}

}  // namespace fbme::internal
