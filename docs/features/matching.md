<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Choosing files: folder, extensions and globs

A request names a folder inside the archive and a pattern for the files in it. fbme keeps only the entries that match, while it walks the archive's directory. Entries that do not match never get a record and are never decoded.

## The request fields

| You want | Write |
|---|---|
| A folder | `.folder = "drivers/x64"`. `""` is the root. `/` and `\` are the same; a trailing separator is optional. |
| Some extensions | `Match::Ext({".sys", ".inf"})`. The leading dot is optional. |
| A pattern on the file name | `Match::Any().Glob({"net*", "*_x64.dll"})`. Supports `*`, `?`, `[abc]`, `[a-z]`, `[!a]`. |
| A pattern on the path below the folder | `Match().PathGlob({"x64/**/net*.sys"})`. `*` stops at `/`; `**` crosses folders. |
| Both | `Match::Ext({".sys"}).Glob({"net*"})`. A file must match every part that is set. |
| Exact case | `.CaseSensitive()`. By default ASCII case is ignored. |
| Only the folder itself | `.recursive = false` |

Example: with `folder = "drivers"` and `Match::Ext({".sys"})`:

| Entry | Kept? | Why |
|---|---|---|
| `drivers/net.sys` | yes | |
| `Drivers\x64\NET.SYS` | yes | `\` counts as `/`; case is ignored |
| `drivers_old/net.sys` | no | folders match on whole names |
| `drivers/.sys` | no | a name needs a character before its extension |
| `drivers/x64/` | no | folders themselves are never returned |

## How it is checked (`src/engine/matcher.cc`)

The matcher is compiled once per request (`Matcher::Create`) and runs on raw entry names, cheapest checks first:

1. A name that ends in a separator is a folder entry and is rejected. Size 0 is not used for this, because empty files are real files.
2. Extensions: one 64-bit compare per extension (`MatchesExtension`, `src/engine/matcher.cc:90`). See [../performance/directory-filtering.md](../performance/directory-filtering.md).
3. The folder prefix, with `/` and `\` equal.
4. Without `recursive`, no separator may follow the folder.
5. Name globs and path globs, only for entries that passed all of the above (`src/engine/glob.cc`).

Case folding is ASCII only. Non-ASCII letters must match exactly.

## Names in legacy code pages

ZIP names may be code page 437 and CAB names code page 1252. When every pattern is ASCII, fbme matches the raw bytes directly: a byte of 0x80 or more can never equal an ASCII pattern byte, so the answer is the same. Only when a pattern has non-ASCII text are names converted to UTF-8 before matching (`Matcher::needs_utf8()`).
