<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Writing files fast

In folder mode, creating files costs far more than decoding them. fbme cuts the work per file and spends nothing on files it will not keep.

## Plan once, then write in parallel

All output paths of a window are planned on one thread before decoding (`PlanOutputPaths`, `src/engine/folder_output.cc`). Each path is checked once against a hash map whose keys are the paths with ASCII letters folded. Each new folder is created once, parents first, with one `mkdirat` each. The decoding threads then only open, write and close.

## Per file (`src/platform/out_file_posix.cc`, `src/platform/out_file_win.cc`)

- **Created right before it is decoded,** so a cancelled or skipped file never costs a decode.
- **Opened relative to the output folder's handle** (`openat`), so the kernel does not walk the whole absolute path each time.
- **Space reserved** for files of 8 MB or more (`F_PREALLOCATE`, `FileAllocationInfo`). It is only a hint: on APFS it made no measurable difference; it is meant for NTFS.
- **One write call per piece** (4 MB pieces).
- **Times and attributes** are set on the open handle (`futimens`, `fchmod`).
- **No flush** unless `durable` is set.

## Windows close trick

`CloseHandle` can block while antivirus software scans a new file. fbme hands handles to one background closer thread instead, the same trick rustup uses. `Extract` waits for every handle of the request before it returns, so the client can open the files at once.

## Measured

`fbme_bench zip_folder` on an Apple M4, memory input, 4 threads, APFS on the internal SSD:

| Benchmark | Result |
|---|---|
| 2,000 files × 64 KB, decode only (callback) | 19.5 ms (6.7 GB/s) |
| Same, written to an empty folder | 101 ms (1.3 GB/s), about 50 µs per file |
| Same, replacing the files of the previous run | 83 ms |
| 20,000 files × 4 KB, stored | 756 ms, about 38 µs per file |
| 1 file of 48 MB, decode only / written | 24.6 / 34.2 ms |

A plain C loop that only creates, writes and closes 20,000 files on the same volume needs 26–35 µs per file at best, and gets no faster above 2–4 threads. A profile of fbme shows almost all time in `openat`, `close`, `write` and `futimens`. That is why writes stay synchronous: an extra writer thread could only save the write time of one big file (about 10 of the 34 ms above).
