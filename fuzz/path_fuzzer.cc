// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// libFuzzer target: names from archives (docs/testing.md).
//
// 1. Output path cleaning: a path that passes must be relative, made only
//    of safe components, and come out the same when cleaned again.
// 2. The matcher's fast checks (an 8-byte extension compare, a prefix
//    loop) against a slow, obvious version of the same rules. They must
//    agree on every name, so the fast path never rejects a true match.
//
// Input: 1 flag byte (bit 0 case-sensitive, bit 1 recursive, bit 2 use a
// glob), then NUL-separated fields: folder, extension 1, extension 2,
// glob, and the name to test.

#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "fbme/fbme.h"
#include "src/core/text.h"
#include "src/engine/glob.h"
#include "src/engine/matcher.h"
#include "src/engine/out_path.h"

namespace {

using fbme::internal::FoldAscii;

bool Separator(char c) { return c == '/' || c == '\\'; }

void CheckCleanPath(std::string_view path, bool windows_rules) {
  std::string out;
  if (!fbme::internal::CleanOutputPath(path, windows_rules, out)) return;
  if (out.empty() || out.front() == '/' || out.back() == '/') std::abort();
  size_t start = 0;
  while (start <= out.size()) {
    size_t end = out.find('/', start);
    if (end == std::string::npos) end = out.size();
    const std::string_view part(out.data() + start, end - start);
    if (part.empty() || part == "." || part == ".." ||
        part.size() > fbme::internal::kMaxComponentBytes ||
        part.find_first_of(std::string_view("\\\0", 2)) !=
            std::string_view::npos ||
        (windows_rules && part.find(':') != std::string_view::npos) ||
        !fbme::internal::IsSafeComponent(part, windows_rules)) {
      std::abort();
    }
    start = end + 1;
  }
  std::string again;
  if (!fbme::internal::CleanOutputPath(out, windows_rules, again) ||
      again != out) {
    std::abort();
  }
}

std::string Fold(std::string_view s, bool fold) {
  std::string r;
  for (char c : s) {
    auto u = static_cast<uint8_t>(c);
    if (u == '\\') u = '/';
    if (fold) u = FoldAscii(u);
    r.push_back(static_cast<char>(u));
  }
  return r;
}

// The matcher's rules, written plainly.
bool SlowMatches(std::string_view folder, const std::vector<std::string>& exts,
                 const std::string* glob, bool case_sensitive, bool recursive,
                 std::string_view raw) {
  while (!raw.empty() && Separator(raw.front())) raw.remove_prefix(1);
  if (raw.empty() || Separator(raw.back())) return false;
  const std::string p = Fold(raw, !case_sensitive);

  if (!exts.empty()) {
    bool any = false;
    for (std::string e : exts) {
      if (e[0] != '.') e.insert(e.begin(), '.');
      e = Fold(e, !case_sensitive);
      if (p.size() > e.size() && p.ends_with(e) &&
          p[p.size() - e.size() - 1] != '/') {
        any = true;
      }
    }
    if (!any) return false;
  }

  std::string f;
  for (char c : Fold(folder, !case_sensitive)) {
    if (c == '/' && (f.empty() || f.back() == '/')) continue;
    f.push_back(c);
  }
  while (f.starts_with("./")) f.erase(0, 2);
  if (f == ".") f.clear();
  if (!f.empty() && f.back() != '/') f.push_back('/');
  if (!f.empty() && (p.size() <= f.size() || !p.starts_with(f))) return false;

  const std::string_view rest = raw.substr(f.size());
  const size_t slash = rest.find_last_of("/\\");
  if (!recursive && slash != std::string_view::npos) return false;
  if (glob != nullptr) {
    const std::string_view name =
        slash == std::string_view::npos ? rest : rest.substr(slash + 1);
    if (!fbme::internal::GlobMatch(*glob, name, case_sensitive)) return false;
  }
  return true;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size < 1 || size > 4096) return 0;
  const uint8_t flags = data[0];
  const std::string_view text(reinterpret_cast<const char*>(data + 1),
                              size - 1);

  CheckCleanPath(text, false);
  CheckCleanPath(text, true);
  for (bool windows_rules : {false, true}) {
    const std::string folder =
        fbme::internal::ArchiveFolderName(text, windows_rules);
    if (!fbme::internal::IsSafeComponent(folder, windows_rules)) std::abort();
  }
  if (fbme::internal::PathKey(text).size() != text.size()) std::abort();
  (void)fbme::internal::NumberedName(text.substr(0, 300), 7);
  (void)fbme::internal::PathGlobMatch(text, text, flags & 1);

  std::vector<std::string_view> fields;
  size_t start = 0;
  while (fields.size() < 4) {
    const size_t end = text.find('\0', start);
    if (end == std::string_view::npos) return 0;
    fields.push_back(text.substr(start, end - start));
    start = end + 1;
  }
  const std::string_view name = text.substr(start);
  const bool case_sensitive = flags & 1;
  const bool recursive = flags & 2;

  std::vector<std::string> exts;
  for (size_t i = 1; i <= 2; ++i) {
    if (!fields[i].empty()) exts.emplace_back(fields[i]);
  }
  const std::string glob(fields[3]);
  fbme::Match match =
      exts.empty() ? fbme::Match::Any() : fbme::Match::Ext(exts);
  match.CaseSensitive(case_sensitive);
  if (flags & 4) match.Glob({glob});

  auto matcher = fbme::internal::Matcher::Create(fields[0], match, recursive);
  if (!matcher.ok()) return 0;
  const bool fast = matcher->Matches(name);
  const bool slow = SlowMatches(fields[0], exts, (flags & 4) ? &glob : nullptr,
                                case_sensitive, recursive, name);
  if (fast != slow) std::abort();
  return 0;
}
