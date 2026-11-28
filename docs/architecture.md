<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Architecture

This page explains how fbme works inside.

## The idea in one paragraph

A client sends one request: a list of archives, the archive kind to process, a sub-folder, and a file pattern. fbme reads only the archive directories, keeps only the entries that match, and decodes only those files. Memory is reserved once and reused. Work is spread over a few fast cores. Data flows through a chain of stages: **Source → Container → Codec → Checksum → Output**.

## Source layout

| Path | What it holds |
|---|---|
| `include/fbme/` | Public API: `fbme.h` (C++), `fbme_c.h` (C), `status.h` (`Status`, `Result<T>`), `export.h` |
| `src/core/` | Platform-independent building blocks: arena, slot ring, scratch planner, bit readers, caps, text (code pages, UTF-8, DOS time) |
| `src/platform/` | OS layer: virtual memory, files (reading and writing), CPU detection, thread pool, CPU governor, fair semaphore. `_posix.cc` and `_win.cc` hold the OS-specific code. |
| `src/codecs/` | Decoders and checksums: fbme's inflater (Deflate, Deflate64, streaming, MSZIP history), the LZX decoder, the libdeflate wrapper, CRC-32 |
| `src/formats/` | Archive structures: kind detection; ZIP end record / central directory / extras / local headers; CAB header / folders / files / data blocks and the block checksum |
| `src/engine/` | The request pipeline: Context, matcher and globs, sources, Extract and its scheduler, ZIP and CAB archives, the nested kinds and streamed inner ZIPs, entry names, file delivery (`FileSink`), folder output and output paths, scratch pool, Manifest |
| `src/capi/` | The C API over the C++ API |
| `third_party/libdeflate/` | Vendored libdeflate v1.26 (MIT), unmodified |
| `tests/`, `bench/`, `fuzz/` | GoogleTest unit tests, the benchmark harness, libFuzzer targets |

## How a request runs (`src/engine/extract.cc`)

1. **Compile the matcher once** from `folder`, `match` and `recursive`. An invalid pattern makes the whole Manifest carry `kInvalidArgument`.
2. **Locations mode: process each input archive as one job** on the Context's thread pool. Before opening an archive, the job takes a slot from the Context's **fair (FIFO) semaphore**. So no more than `max_open_archives` archives are open at once, across all requests and client threads.
3. **Callback and folder mode: process the archives in windows,** in input order. A window holds up to `max_active_archives` archives (one with `CallbackOptions::parallel = false`).
   - The window first takes all its slots at once: one open slot and one active slot per archive. Taking them all at once means two requests can never block each other while each holds half of what it needs.
   - It opens its archives and reads their directories in parallel (steps 4–6 below).
   - Folder mode then plans every output path (see *Folder output*).
   - Finally, the files of **all archives of the window go into one combined job list** (see *Decoding and delivery*). The biggest jobs start first, so threads stay busy across archive boundaries.
   - An archive not yet started when the request is stopped or cancelled gets one archive record, `kCancelled`.
3. **Detect the input's real kind** from its first 8 bytes: `PK\3\4` / `PK\5\6` means ZIP, `MSCF` plus a zero field means CAB. If neither matches, a valid ZIP end record at the end of the file still makes it a ZIP (a self-extracting `.exe`). The file extension is never used.
4. **Kind filter.** An input of the wrong kind gets one archive record, `kSkippedKindMismatch`. Unknown inputs get `kBadSignature`. The nested kinds then continue as in *Nested kinds* below.
5. **ZIP** (`src/engine/zip_archive.cc`): read the end record, read the central directory once, and **match while walking it**. Only matching entries are kept. Then read each match's 30-byte local header to find where its data start; nearby headers are fetched with one read.
6. **Callback and folder mode:** decode the matched files and hand them to the callback or write them (see *Decoding and delivery* and *Folder output* below).
7. **Merge** the per-archive results, in input order, into one Manifest.

## Matching (`src/engine/matcher.h`, `src/engine/glob.h`)

The checks run on raw entry names, cheapest first:

