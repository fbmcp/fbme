<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Benchmarks

`bench/bench_main.cc` builds `fbme_bench`. It makes all its input in memory (generated text, ZIPs from `tests/zip_builder.h`, CABs from `tests/cab_builder.h`), so it needs no data files. Each benchmark runs several times and reports the median.

```sh
cmake --preset release && cmake --build --preset release
./build/release/bench/fbme_bench          # all benchmarks
./build/release/bench/fbme_bench zip      # only names containing "zip"
```

`Extract` needs a usable license (see [../features/licensing.md](../features/licensing.md)). The `release` preset includes the test key, so set `FBME_LICENSE` to the `valid_perpetual` token from `testdata/license/vectors.json` before running the request-level groups.

Output lines look like `name   time ms   GB/s   M items/s`. GB/s is bytes of output (or input, for readers) per second.

## What each group measures

| Group | Measures |
|---|---|
| `arena/` | Small allocations from an arena (items per second). |
| `bit_reader/` | Refill-and-read speed of the LSB and MSB-word bit readers. |
| `libdeflate/` | libdeflate inflate and CRC-32: the baseline. |
| `inflate/` | fbme's inflater, whole-buffer and streaming in 1 MB pieces, against libdeflate on the same data. |
| `thread_pool/` | Cost of many tiny `ParallelFor` batches. |
| `zip/` | Filtering a 100,000-entry central directory: no match, 5% matches with locations, folder + extension, and the same from a file with `pread`. |
| `zip_callback/` | Callback mode, 2,000 files × 64 KB: parallel, serial, 256 KB pieces, memory, `pread`, map. |
| `small_zips/` | 1,000 small ZIPs from disk, `pread` against map. |
| `zip_folder/` | Folder mode: 2,000 × 64 KB fresh and overwriting, 20,000 × 4 KB stored, one 48 MB file; each against decode-only. |
| `cab/` | One 24 MB CAB folder, stored, MSZIP and LZX (2 MB window, E8), one thread. |
| `nested/` | ZIP with a stored or deflated LZX CAB; CAB with a ZIP, streamed and materialized. |

## Reference numbers (Apple M4, 4 performance cores)

| Benchmark | Result |
|---|---|
| `zip/100k_entries_no_match` | 0.39 ms |
| `zip/100k_entries_5pct_locations` | 1.1 ms |
| `inflate/fbme_whole` vs `inflate/libdeflate`, text | 2.18 vs 2.10 GB/s |
| `libdeflate/crc32` | 65 GB/s |
| `zip_callback/memory_parallel` / `memory_serial` | 6.8 / 2.1 GB/s of output |
| `zip_callback/file_pread` / `file_mmap` | 6.2 / 6.5 GB/s |
| `small_zips/1000_pread` / `1000_mmap` | 24 / 22 ms |
| `cab/` stored / MSZIP / LZX | 37.6 / 1.19 / 0.43 GB/s |
| `nested/zip_with_stored_lzx_cab` / `zip_with_deflated_lzx_cab` | 0.53 / 0.54 GB/s |
| `nested/cab_with_zip_streamed` / `materialized` | 0.97 / 1.44 GB/s |

How to read them:
- Directory filtering is far below a millisecond per 100,000 entries, so locations mode is bound by I/O, not by fbme.
- Callback mode scales about 3× from one to four threads.
- Both ZIP-with-CAB cases are bound by the single LZX folder, which decodes on one thread.
- A materialized inner ZIP beats a streamed one, because its files then decode on all threads; streaming saves the memory of holding it whole.

These numbers were measured before the licensing check and the sliding archive window were added; they have not been re-measured since. Folder-mode numbers are in [folder-writes.md](folder-writes.md), PGO numbers in [pgo.md](pgo.md).
