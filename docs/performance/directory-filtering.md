<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Filtering the directory fast

A large archive can list 100,000 entries or more, and the client usually wants a few of them. fbme makes rejecting an entry as cheap as possible.

## Match while walking

fbme reads the ZIP central directory (or the CAB file table) once and runs the matcher on each entry as it walks it (`src/engine/zip_archive.cc`, `src/engine/cab_archive.cc`). An entry that does not match gets no record, no string copy and no name conversion. Only matches are decoded into records and get their local header read.

## Cheapest checks first (`src/engine/matcher.cc`)

The matcher runs on the raw name bytes, in this order: folder entries, extensions, the folder prefix, the recursion check, then globs. Globs run only on entries that passed everything else. Path globs with `**` use dynamic programming, so a pattern like `**a**a**b` cannot blow up exponentially (`src/engine/glob.cc`).

## The extension test is one 64-bit compare

For each extension, `Matcher::Create` precomputes three 64-bit words: the extension's bytes, right-aligned and lower-cased (`value`); a mask over its length (`length_mask`); and `0x20` at each position where the extension has a letter (`letter_mask`). The test is then (`src/engine/matcher.cc:96`):

```cpp
const uint64_t tail = LoadTail8(path, size);          // the name's last 8 bytes
if (((tail & e.length_mask) | e.letter_mask) != e.value) continue;
```

Example: for `.sys`, `NET.SYS` has the tail `.SYS` (`2E 53 59 53`). OR-ing `0x20` into the three letter positions gives `.sys` (`2E 73 79 73`), which equals `value`. The `.` gets no case bit, so `/sys` or `Nsys` can never match.

This is exact for ASCII: OR-ing `0x20` turns only `A`–`Z` into `a`–`z`, and no other byte becomes an ASCII letter. A test compares it with a plain suffix compare on 200,000 random and adversarial names, and the path fuzzer compares it with a slow version of the same rules. Extensions longer than 8 bytes compare the rest byte by byte.

## No name conversion for ASCII patterns

When every pattern is ASCII, raw CP437 and CP1252 names are matched as they are, because a byte of 0x80 or more can never equal an ASCII pattern byte. Names are converted to UTF-8 only for the records that are kept.

## Measured

`fbme_bench zip` on an Apple M4, a 100,000-entry central directory in memory:

| Benchmark | Result |
|---|---|
| `zip/100k_entries_no_match` | 0.39 ms |
| `zip/100k_entries_5pct_locations` (5,000 matches with locations) | 1.1 ms |
| `zip/100k_entries_5pct_pread_file` (same, read with `pread`) | 2.4 ms (2.9 ms with merged reads off) |

See [benchmarks.md](benchmarks.md) for how these were measured.