1. **Directory entries** (a trailing `/` or `\`) are rejected. A size of 0 is *not* used for this, because empty files are real files.
2. **Extension:** one 64-bit compare per extension.
   - We load the name's last 8 bytes as an integer, mask them to the extension's length, OR in the case bit (`0x20`) at the positions where the extension has a letter, and compare.
   - This is **exact for ASCII**: no other byte value turns into an ASCII letter that way. A test checks this against a plain suffix compare on 200,000 random and adversarial names.
   - Extensions longer than 8 bytes compare the rest byte by byte.
   - A name needs at least one character before the extension, so a file called just `.sys` has no extension.
3. **Folder prefix,** with `/` and `\` treated as equal, then a check that the folder really ends there. So `drivers/` never matches `drivers_old/`.
4. **Non-recursive:** no further separator after the folder.
5. **Globs** run only on entries that passed everything above.
   - Name globs use a greedy matcher with one backtrack point.
   - Path globs (with `**`) use dynamic programming, so patterns like `**a**a**b` can never blow up exponentially.

Case folding is ASCII-only. Non-ASCII letters must match exactly.

Names may be UTF-8 or code page 437. If every pattern is ASCII, raw bytes are matched directly: a byte ≥ 0x80 can never equal an ASCII pattern byte, so the result is the same. Only when a pattern contains non-ASCII text are CP437 names converted to UTF-8 before matching.

## ZIP (`src/formats/zip.h`)

- **End record:** we scan the last 64 KB + 42 bytes backwards for `PK\5\6`. A fake signature inside the archive comment fails the checks and the scan continues.
- **ZIP64:** when the ZIP64 locator sits right before the end record, the ZIP64 end record supplies the 64-bit counts and offsets. We look for it at its stored offset first, then directly before the locator.
- **Prepended data:** if the stored directory offset doesn't point at a `PK\1\2` signature, the directory is assumed to end right before the end record. The difference becomes `delta`, which is added to every stored offset.
- **Multi-disk** archives are rejected with `kUnsupported`.
- **Per matching entry:**
  - The ZIP64 extra (`0x0001`) replaces only the fields that are `0xFFFFFFFF`, in the fixed order: size, compressed size, offset, disk.
  - The Info-ZIP Unicode Path extra (`0x7075`) overrides a legacy name when its CRC matches.
  - Timestamps come from the NTFS extra (`0x000A`, UTC), then the extended timestamp (`0x5455`, UTC), then the DOS fields (local time, no time zone).
  - The AES extra (`0x9901`) marks the entry as encrypted and gives the real method.
  - The Unix mode comes from the high 16 bits of the external attributes when the creator was Unix or OS X.
- **Names** become UTF-8 with `/` separators and no leading separators. Invalid UTF-8 is replaced with U+FFFD, so the Manifest always holds valid UTF-8.
- **Local headers** are read in batches (`ReadZipDataOffsets`): sorted by offset, and headers less than `IoOptions::coalesce_gap` (64 KB) apart share one read of at most 1 MB. A source with a direct view (memory or a map) is parsed in place.
- **Location rules:**
  - stored and not encrypted → `kPhysicalRaw`, directly readable;
  - otherwise → `kPhysicalCompressed`.
  - The range must end before the central directory, and a stored entry's two sizes must agree; otherwise the record gets `kDirectoryMismatch`.
- **Overlapping data:** entries whose data ranges overlap (a zip-bomb trick) are flagged `kLimitExceeded` on the later entry.

## CAB (`src/formats/cab.h`, `src/engine/cab_archive.cc`)

A CAB is a header, a folder table, a file table, then the data blocks (CFDATA). A **folder** is one compressed stream; its files sit back to back in the decoded stream, at `uoffFolderStart`. Each data block decodes to at most 32 KB.

**Reading the directory** (`ReadCabDirectory`):
1. Read the first 36 bytes for `coffFiles`, then everything before it: header, reserve, the names of neighbouring cabinets, and the folder table. With a view (memory or a map) nothing is copied.
2. Read the file table. Its size is not stored, so fbme reads at most 16 + 257 bytes per entry.
3. **Match while walking it,** like ZIP. Names are UTF-8 when attribute `0x80` is set, else Windows code page 1252. That flag is removed from `attributes`.
4. Group the matches by folder and sort them by where they start in the folder.
5. **Walk the block headers** of each folder that holds a match, from its first block until the decoded output covers the end of the last match. Each step reads one 8-byte header; the payload in between is skipped.
6. **Locations:**
   - stored folder: the file's bytes are pieces of the block payloads → `kPhysicalRaw` for one piece, `kPhysicalExtents` for several;
   - MSZIP and LZX: `kLogicalInFolder`. All files of a folder share one array of block payload ranges in the arena; each file points at the part up to the block where it ends, and `logical_offset` says where it starts.
7. **Multi-cabinet sets:**
   - a file whose folder index is `0xFFFD`, `0xFFFE` or `0xFFFF` lives partly in another cabinet → `kMissingCabinet`;
   - if any file continues from the previous cabinet, folder 0 starts there, so all of folder 0 gets `kMissingCabinet`;
   - a block with `cbUncomp = 0` continues in the next cabinet; files that need it get `kMissingCabinet`.
8. Checks before decoding (`CheckCabFiles`): Quantum and unknown methods, and LZX windows outside 2^15–2^21 → `kUnsupported` (detail = `typeCompress`); whole-file delivery of a file above `max_whole_file` → `kLimitExceeded`, detail 2. In locations mode these files still get their location.

**Decoding: one job per folder** (`RunCabFolder`). A folder can only be entered at its start, so its job decodes it block by block and hands each matched file its bytes as they appear.
1. **Empty files** are delivered first; they need no data.
2. **Each block** is fetched and its checksum checked (see below). With a view it is read in place; otherwise neighbouring blocks are read together, up to 1 MB.
3. **The output goes into a buffer** `[32 KB history | piece | room for one block]`. The piece is 1 MB in whole-file delivery and about `chunk_size` otherwise (whole 32 KB blocks).
4. **When the piece is full,** its bytes go to every file that overlaps them, through the file's `FileSink`. The last 32 KB slide to the front as history.
5. **Blocks before the next needed file are not copied.** Stored blocks are skipped, and LZX frames are decoded with no output copy. MSZIP blocks are always decoded, because the next block may refer to them.
6. **The job stops right after the last matched file.** It also stops when every file is done, for example after `kSkipRestOfFile`.
7. **Whole-file delivery** of a file that spans several pieces collects it in its own buffer first, then hands it over in one call.

| Method | How a block becomes output |
|---|---|
| Stored | Copied as is; the payload size must equal the output size. |
| MSZIP | `CK`, then a complete Deflate stream that may refer to the previous 32 KB of output. fbme's inflater decodes it in place, after the history (`Inflater::DecodeWithHistory`). |
| LZX | The payloads are appended to one input buffer (the current block and the next one), and the LZX decoder decodes one frame of 32 KB. See *LZX* below. |

**Block checksums.** The checksum is an XOR of little-endian 32-bit words over the payload, then over the 4 bytes `cbData`/`cbUncomp`; the last 1–3 bytes are packed high byte first. fbme XORs two 64-bit words at a time. A checksum of 0 means "none". Tools disagree on whether the reserve bytes count, so both readings are accepted. A mismatch gives `kCabChecksumMismatch` to every file still waiting in that folder. `verify_crc = false` turns the check off.

**No file CRC.** CAB files have none: `crc32` and `compressed_size` are 0, and `FileSink` skips the CRC for CAB records.

## Decoding and delivery (`src/engine/zip_archive.cc`, `src/engine/file_sink.h`)

In callback and folder mode, each archive's matched files go through these steps:

1. **Checks before decoding.** Each check that fails sets the file's status, and the file is skipped:
   - encrypted → `kEncrypted`;
   - a method other than stored, Deflate or Deflate64 → `kUnsupported` (detail = the ZIP method number);
   - a file of 1 MB or more whose size ratio is above `Limits::max_ratio` → `kLimitExceeded`, detail 3;
   - whole-file delivery (callback mode) of a file larger than `Limits::max_whole_file` → `kLimitExceeded`, detail 2. By default that limit is the memory budget divided by the thread count, and at least 64 MB.
2. **Read groups.** Neighbouring files, in directory order, are grouped when the gap between them is at most `coalesce_gap`. Each group gets one read and one job.
   - A group is at most 4 MB, and smaller when the archive is small, so every thread gets several jobs.
   - The groups of all archives in a window form one list. With `parallel`, it is sorted largest first (the LPT rule), so no thread is left with a big job at the end.
   - A window with less than 1 MB of work runs on the calling thread, in order: waking the pool would cost more than it saves.
3. **One job per group** on the thread pool. Each job leases a **scratch** from the Context's pool: an arena, a libdeflate decompressor and an fbme inflater. The arena is rewound after every file and trimmed when it holds more than 64 MB, so after warm-up no job asks the OS for memory.
4. **Before each file:** a stopped or cancelled request makes the file `kCancelled`. The file's size is added to the request's total; going over `Limits::max_total_output` gives `kLimitExceeded`, detail 4.
5. **Decoding:**

   | File | How |
   |---|---|
   | Stored | The bytes as they are: a zero-copy view of the memory input or map, or the group's read buffer. A big file in chunked mode, read with `pread`, is read 1 MB at a time. |
   | Deflate, whole-file delivery or at most one chunk | libdeflate, straight into a buffer of the exact size |
   | Deflate64, whole-file delivery or at most one chunk | fbme's inflater, whole-buffer mode |
   | Deflate or Deflate64, chunked and bigger than one chunk | fbme's inflater, streaming. Memory stays fixed however big the file is. A big file read with `pread` is pulled 1 MB at a time. |

6. **`FileSink`** gets the decoded bytes in order and hands them to a *consumer*: the callback, or the folder writer.
   - It re-cuts them into `chunk_size` pieces, or one piece in whole-file mode.
   - It keeps a running CRC. **The piece that completes the file is handed over only after the CRC matched.** So `Chunk::last` always means "complete and good". A file whose CRC fails gets `kCrcMismatch` and never sees `last`. In whole-file mode its bytes are not handed over at all.
   - More bytes than the directory says → `kDirectoryMismatch`. Fewer → also `kDirectoryMismatch`.
   - **What the callback returns:**
     - `kContinue`.
     - `kSkipRestOfFile`: no more chunks of this file.
     - `kStopArchive`: no more files of this archive.
     - `kStopAll`: no more files at all.

     A file cut short gets `kCancelled` with detail 1. Files that never started get `kCancelled` with detail 0.
   - **Stopping is cooperative.** The stop flags are checked before each file and before each chunk. So after a stop, each thread finishes at most the piece it is working on.

`Request::cancel` (a `CancelToken`) sets the same stop from any thread. Copies of a token share one flag.

In folder mode, the sink cuts files into 4 MB pieces. Files up to 4 MB are decoded in one piece (libdeflate for Deflate). Bigger files are streamed with fbme's inflater, so memory stays fixed.

## Folder output (`src/engine/folder_output.h`, `src/engine/out_path.h`, `src/platform/out_file.h`)

Folder output runs in two steps per window.

**Step 1: plan, on one thread, in input order** (`PlanOutputPaths`).
1. **Build the path.** It is the record's path below the request folder (`kRelativeToFolder`), the same with the archive's folder name in front (`kPerArchive`), or just the file name (`kFlat`).
   - The archive's folder name is its input file name without the extension. Names are made unique across all inputs before the first window: `a`, `a (1)`, and so on.
2. **Clean the path** (`CleanOutputPath`). Empty and `.` parts are dropped. A `..` part, or a part longer than 255 bytes, gives `kPathRejected`.
   - On Windows these are rejected too: device names (`CON`, `NUL`, `COM1`… with or without an extension), control characters, `<>:"|?*`, and a trailing dot or space.
   - The Windows rules are a flag, so the tests run them on macOS too.
3. **Check for collisions.** Every planned path is kept in a hash map as a key with ASCII letters folded to lower case, because the default APFS and NTFS volumes ignore case. Each key is marked *file* or *folder*.
   - A folder on the way that is already a file → `kAlreadyExists`, detail 2.
   - The same path as an earlier file → `kAlreadyExists`, detail 1. With `kFlat` or `Overwrite::kRename` the file gets the first free `name (n).ext` instead.
   - Because this step runs in a fixed order, the Manifest never depends on thread timing. A test runs the same request 10 times at once and requires byte-identical JSON.
4. **Create the folders.** Each new folder is created once, parents first, with one `mkdirat` each.
   - If something that is not a real folder is already there (a file, or a symbolic link), its files get `kAlreadyExists` with detail 2.
   - Otherwise a failure gives its files the error (`kIo` with the OS error number).

**Step 2: write, on many threads** (`FolderWriter`, inside the decoding jobs).
1. **Create the file right before decoding it,** so a cancelled or skipped file never costs a decode.
   - On POSIX the file is opened relative to the output folder's handle (`openat`), so the kernel does not walk the whole absolute path each time.
   - On macOS `O_NOFOLLOW_ANY` refuses a symbolic link anywhere in the path. (macOS rejects it combined with `O_NOFOLLOW`, with `EINVAL`.)
2. **Apply the Overwrite policy:**

   | Policy | How |
   |---|---|
   | `kOverwrite` | `O_TRUNC`. A read-only file or a link is unlinked and created again, so a link's target is never written. |
   | `kSkip` | `O_EXCL`. If the name exists: `kAlreadyExists`, detail 0, and `disk_path` names the existing file. |
   | `kError` | Like `kSkip`, and the request stops. |
   | `kRename` | `O_EXCL`. If the name exists, the next free `name (n).ext` is taken from the shared hash map (under a lock) and tried again. |

3. **Reserve space** for files of 8 MB or more (`F_PREALLOCATE`, `FileAllocationInfo`). It is only a hint. On APFS it made no measurable difference; it is meant for NTFS.
4. **Write each piece** with one `write` / `WriteFile` call.
5. **Finish:**
   - set the modification time (`futimens`; `FileBasicInfo` on Windows). DOS times have no time zone, so they are read as local time of the machine (`mktime`);
   - set the permission bits from a Unix creator, masked to `0777`. A read-only DOS attribute without Unix bits gives `0444`. On Windows: the read-only, hidden and system attributes;
   - flush to the disk only if `durable` is set (`F_FULLFSYNC` on macOS, `FlushFileBuffers` on Windows).

   Time stamps and attributes are best effort: some volumes refuse them, and the file is still good.
6. **Any failure deletes the file:** a bad CRC, the wrong size, a cancel, or a write error. Its status says why, and its `disk_path` is empty.

**Windows close trick.** `CloseHandle` can block while antivirus software scans a new file. Handles therefore go to one background closer thread (the trick rustup uses). Before `Extract` returns, it waits until every handle of the request is closed, so the client can open its files at once. A file that fails is marked delete-on-close (`FileDispositionInfo`) before its handle goes to the closer.

## Nested kinds (`src/engine/nested.cc`, `src/engine/zip_stream.h`)

`kZipWithCab` matches files inside the CABs found in each ZIP, `kCabWithZip` the reverse, and `kCabWithCab` files inside the CABs found in each CAB. Nesting is exactly one level.

For each window of outer archives:

1. **Find the candidates.** The outer directories are read with a second matcher: `*.cab` / `*.zip` names below `inner_folder` (or, with `kMagicAll`, every file). With `kMagicAll`, compressed candidates are decoded just far enough to read 8 bytes, in one pass per outer archive.
2. **Take inner slots.** Candidates go in batches of at most `max_inner_archives`, and a batch takes that many slots of the Context's inner semaphore at once. Inner slots are separate from the outer ones, so nested requests cannot deadlock.
3. **Open each inner archive** in one of three ways:
   - **In place.** An inner archive stored in one piece of the outer file (a stored CAB in a ZIP, or a ZIP or CAB in one piece of a stored CAB folder) becomes a slice of the outer source. Nothing is copied. Its records' offsets are then **folded** into the outer file, so they are plain locations there.
   - **Decoded into memory** ("materialized"), up to `Limits::max_inner_archive`. Its size counts against `max_total_output`, so a small outer archive cannot hide a huge one. Its records become `kNested`: their ranges count from the start of the decoded inner archive.
   - **Streamed** (`kCabWithZip` with `InnerZipMode::kStream`, the default): see below.
4. **Check the magic.** A candidate that does not start like the inner kind is a file with a misleading name, and is dropped without a record.
5. **Read, plan and decode** each inner archive like a top-level one, with the request's matcher. In folder mode, its files go below `<archive folder>/<inner archive path>/`.
6. An outer archive with no inner archive gets one record, `kNoInnerArchive`.

### Streaming an inner ZIP out of a CAB folder

A ZIP's central directory is at its end. Every entry is also preceded by a local header with its name, method and (usually) sizes. So fbme reads the inner ZIP **front to back as its CAB folder decodes**, and never holds it whole.

- **Who drives.** The CAB folder decoder normally pushes bytes, but the Deflate decoder pulls them. So for a streamed ZIP the roles flip: the CAB folder job is stepped one block at a time (`FolderJob::Step`), and the ZIP reader pulls the next decoded piece when it needs one (`PieceSource`). A piece stays valid until the next step. Several inner ZIPs in one folder are read one after another from a single decode.
- **Per entry:** read the local header, match its name, then:
  - **No match:** skip its bytes. With flag bit 3 (sizes only in a data descriptor after the data), Deflate data are decoded without output to find their end.
  - **Match:** decode on the fly into the callback or the file, with the same decoders as plain ZIP files (libdeflate for whole buffers, fbme's inflater for pieces). Stored data pass through without a copy where they sit in one piece.
  - **Match with bit 3:** its size and CRC are known only afterwards, so it is decoded into memory first (at most `max_whole_file`), then delivered.
- **Data descriptors.** The signature is optional and the sizes are 4 or 8 bytes. fbme tries the forms in order and keeps the one whose compressed size equals what the decoder used. The decoder may have read a few bytes past its stream; the reader takes them back.
- **The directory decides.** At the end, the central directory and end records are read into memory and every delivered record is checked against them: name, local header offset, method, encryption, CRC and both sizes. A record that disagrees gets `kDirectoryMismatch`. In folder mode its file is deleted again; a callback has already seen the bytes. A wanted file that the directory lists but the stream did not show gets a `kDirectoryMismatch` record too. Records that pass take their attributes and time stamp from the directory, which has them in full.
- **Fallback.** Streaming gives up when the local headers cannot be followed: a Stored or encrypted entry with bit 3, an unknown signature, broken Deflate data with bit 3, or a directory that is not where the stream ended. The inner ZIP is then decoded into memory and read like any ZIP. The files delivered before that are checked against its directory and not delivered again.
- **Errors of the CAB folder** (a bad block checksum) fail the file being decoded, and the inner archive gets one archive record with that status. The files before it stay delivered.
- **Determinism.** Inner ZIPs in different CAB folders stream in parallel. In folder mode with the `kFlat` or `kRelativeToFolder` layout their files could collide, so they stream on one thread, which keeps the renames the same on every run.

## Manifest (`include/fbme/fbme.h`, `src/engine/manifest.cc`)

- **Records** come in input order, then in central-directory order. Archive-level records (`RecordType::kArchive`) report inputs that were skipped or failed as a whole.
- **Strings and ranges live in the per-archive arenas,** which the Manifest takes over when it is built, so nothing is copied.
  - Every string is NUL-terminated, so the C API can hand out `const char*` without converting.
  - The folder is stored separately, because it is a prefix of the path, not a suffix.
- **Lookups:** `Find(path)` and `ForArchive(source_file)` use hash maps built once with the Manifest. When a path appears twice, the first record wins.
- **Export:** JSON (`"manifest_version": 1`) and CSV. In CSV, several ranges are joined with `;` so each record stays one row. `disk_path` was added in phase 4: in JSON as a new field, in CSV as the last column.

## C API (`include/fbme/fbme_c.h`)

- Folder mode: `FBME_OUTPUT_FOLDER`, with `output_dir`, `folder_layout`, `overwrite`, `skip_timestamps`, `skip_attributes` and `durable` at the end of `fbme_request`, and `disk_path` at the end of `fbme_file_record`. Zero values give the C++ defaults; `static_assert`s keep the C and C++ enum values equal.

- **Opaque handles:** `fbme_context`, `fbme_manifest`.
- **Every struct starts with a `size` field.** We read or write only `min(caller size, our size)` bytes, so older and newer callers both keep working when fields are added.
- **Status codes** have the same numbers as `fbme::StatusCode`.
- The header is compiled as C in the tests (`tests/capi_smoke.c`), which proves it is valid C.

## Errors

The library never throws. Every operation that can fail returns a `Status` (a code plus a detail value) or a `Result<T>` (a value or a `Status`). For `kIo`, the detail value is the OS error number. The core is built with `-fno-exceptions -fno-rtti`.

## Memory

### Arena (`src/core/arena.h`)
An arena reserves a large range of virtual addresses once. It commits real memory only as allocations reach it, in steps of 256 KB. Allocating is a pointer bump: one add, one compare.

- **Pointers never move**, so tables can grow without copying.
- **Freeing is done in bulk.** `GetMark()` / `Rewind(mark)` frees everything allocated after a point, and `Reset()` frees everything. Committed pages are kept for reuse, and `Trim()` gives them back to the OS.
- **If the reservation runs out, the arena chains another block** instead of failing. Each new block is at least as big as all earlier ones together. `stats().chained_blocks` counts these, so a caller can tell when its size hint was too small. A hint never affects correctness.
- **Fresh pages come from the OS already zeroed**, so large buffers are never zero-filled by fbme.

Each arena belongs to one archive or one worker thread, so it has no locks.

### Rotating output slots (`src/core/slot_ring.h`)
This is borrowed from llama.cpp's rotating scratch buffers. A worker owns a ring of up to 8 equal slots. Each slot is 64-byte aligned and has 64 bytes of slack on each side, so decoders can use wide loads and stores without bounds checks.

- While the worker fills one slot, earlier slots can be written to disk or read by a callback on another thread.
- A slot moves through `kFree → kFilling → kReady → kConsuming → kFree`.
- Slots are used in strict ring order. So when the next slot is still busy, it is also the oldest one handed off. The worker can then claim it (`ClaimOldest`) and finish the pending work itself instead of waiting.

### Scratch planner (`src/core/scratch_plan.h`)
This works like ggml's graph allocator. A job type lists its temporary buffers and the steps during which each one is alive. The planner gives each buffer a fixed offset in one region. Buffers whose lifetimes don't overlap share the same bytes. It places the largest buffers first, each at the lowest offset that doesn't collide with a buffer alive at the same time. The plan is built once per job type and reused.

## I/O (`src/platform/file.h`)
- **`File`:** positioned reads (`pread` / `ReadFile` with an offset) that are safe to use from several threads at once. An I/O error comes back as `kIo` with the OS error number.
- **`File::is_local()`:** false for network shares and removable drives.
  - macOS: `MNT_LOCAL` / `MNT_REMOVABLE`.
  - Windows: `FileRemoteProtocolInfo` plus `GetDriveType`.
- **`MappedFile`:** a read-only map of a whole file, with `Advise` (madvise) and `Prefetch` (`MADV_WILLNEED` / `PrefetchVirtualMemory`).
- **Windows paths** are converted from UTF-8 to UTF-16, and absolute paths get the `\\?\` prefix, so paths longer than 260 characters work.

### Choosing reads or maps (`src/engine/source.h`)
`Request::io.mode` picks how each input file is read:

| Mode | Behaviour |
|---|---|
| `kAuto` (default) | Map files of at least `map_threshold` (16 MB) on local volumes; `pread` otherwise |
| `kRead` | Always `pread` / `ReadFile` |
| `kMap` | Map every file on a local volume |

- **Network shares and removable drives are never mapped,** whatever the mode. A failed map falls back to plain reads.
- `Source::View()` gives a zero-copy view of memory inputs and of maps. On macOS a map has a view.
- **On Windows a map has no view.** All reads go through `GuardedCopy` (`src/platform/guarded.h`), which runs `memcpy` inside an SEH handler (`guarded_win.c`). So a lost disk or network share becomes `kIo` instead of `EXCEPTION_IN_PAGE_ERROR`, which would crash the client.
- **macOS has no per-thread way to catch SIGBUS.** That is why maps are only used on local volumes there. Truncating an archive while fbme reads it is still undefined.

## Threads

### Caps (`src/core/caps.h`)
More threads or more open archives stop helping past a small number, so every count is capped. Values above a hard maximum are clamped, never rejected.

| Setting | Default | Hard maximum |
|---|---|---|
| Threads | performance cores, at most 8 (Apple M4: 4) | 16 |
| Open archives | 8 | 16 |
| Archives being decoded | 4 | 8, and never more than the open archives |
| Inner archives held | 4 | 8 |

### Thread pool (`src/platform/thread_pool.h`)
- **`ParallelFor(count, fn)`** runs `fn(0..count-1)`.
  - Jobs are handed out with one atomic counter, so there is no locked queue on the hot path.
  - **The calling thread runs jobs too** ("caller runs"), and the call returns when all jobs are done.
- **`parallelism`** counts the caller. The pool starts `parallelism - 1` threads, so `1` means "run on the calling thread, no pool".
- **Several client threads may call it at once.** Workers serve the oldest batch first. Nested calls from inside a job work and don't deadlock.
- **Idle workers spin briefly (~20–50 µs), then sleep** on an atomic wait. Streams of short batches therefore don't pay a thread wake-up each time.
- **Lifetime rule:** a batch lives on the caller's stack. A worker's last touch of a batch is one atomic decrement. All waiting and waking uses counters that belong to the pool, so a worker never touches a batch after the caller may have returned.

### CPU limit (`src/core/caps.h`, `src/platform/cpu_governor.h`)
`ContextOptions::max_cpu_percent` works in two steps:
1. **Fewer threads.** `ApplyCpuLimit` lowers the thread count to `ceil(logical cores × percent / 100)`, the caller included.
2. **Pacing.** The thread count alone overshoots: 90% of 4 cores is 3.6 cores, but only 3 or 4 threads can run. So the pool shares a credit of CPU time between its threads:
   - The credit grows with wall time at 3.6 core-seconds per second, up to 100 ms worth. So idle time can't be saved up for a long burst.
   - Each job's run time is taken from the credit. A thread that finds the credit below zero sleeps until it is back at zero.
   - Jobs are file groups of at most 4 MB, so the pauses are short, with no checks inside the decoders.
   - Run time is wall time around each job, measured with a steady clock, the same on every OS. Time a job spends waiting (I/O, page faults) counts as busy, so the real CPU use can only be lower than the limit.

At 100% the pool has no governor, so the default path is unchanged. fbmp uses the same governor (`fbmp/src/platform/cpu_governor.h`). On the 1,000-archive test (Apple M4, 10 logical cores, whole-file callbacks into fbmp), a 36% limit (3.6 cores) gave 3.62 busy cores and 6.1 s instead of 5.7 s. A 15% limit gave 1.51 busy cores.

### CPU detection (`src/platform/cpu.h`)
CPU features and core counts are detected once.
- **Apple Silicon:** NEON, CRC32 and PMULL, plus performance and efficiency core counts from `hw.perflevel0/1`.
- **Windows x86-64:** SSE4.2, PCLMUL, AVX2, BMI2, VPCLMULQDQ and AVX-512 via `cpuid`/`xgetbv`. Performance cores come from `EfficiencyClass`, counting physical cores, not hyper-threads.

## Bit readers (`src/core/bit_reader.h`)
Two readers share one design: a 64-bit bit buffer with a refill that has no branches.

| Reader | Format | Bit order | Refill | Guaranteed bits after refill |
|---|---|---|---|---|
| `LsbBitReader` | Deflate, MSZIP | least significant bit of each byte first | one unaligned 8-byte load | 56 |
| `MsbWordBitReader` | LZX | most significant bit of each 16-bit little-endian word first | two words per 4-byte load, halves swapped | 32 |

- `CanRefillFast()` tells a decoder when it may use the unchecked fast refill. Near the end, `RefillSafe()` reads byte by byte (or word by word).
- Past the end of the input, both readers feed zero bits and count them. A decoder checks `IsOverrun()` once at the end instead of on every read.
- `AlignToByte()` / `AlignToWord()` plus `BytePosition()` and `Seek()` support stored blocks (Deflate) and uncompressed blocks (LZX).

## Decoders (`src/codecs/`)

| Data | Decoder |
|---|---|
| Standard Deflate that fits in one buffer | libdeflate, writing straight into the output buffer (`deflate.h`) |
| Deflate64, and streaming Deflate | fbme's inflater (`inflate.h`) |
| MSZIP | fbme's inflater, whole-buffer mode with 32 KB of history before the output (`DecodeWithHistory`) |
| LZX | fbme's LZX decoder (`lzx.h`) |
| CRC-32 | libdeflate's kernels: ARMv8 CRC32 + PMULL, x86 PCLMULQDQ / VPCLMULQDQ, picked at runtime (`crc32.h`) |

### fbme's inflater
- **Two modes:**
  - **Whole-buffer:** decodes into the final buffer, which must be exactly the file's size.
  - **Streaming:** pulls input pieces with a callback and pushes output pieces with another. It keeps a sliding buffer `[64 KB history | chunk | 65,602 bytes of slack]`. When the chunk is full, the new bytes are pushed out and the last 64 KB move to the front. Matches never wrap around, so the copy loops have no ring arithmetic.
- **Deflate64:**
  - 64 KB window;
  - length code 285 is 3 + 16 extra bits (up to 65,538);
  - distance codes 30 and 31 reach 65,536.
- **Huffman tables** follow zlib's layout: an 11-bit litlen table and an 8-bit offset table, with subtables for longer codes. One 32-bit entry holds the symbol, its codeword length and its extra-bit count. So a symbol and its extra bits are consumed with a single shift.
- **The fast loop** runs while at least 32 input bytes and 320 output bytes of room remain, with no bounds checks. It borrows libdeflate's tricks:
  - It decodes up to three literals per refill.
  - It preloads the next table entry before the match copy, so the table lookup overlaps the copy.
  - It subtracts whole entries from the bit count, since only the low byte matters.
  - It copies the first 32 or 40 bytes of a match unconditionally.
  - A careful loop handles the rest one symbol at a time, with every check.
- **Same verdicts as libdeflate.** fbme's inflater accepts exactly what libdeflate accepts:
  - the same incomplete codes (an empty code, or a single 1-bit codeword);
  - litlen symbols 286/287 read as length 258;
  - in plain Deflate, distance symbols 30/31 repeat code 29.

  A test feeds 12,000 corrupted streams to both decoders and requires the same verdict and the same bytes.
- **Errors:**
  - bad code lengths → `kBadHuffmanTable`;
  - other bad data → `kCorruptData`;
  - input that ends early → `kTruncated`;
  - output of the wrong size → `kDirectoryMismatch`.

### LZX (`src/codecs/lzx.h`)
LZX is LZ77 with Huffman codes over a window of 32 KB to 2 MB. Output comes in frames of 32 KB, one per CAB data block. Trees, repeat offsets and the window carry over from frame to frame, so a folder is always decoded from its start. fbme follows libmspack's reading of the format, which is what real CABs are tested against:

- **Stream start:** 1 bit for E8 translation; if set, 32 bits of translation size (high 16 bits first).
- **Blocks:** 3 bits of type (verbatim, aligned offset, uncompressed) and **24 bits of size** (16 high bits, then 8 low bits). The 1-bit size form belongs to LZX DELTA and WIM, not CAB.
- **Trees:**
  - the main tree has 256 literals plus 8 symbols per position slot (30–50 slots, by window size), the length tree 249 symbols, the aligned tree 8;
  - main and length lengths are sent as differences mod 17 from the previous block's, through a 20-symbol pre-tree with run codes 17 (4–19 zeros), 18 (20–51 zeros) and 19 (4–5 equal values). Runs may spill past the end of a range, as in libmspack, and the spilled values serve as the base of the next range;
  - a tree must be complete or have no symbols at all; anything else is `kBadHuffmanTable`.
- **Huffman tables:** read most significant bit first, so one primary table indexed by the next 8–12 bits, plus second-level tables for codes up to 16 bits.
- **Matches:** position slots 0–2 reuse R0/R1/R2 (swapping as they go); slot 3 is offset 1; others add up to 17 extra bits. In aligned blocks, the low 3 bits of offsets with 3 or more extra bits come from the aligned tree. Lengths 2–257.
- **Bounds:** a match must end inside its block and its frame, and must not point before the start of the stream or farther back than the window. Copies wrap around the window with a mask. They copy exactly the match length, because the bytes after the match are the oldest history.
- **Uncompressed blocks:** skip to the next 16-bit boundary (a whole 16 bits if already on one), read R0/R1/R2 (12 bytes), then the raw bytes, then a pad byte if the size is odd.
- **After each frame** the bit stream skips to the next 16-bit boundary. The decoder reports where the next frame starts, and a test checks that this is exactly where the encoder cut the frame.
- **E8 translation:** the compressor turns the relative targets of x86 CALLs (0xE8) into absolute ones. The decoder turns them back on a **copy** of the frame, never in the window, since later matches refer to the untranslated bytes. Only the first 32,768 frames are translated, never the last 10 bytes of a frame, and only from the first block that could hold byte 0xE8 (its main tree has a code for it, or it is uncompressed). The scan for 0xE8 uses `memchr`.

The vendored libdeflate is built in two parts:
- **`fbme_libdeflate`** (decompression + CRC-32) ships inside fbme;
- **`fbme_libdeflate_compress`** is used only by tests and benchmarks to make input data.

## Profile-guided optimisation (`cmake/Pgo.cmake`)

`FBME_PGO=generate` builds with instrumentation, and the `pgo-train` target runs `fbme_bench` as the training workload. `FBME_PGO=use` builds with the merged profile. The presets `pgo-gen` and `pgo-use` set both up. Clang uses its own front-end instrumentation (`-fprofile-instr-generate`), GCC uses `-fprofile-generate`, and MSVC uses `/GENPROFILE` and `/USEPROFILE`. Only the clang path has been run.

The training workload covers every decoder and output mode. It is synthetic, so it does not teach the compiler about one customer's archives. Code it never reaches, such as error paths and the Windows files, is optimised as if there were no profile.

## Allowed exceptions to the Google style guide
- In hot kernels: SIMD intrinsics, `FBME_ALWAYS_INLINE`, and `FBME_LIKELY`/`FBME_UNLIKELY` (`__builtin_expect`), all in `src/core/compiler.h`.
- `__try/__except` in the one Windows SEH file, `src/platform/guarded_win.c`.
- Vendored libdeflate keeps its own C style and is excluded from formatting and lint.
- Small, documented `NOLINT`s:
  - implicit `Result<T>` constructors, so code can `return value;` / `return status;`;
  - unchecked `Result<T>::value()`, where checking is the caller's contract.

## Testing

- **Unit tests** (GoogleTest) cover each building block.
- **ZIP edge cases** are built in memory by `tests/zip_builder.h`: ZIP64, prepended data, CP437 / UTF-8 / Unicode Path names, extras, overlapping entries, wrong CRCs and sizes, Deflate64 entries, and broken archives.
- **Inflater:** `tests/inflate_test.cc` checks it against libdeflate at every compression level, with input and output split at random sizes, at every truncation point, and with 12,000 corrupted streams.
  - No Deflate64 encoder is available, so `tests/deflate_writer.h` makes Deflate64 streams itself: fixed, dynamic and stored blocks, long matches and far distances. Its plain-Deflate output is checked by libdeflate first.
- **Folder mode:** `tests/extract_folder_test.cc` covers:
  - the three layouts, and numbered names for archives and files;
  - all four Overwrite policies, including a read-only file and a symbolic link that must be replaced, not written through;
  - duplicate paths, paths that differ only in case, and a file in the way of a folder;
  - `..` names, and a symbolic link to another folder inside the output folder;
  - bad CRCs and wrong sizes, which must leave no file behind;
  - time stamps (UTC and DOS local time) and permission bits (setuid dropped);
  - files bigger than one 4 MB piece, from memory, `pread` and map inputs;
  - the output limit, cancellation, invalid requests and the C API;
  - the same request run 10 times at once, which must give byte-identical JSON.

  `tests/out_path_test.cc` checks the path rules, including the Windows ones. `tests/fair_semaphore_test.cc` checks that taking several slots at once never goes over the count.
- **CAB:**
  - No CAB tool ships on macOS, so `tests/cab_builder.h` makes CABs in memory: stored, MSZIP and LZX folders, reserve fields, checksums, UTF-8 and CP1252 names, and multi-cabinet markers.
  - `tests/lzx_writer.h` is a small LZX encoder for the tests: verbatim, aligned and uncompressed blocks, blocks that span frames, every pre-tree code, repeat offsets, offsets with 17 extra bits, window wrap-around, and E8 translation. A check confirms it really uses 1.5 MB offsets and changes E8 operands.
  - `tests/lzx_test.cc` decodes its output for every window size and block type, with odd block sizes, tiny and exact frame sizes, and 3,000 damaged or truncated streams.
  - `tests/extract_cab_test.cc` covers all three outputs for every method; several folders; reserves; names, attributes and time stamps; checksums on, off and wrong; decoding that stops before damage after the last match; stop and cancel; Quantum and bad windows; multi-cabinet parts; 400 damaged CABs; and big files in whole and chunked delivery.
  - `testdata/cab/` holds CABs written by `fbme_make_cab_fixtures`. They seed the CAB fuzzer.
  - **Independent check:** `tests/tools/verify_cab.py` extracts every fixture with `cabextract` (libmspack, a separate MSZIP and LZX decoder) and with fbme, and requires identical trees. It runs as the ctest `CabextractVerifyCab` only when `cabextract` is installed.
- **Callback mode:** `tests/extract_callback_test.cc` covers:
  - whole and chunked delivery;
  - serial order;
  - every `CallbackAction` and `CancelToken`;
  - wrong CRCs and sizes, encrypted files and unsupported methods;
  - all limits;
  - memory, `pread` and map inputs;
  - 8 client threads sharing one Context.
- **Nested kinds:** `tests/extract_nested_test.cc` covers stored and deflated CABs in ZIPs, CAB-with-ZIP, CABs in CABs (in place and decoded), folded and nested locations (decoded and checked by the test), finding inner archives by name and by magic, inner archives that fail, the output limit, more inner archives than `max_inner_archives`, folder output and the C API.
- **Streamed inner ZIPs:** `tests/zip_stream_test.cc` requires the same files, statuses, sizes, CRCs, locations, attributes and times as the materialized path. It covers:
  - stored, Deflate and Deflate64 entries, empty files, data descriptors with and without signature, files much bigger than one piece, and three inner ZIPs in two CAB folders;
  - Stored, MSZIP and LZX folders, in whole-file, small-chunk and serial delivery;
  - locations, decoded and CRC-checked from the inner ZIP;
  - local headers that lie (another name, a hidden file, a wrong CRC), including the deleted file in folder mode;
  - the fallback, with no file delivered twice;
  - a damaged CAB block mid-stream, `kStopAll`, a fake `.zip`, an inner ZIP bigger than `max_inner_archive`, and folder layouts.
- **Real fixtures** made by Info-ZIP and Python are in `testdata/zip/`. `make_fixtures.py` regenerates them.
- **Independent check:** `tests/tools/verify_locations.py` computes the expected matches with Python's `zipfile`. It runs as the ctest `PythonVerifyZip`. For each query:
  - **Locations:** it reads every reported byte range straight from the archive, decodes it with `zlib`, and compares the CRC.
  - **Callback mode (whole files and 4 KB chunks):** it compares every delivered file byte for byte with `zipfile.read()`.
  - **Folder mode:** every `disk_path` must be in the expected place and hold exactly `zipfile.read()`, and no other file may exist under the output folder.
- **Fuzzing** (`fuzz/`, preset `fuzz`). Every target runs with AddressSanitizer and UndefinedBehaviorSanitizer, and aborts on any broken rule:
  - `fbme_inflate_fuzzer` checks the inflater against libdeflate, and streaming against whole-buffer decoding.
  - `fbme_lzx_fuzzer` decodes the same LZX stream twice, once skipping frames as a CAB folder job does. Both runs must give the same statuses and the same bytes.
  - `fbme_zip_fuzzer` runs whole requests (locations, whole files, chunks) on arbitrary input, also as the outer archive of `kZipWithCab`. It checks that ranges stay inside the input, and that every file reported OK arrived complete with the right CRC.
  - `fbme_cab_fuzzer` does the same for kind `kCab`. CAB has no CRC, so it checks that every file reported OK arrived exactly once and complete. It also runs `kCabWithCab`. For `kCabWithZip` it runs both inner ZIP modes: every file that streaming reports OK must also be OK, with the same size and CRC, when the inner ZIP is decoded into memory.
  - `fbme_path_fuzzer` checks output path cleaning (a path that passes is relative, made of safe parts, and stays the same when cleaned again). It also checks the matcher's fast path against a slow, plain version of the same rules, so the fast path can never reject a true match.
  - `fbme_make_seeds` writes seed inputs with the test writers. These include CABs that hold ZIPs with data descriptors, lying local headers, and Stored entries with bit 3. Random bytes would almost never form such inputs.
  - On macOS the targets are compiled with Apple clang's coverage flags and linked with Homebrew LLVM's libFuzzer runtime.
  - **First campaign** (phase 7, 10 minutes per target on an M4): 3.2M ZIP runs, 0.65M CAB runs (two rounds), 2.6M inflate runs, 1.2M path runs, and 1.6M LZX runs after the fix. It found one bug: an LZX tree with no codes (all lengths zero) made `LzxHuffman::Decode` follow its empty entries as a link into a second-level table, reading up to 256 KB past the table. A crafted CAB could trigger it. It is fixed, and `LzxTest.EmptyTreeFailsCleanly` keeps it fixed.
- **Continuous integration and release** (`.github/workflows/release.yml`, which calls `.github/workflows/ci.yml`):
  - only a pushed `vX.Y.Z` tag starts them; branches and pull requests run nothing;
  - the tag must match the version in `CMakeLists.txt`, or the run stops before any build;
  - CI runs format and lint checks, the tests in `release`, `asan` and `tsan` on macOS (with `cabextract`), the tests in both Windows presets, and one minute of each fuzz target, keeping the fuzz corpus between runs in the Actions cache.
  - if CI passes, the macOS and Windows packages are built and tested, then published as a GitHub release with a `SHA256SUMS.txt`.
- **Sanitizers:**
  - The `asan` preset runs AddressSanitizer + UndefinedBehaviorSanitizer. The `vptr` check is off, since it needs RTTI and the library is built without it.
  - The `tsan` preset runs ThreadSanitizer.

## Measured (Apple M4, 4 performance cores, `fbme_bench`)

| Benchmark | Result | Plan target |
|---|---|---|
| Filter a 100,000-entry central directory, no matches (memory) | 0.39 ms | ~2 ms |
| Same, with 5,000 matches and their locations (memory) | 1.1 ms | < 5 ms |
| Same, from a file read with `pread` | 2.4 ms (2.9 ms with merged reads turned off) | < 5 ms |
| fbme inflater vs libdeflate, text (ratio 4.8) | 2.18 vs 2.10 GB/s (104%) | ≥ 85% |
| fbme inflater vs libdeflate, text with 25% random blocks | 1.07 vs 1.13 GB/s (95%) | ≥ 85% |
| fbme inflater, streaming in 1 MB pieces | same as whole-buffer | |
| CRC-32 | 65 GB/s | ≥ 15 GB/s |
| Callback mode, 2,000 files × 64 KB, 4 threads (memory) | 6.8 GB/s of output (serial: 2.1 GB/s) | |
| Same archive as a file, `pread` / map | 6.2 / 6.5 GB/s | |
| 1,000 small ZIPs (8 files each), `pread` / map | 24 / 22 ms | `pread` faster |

**Folder output** (`zip_folder/*`, memory input, 4 threads, APFS on the internal SSD, each run into an empty folder):

| Benchmark | Result |
|---|---|
| 2,000 files × 64 KB, decode only (callback) | 19.5 ms (6.7 GB/s) |
| Same, written to a folder | 101 ms (1.3 GB/s), about 50 µs per file |
| Same, replacing the files of the previous run | 83 ms |
| 20,000 files × 4 KB, stored | 756 ms, about 38 µs per file |
| 1 file of 48 MB, decode only / written | 24.6 / 34.2 ms |

Creating files is the limit, not decoding. A plain C loop that only creates, writes and closes 20,000 files on the same volume needs 26–35 µs per file at best, and gets no faster above 2–4 threads. A profile of fbme shows almost all time in `openat`, `close`, `write` and `futimens`, and almost none in fbme's own code.

**CAB** (`cab/*`, one folder of 24 MB of text and x86-like code, from memory, so one thread):

| Folder method | Output speed |
|---|---|
| Stored | 37.6 GB/s (copy and checksum) |
| MSZIP | 1.19 GB/s |
| LZX, 2 MB window, E8 | 0.43 GB/s |

**Nested kinds** (`nested/*`, 24 MB of matched files in 24 files, from memory):

| Benchmark | Output speed |
|---|---|
| ZIP with a stored LZX CAB (read in place) | 0.53 GB/s |
| ZIP with a deflated LZX CAB (decoded into memory) | 0.54 GB/s |
| CAB (MSZIP) with a ZIP of deflated files, streamed | 0.97 GB/s |
| Same, materialized | 1.44 GB/s |

Both ZipWithCab cases are bound by the single LZX folder. Streaming a CAB-with-ZIP decodes the CAB folder and then each inner file on one thread. Materializing decodes the folder on one thread too, but then spreads the inner files over all cores. That is faster when the inner ZIP fits in memory, at the cost of holding it whole.

**Profile-guided optimisation** (`pgo-use` vs `release`, two runs each, same machine):

| Benchmark | `release` | `pgo-use` |
|---|---|---|
| Filter a 100,000-entry directory, folder + extension | 0.585 ms | 0.533 ms (−9%) |
| Callback mode, 2,000 files × 64 KB, 4 threads | 8.0 GB/s | 8.2 GB/s |
| fbme inflater, text | 2.18 GB/s | 2.17 GB/s |
| CAB, MSZIP / LZX | 1.20 / 0.43 GB/s | 1.20 / 0.43 GB/s |
| CAB with ZIP, streamed / materialized | 1.01 / 1.52 GB/s | 1.00 / 1.51 GB/s |

PGO helps the branchy directory and matcher code a little. The decoders do not change, because their hot loops already have hand-placed `FBME_LIKELY`/`FBME_UNLIKELY` hints and inlining. Folder output varies too much from run to run (70–91 ms) to show a difference.

The plan's LZX target is "at least 2× libmspack". libmspack is not available on this machine, so that comparison is still open.

With a warm file cache on macOS, maps were about 9% faster than `pread` for the small ZIPs, so that plan target is not met. `kAuto` still uses `pread` below 16 MB. Plain reads turn a lost drive into an error instead of a crash, and they don't need a map and unmap per archive.

## Known limits
- The Windows code (`*_win.cc`, `guarded_win.c`, the MSVC flags and presets) is written but has **not been compiled or run** yet. The CI workflow has Windows jobs for both presets, but they have not run yet, because nothing has been pushed since the workflow was added. Expect the first run to need fixes. The same holds for the CI workflow itself, and for the GCC and MSVC branches of `cmake/Pgo.cmake`.
- **The plan's I/O fault test** (a disk image detached mid-request, a share disconnected on Windows) is not automated. The Windows fault handler (`src/platform/guarded.h`) has never run, and on macOS maps are only used on local volumes (see *I/O*).
- **Deflate64** is tested only with streams from fbme's own test encoder. No ZIP made by another Deflate64 tool (Windows Explorer, 7-Zip) has been tested yet.
- **MSZIP** was also checked once, by hand, on a real CAB made by a Windows tool (10.8 MB, 2 folders, 333 blocks, all with checksums; not in the repo). Every checksum matched, and both files were byte-identical to an independent decode with Python's `zlib` (each block with the previous 32 KB as `zdict`).
- **LZX** is tested only with CABs from fbme's own test writer, which follows libmspack's reading of the format. Until the `cabextract` check runs (`brew install cabextract`) or a real LZX CAB (Windows `makecab`, LZX:21) has been decoded, an error shared by the test encoder and the decoder would go unnoticed.
- **Multi-cabinet sets are not joined.** Files fully inside one cabinet of a set work; files that continue into another cabinet get `kMissingCabinet`, even when all parts are in the request.
- **Quantum** is not supported (`kUnsupported`).
- **A deflated CAB in a ZIP is always decoded into memory.** One bigger than `max_inner_archive` gets `kLimitExceeded` (detail 5). The plan's streaming chain (inflate → CAB → MSZIP/LZX, front to back) is not built: CAB reading needs random access to the folders.
- **A streamed inner ZIP decodes on one thread** (see *Measured*), and a matched entry with a data descriptor is held in memory whole (at most `max_whole_file`, else `kLimitExceeded` detail 2).
- **Streamed files in folder mode** get their time stamp from the local header. When only the central directory has the extended time stamp, the file on disk keeps the DOS time; the Manifest shows the directory's. Attributes from the directory are not applied to the files either, since local headers have none.
- **A fallback after a broken entry** delivers that entry again in full, even if the callback had already seen part of it.
- **The LZX decoder has no fast loop yet:** it refills its bit buffer before every symbol. It reaches 0.43 GB/s.
- **Scheduling is per window:** the windows of a request run one after another. A window's threads wait at its end for its biggest job, so a window with one huge file and many small ones leaves threads idle near its end.
- **Writes are synchronous.** The decoding thread writes each piece itself. The plan's rotating output slots, where a writer thread writes piece N while piece N+1 is decoded, are built (`src/core/slot_ring.h`) but not used. The measurements above show why: creating files costs far more than writing them. Only a single big file would gain, by at most its write time (about 10 of 34 ms for 48 MB). The scratch planner is also still unused.
- **Directory handles are not cached per folder.** Files are opened relative to the output folder, so the kernel resolves the few path parts below it each time. The profile shows no cost from this.
- On Linux (not a target platform), only the last path part is protected against symbolic links (`O_NOFOLLOW`).
