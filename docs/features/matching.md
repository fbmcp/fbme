# Entry Matching

`fbme` compiles a `Matcher` (`src/engine/matcher.h`, `src/engine/matcher.cc`) once per `Extract()` call and runs it on raw entry names while walking archive directories. Non-matching entries are discarded before any local header read, ZIP64 extra parse, or decompression occurs.

## Filter Composition

A file must satisfy all configured criteria on `Request::folder`, `Request::recursive`, and `Request::match`:

- **Empty `Match` (`Match::Any()`)**: matches every file inside `folder` (respecting `recursive`).
- **Directory entries**: entries ending in `'/'` or `'\\'` are always skipped.
- **Folder (`Request::folder`)**: `""` matches from the archive root. `'/'` and `'\\'` are treated identically, and a trailing separator is optional.
- **Recursion (`Request::recursive`)**: when `true` (default in C++ `Request`), files in subfolders of `folder` match. When `false`, entries containing another separator after `folder` are rejected.
- **Extensions (`Match::Ext`)**: matches if the file name ends with any listed extension. Leading `'.'` is optional (`".sys"` and `"sys"` are equivalent).
- **Filename globs (`Match::Glob`)**: matches if the file name (without folder prefix) matches at least one pattern.
- **Path globs (`Match::PathGlob`)**: matches if the path relative to `Request::folder` matches at least one pattern.
- **Case sensitivity (`Match::CaseSensitive`)**: ASCII case-insensitive by default (`false`). Setting `true` requires exact byte matches for folder, extensions, and globs.

## Evaluation Order and Fast Path

`Matcher::Matches(path)` checks filters in cheapest-first order:

1. Reject directory entries (trailing `'/'` or `'\\'`).
2. **Extension check**: compares the last `min(length, 8)` bytes of the entry name using a single 64-bit masked comparison (`value`, `length_mask`, `letter_mask` with `0x20` only at ASCII letter positions), followed by a prefix compare only if an extension is longer than 8 bytes.
3. **Folder prefix check**: compares normalized prefix bytes treating `'/'` and `'\\'` as equal.
4. **Non-recursive check**: rejects entries with a separator after the folder prefix when `recursive == false`.
5. **Glob checks**: runs `GlobMatch` on the filename and `PathGlobMatch` on the relative path (`src/engine/glob.cc`).

## Glob Syntax

Implemented in `src/engine/glob.h` and `src/engine/glob.cc`:

- `*`: matches any sequence of characters (stops at `'/'` in path mode).
- `?`: matches any single character (stops at `'/'` in path mode).
- `[abc]`, `[a-z]`, `[!a]`, `[^a]`: character classes and negated classes.
- `**` (path mode only): crosses folder boundaries; `"**/"` also matches zero folders.
- No escape character: `'\\'` is treated as a path separator equal to `'/'` for Windows compatibility.

## Encoding Optimization

When all configured folder prefixes, extensions, and globs are pure ASCII, `Matcher::needs_utf8()` is `false`. Directory walkers then pass raw entry name bytes directly to `Matcher::Matches` without CP437/CP1252-to-UTF-8 transcoding, because non-ASCII bytes (`>= 0x80`) never match ASCII pattern bytes. When any pattern contains non-ASCII bytes, `MatchableName` (`src/engine/entry_name.cc`) transcodes non-UTF-8 entries into UTF-8 before matching.
