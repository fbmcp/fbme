<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Reading archives: few reads, no copies

fbme reads as little of an archive as it can, in as few calls as it can.

## Read only what is needed

- **Directories, not data.** Locations mode reads the end record, the central directory (ZIP) or file table (CAB), and the 30-byte local headers of the matching ZIP entries. It never reads file data. See [directory-filtering.md](directory-filtering.md).
- **CAB data blocks are skipped by header.** To find where a matched file's blocks are, fbme reads each 8-byte block header and jumps over the payload (`ReadCabDirectory`, `src/engine/cab_archive.cc`). It stops at the block where the last match ends.
- **Decoding stops after the last match.** A CAB folder job stops right after its last matched file. Blocks before the next needed file are skipped: stored blocks are not copied, and LZX frames are decoded without an output copy. (MSZIP blocks must still be decoded, because the next block may refer back to them.)

## Merged reads

- **Local headers** of ZIP matches are sorted by offset. Headers less than `IoOptions::coalesce_gap` (64 KB) apart share one read of at most 1 MB (`ReadZipDataOffsets`, `src/formats/zip.cc:282`).
- **File data** of neighbouring matches are grouped the same way: one read and one job per group, at most 4 MB (`kMaxGroupBytes`, `src/engine/zip_archive.cc:29`). Groups are made smaller on small archives, so every thread gets about four jobs.
- **CAB blocks** of a folder are read together, up to 1 MB at a time (`kReadAhead`, `src/engine/cab_archive.cc:34`).

## pread or memory map (`src/engine/source.cc`)

`Request::io.mode` picks how each input file is read:

| Mode | Behaviour |
|---|---|
| `kAuto` (default) | Map files of at least `map_threshold` (16 MB) on local volumes; `pread` otherwise. |
| `kRead` | Always `pread` (`ReadFile` on Windows). |
| `kMap` | Map every file on a local volume. |

- **Network shares and removable drives are never mapped** (`File::is_local()`, `src/platform/file.h`). A lost network drive under a map would crash the process, while a failed `pread` is just `kIo`. A failed map falls back to plain reads.
- **Small files use `pread`** because mapping and unmapping each one costs more than it saves, and plain reads turn I/O errors into statuses.
- **Zero copy.** Memory inputs and maps (on macOS) give a direct view of the bytes (`Source::View()`). Stored files are then handed to the callback straight from the archive, and directories are parsed in place.
- **Windows maps have no direct view.** Every read from a map goes through `GuardedCopy` (`src/platform/guarded.h`), a `memcpy` inside an SEH handler (`guarded_win.c`), so a page fault on a lost disk becomes `kIo` instead of a crash.

## Inner archives without a copy

An inner archive stored in one piece of its outer file becomes a slice of the outer source (`Source::Slice`). Its bytes are read through the outer source, and nothing is copied. See [../features/nested-archives.md](../features/nested-archives.md).

## Measured

On an Apple M4 with a warm file cache, `fbme_bench small_zips` (1,000 small ZIPs) measured 24 ms with `pread` and 22 ms with maps. `kAuto` still uses `pread` below 16 MB, for the reasons above. See [benchmarks.md](benchmarks.md).
