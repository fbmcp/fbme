# Quickstart

> All 7 phases of fbme are built. All four archive kinds (ZIP, CAB, ZIP-with-CAB, CAB-with-ZIP) work in all three output modes:
> - **Locations mode:** fbme says where each file's bytes are.
> - **Callback mode:** fbme decodes each file and hands you its bytes.
> - **Folder mode:** fbme writes the files to disk.

## Build

```sh
cmake --preset release          # Configure into build/release
cmake --build --preset release  # Static + shared library, tests, benchmarks
ctest --preset release          # Run the tests
```

| Preset | What it builds |
|---|---|
| `release` | `-O3` with link-time optimisation |
| `relwithdebinfo` | `-O3` plus debug info, for profiling |
| `debug` | No optimisation |
| `asan` | AddressSanitizer + UndefinedBehaviorSanitizer |
| `tsan` | ThreadSanitizer |
| `fuzz` | libFuzzer targets with AddressSanitizer (on macOS needs `brew install llvm` for the runtime) |
| `pgo-gen` | Release build instrumented for profile-guided optimisation; its `pgo-train` target runs the benchmarks and writes the profile |
| `pgo-use` | Release build optimised with the profile from `pgo-gen` |
| `windows-msvc` / `windows-clang-cl` | Windows x64 (Visual Studio 2022) |

### Profile-guided optimisation

```sh
cmake --preset pgo-gen && cmake --build --preset pgo-gen --target pgo-train
cmake --preset pgo-use && cmake --build --preset pgo-use
ctest --preset pgo-use
```

The first line builds an instrumented copy, runs `fbme_bench` as the training workload, and merges the profile into `build/pgo-gen/fbme.profdata`. The second line builds with that profile. Train again after big code changes: code the profile no longer matches is optimised as if it had no profile.

## Link it into your project

```cmake
add_subdirectory(fbme)                                    # or FetchContent
target_link_libraries(your_target PRIVATE fbme::fbme)     # static
# target_link_libraries(your_target PRIVATE fbme::fbme_shared)
```

Include `fbme/fbme.h` (C++) or `fbme/fbme_c.h` (C). Everything under `src/` is internal.

## One request, in C++

```cpp
#include "fbme/fbme.h"

fbme::Context ctx;  // Create once and reuse: it owns the thread pool.

fbme::Request req{
    .archives = {"C:/dl/a.zip", "C:/dl/b.zip"},
    .hint = {.archive_count = 2, .total_bytes = 300'000'000},
    .kind = fbme::ArchiveKind::kZip,
    .folder = "drivers/x64",                          // Inside the archive.
    .match = fbme::Match::Ext({".sys", ".inf"}),      // Extensions...
    .recursive = true,                                // ...in sub-folders too.
    .output = fbme::Output::Locations(),
};
fbme::Manifest manifest = fbme::Extract(ctx, req);
if (!manifest.status().ok()) { /* The request itself was invalid. */ }
```

### Choosing files

| You want | Write |
|---|---|
| Some extensions | `Match::Ext({".sys", ".inf"})` (the leading dot is optional) |
| A name pattern | `Match::Any().Glob({"net*", "*_x64.dll"})` |
| Both (a file must match both) | `Match::Ext({".sys"}).Glob({"net*"})` |
| A pattern on the path below `folder` | `Match().PathGlob({"x64/**/net*.sys"})` |
| Exact case | add `.CaseSensitive()`. The default ignores ASCII case. |
| Only the folder itself, no sub-folders | `.recursive = false` |

Some details:
- **Folder matching works on whole folder names.** `folder = "drivers"` matches `drivers/a.sys` but not `drivers_old/a.sys`.
- **`/` and `\` count as the same separator**, and a trailing separator is optional.
- **Folders themselves are never returned**, only files.

### Reading the result

Each matching file has a `FileRecord`. A record's `location` tells you how to get its bytes:

```cpp
for (const fbme::FileRecord& f : manifest) {
  if (f.type == fbme::RecordType::kArchive) {
    // A whole input was skipped or failed: f.source_file, f.status.
    continue;
  }
  if (!f.status.ok()) continue;  // This one file has a problem.

  const fbme::ByteRange& r = f.location.ranges[0];
  if (f.location.kind == fbme::LocationKind::kPhysicalRaw) {
    // Stored: bytes [r.offset, r.offset + r.length) of f.source_file ARE the file.
  } else if (f.location.kind == fbme::LocationKind::kPhysicalCompressed) {
    // Those bytes are compressed with f.method (for example raw Deflate).
    // f.uncompressed_size and f.crc32 let you check the result.
  }
}
```

Other ways to look things up:
- `manifest.Find("drivers/x64/net.sys")` finds one file by its path.
- `manifest.ForArchive(source_file)` returns all the records of one input.
- `manifest.Summary()` gives counts of files and archives, and the total bytes.
- `manifest.WriteJson(path)` and `manifest.WriteCsv(path)` export the whole manifest.

### CAB archives

Set `.kind = fbme::ArchiveKind::kCab`. Everything else works the same way: folder, match, all three outputs.

A CAB stores its files in **folders**: one compressed stream each, with the files back to back inside it. That changes a few things:

- **Locations:**

  | Folder method | `location.kind` | What the ranges are |
  |---|---|---|
  | Stored | `kPhysicalRaw` (one piece) or `kPhysicalExtents` (several) | The file's own bytes, in pieces between the 8-byte block headers. Concatenate them. `directly_readable` is true. |
  | MSZIP, LZX | `kLogicalInFolder` | The payload of every data block from the folder's start to the block where the file ends. Decode them in order; the file is `uncompressed_size` bytes at `location.logical_offset` of the result. |

- **No per-file CRC.** CAB has none, so `crc32` is 0 and `compressed_size` is 0. fbme checks each data block's checksum instead, when the CAB has one (`verify_crc` turns this off too). A mismatch gives `kCabChecksumMismatch`.
- **Decoding starts at the folder's beginning,** even for a file at its end, because the stream cannot be entered in the middle. fbme decodes only folders that hold a match, and stops right after the last matched file.
- **One folder decodes on one thread.** Many Windows CABs have a single big LZX folder, so they decode on one core. That is a limit of the format.
- **Order** with `parallel = false`: input order, then folder order, then the order of the files inside the folder.
- **Names** are UTF-8 when the CAB says so, and Windows code page 1252 otherwise. The `\` separators become `/`.
- **`raw_method`** is the folder's `typeCompress`; for LZX, bits 8–12 hold the window size as a power of two.

### Archives inside archives

`kZipWithCab` takes ZIP inputs and matches the files **inside the CABs** found in each ZIP. `kCabWithZip` does the reverse. Files sitting directly in the outer archive are never matched. Nesting is one level deep: a CAB inside a CAB inside a ZIP is just a file.

```cpp
fbme::Request req{
    .archives = {"drivers.zip"},
    .kind = fbme::ArchiveKind::kZipWithCab,
    .folder = "drivers/x64",              // Inside the inner CABs.
    .match = fbme::Match::Ext({".sys"}),
    .output = fbme::Output::ToFolder("out"),
    .inner_folder = "payload",            // Only CABs below payload/.
};
```

- **Finding the inner archives.** By default only entries named `*.cab` (or `*.zip`) are candidates, and each must start with the right magic bytes. `inner_detect = fbme::InnerDetect::kMagicAll` looks at the first bytes of every entry instead, which finds misnamed ones but costs a small decode per entry.
- **Every record says where it came from:** `record.inner` names the inner archive (`path`, `kind`, how it is stored, its own `location`).
- **Locations.** An inner archive stored in one piece (a stored CAB in a ZIP, or a ZIP in one piece of a stored CAB folder) is read in place, so its files get plain locations in the outer file. Otherwise `location.kind` is `kNested`: the ranges count from the start of the *decoded* inner archive, and `location.inner_kind` says what kind of location they are.
- **Folder mode,** `kPerArchive`: files go to `out/<archive>/<inner archive path>/<path>`, for example `out/drivers/payload/net.cab/net.sys`.
- **An outer archive with no inner archive** gets one record, `kNoInnerArchive`.

**CAB-with-ZIP is streamed** (`inner_zip_mode = fbme::InnerZipMode::kStream`, the default). An inner ZIP compressed in a CAB folder is read front to back as the folder decodes, so it is never held in memory whole. fbme finds each entry by its local header, delivers the matches on the way, and checks them against the ZIP's central directory at the end. A file whose local header disagrees with the directory gets `kDirectoryMismatch` *after* it was delivered: in folder mode its file is deleted again, but a callback has already seen the bytes. `kMaterialize` decodes the inner ZIP into memory first and trusts only the directory; it is the strict choice, and it uses more cores on one big inner ZIP. Streaming switches to it by itself when the local headers cannot be followed.

## Getting the bytes: callback mode

```cpp
fbme::Request req{
    .archives = {"C:/dl/a.zip"},
    .kind = fbme::ArchiveKind::kZip,
    .folder = "drivers/x64",
    .match = fbme::Match::Ext({".sys"}),
    .output = fbme::Output::Callback(
        [](const fbme::FileRecord& file, fbme::ByteView bytes) {
          // `bytes` is the whole file, CRC already checked. It is valid
          // only during this call.
          if (other_lib::Parse(file.path, bytes)) {
            return fbme::CallbackAction::kStopAll;  // Found it: stop.
          }
          return fbme::CallbackAction::kContinue;
        }),
};
fbme::Manifest manifest = fbme::Extract(ctx, req);
```

- **The callback** takes `(const FileRecord&, ByteView)` or `(const FileRecord&, const Chunk&)`. It returns a `CallbackAction`, or `void`, which means "always continue". It must not throw.
- **By default several threads call it at once,** for different files, so it must be thread-safe.
- **Stored files** come as a zero-copy view of the archive whenever the archive is in memory or memory-mapped.

| `CallbackOptions` | Default | Meaning |
|---|---|---|
| `parallel` | `true` | `false`: one thread (the caller), in archive order, then entry order |
| `whole_file` | `true` | `false`: pieces of about `chunk_size` bytes, so a file of any size needs little memory |
| `chunk_size` | 1 MB | Piece size when `whole_file` is `false` |
| `verify_crc` | `true` | Check each file's CRC-32 |

**Pieces** (`whole_file = false`) arrive as `Chunk {data, offset, last}`, in order, on one thread per file.
- `last` is set only on the piece that completes the file, and only after its CRC matched.
- **So a file is good only once you see `last`.**
- An empty file still gets one empty piece with `last` set.

```cpp
.output = fbme::Output::Callback(
    [](const fbme::FileRecord& file, const fbme::Chunk& piece) {
      hasher.Update(file.path, piece.data);
      if (piece.last) hasher.Finish(file.path);
      return fbme::CallbackAction::kContinue;
    },
    {.whole_file = false, .chunk_size = 256 << 10}),
```

| `CallbackAction` | Effect |
|---|---|
| `kContinue` | Go on |
| `kSkipRestOfFile` | Pieces only: no more pieces of this file (its status becomes `kCancelled`) |
| `kStopArchive` | No more files from this archive |
| `kStopAll` | End the whole request |

**Cancel from another thread** with a `CancelToken`. Copies share one flag.

```cpp
fbme::CancelToken cancel;
req.cancel = cancel;
// ... on any thread, at any time:
cancel.Cancel();
```

Files not delivered because of a stop or a cancel get `kCancelled`.
- Detail 0: never started.
- Detail 1: stopped part-way.

## Writing files to disk: folder mode

```cpp
fbme::Request req{
    .archives = {"C:/dl/a.zip", "C:/dl/b.zip"},
    .kind = fbme::ArchiveKind::kZip,
    .folder = "drivers/x64",
    .match = fbme::Match::Ext({".sys", ".inf"}),
    .output = fbme::Output::ToFolder("C:/out"),
};
fbme::Manifest manifest = fbme::Extract(ctx, req);
for (const fbme::FileRecord& f : manifest) {
  if (f.status.ok()) {
    // f.disk_path, e.g. "C:/out/a/net.sys", is complete and CRC-checked.
  }
}
```

- **The output folder is created if needed.** If that fails, the Manifest's `status()` is `kIo`.
- **A file whose status is `kOk` is complete and verified.** A file that fails while being written (bad CRC, cancel, disk error) is deleted again, so no half-written file is left behind.
- **When `Extract` returns, every file is closed,** so you can open them right away.

**Where files go** (`FolderOptions::layout`). The examples use `folder = "drivers/x64"` and the entry `drivers/x64/sub/net.sys` in `a.zip`.

| Layout | Path below the output folder | Example |
|---|---|---|
| `kPerArchive` (default) | archive name without extension / path below `folder` | `a/sub/net.sys` |
| `kRelativeToFolder` | path below `folder`, all archives together | `sub/net.sys` |
| `kFlat` | file name only | `net.sys` |

- In `kPerArchive`, two inputs with the same name get `a` and `a (1)`, so archives never collide.
- In `kFlat`, files with the same name become `net (1).sys`, `net (2).sys`, and so on.

**When a path is taken** (`FolderOptions::overwrite`). Paths are compared ignoring ASCII case, like the default macOS and Windows file systems.

| Overwrite | A file already on disk |
|---|---|
| `kOverwrite` (default) | Is replaced. A read-only file or a symbolic link is replaced too; the link's target is never touched. A folder is never replaced. |
| `kSkip` | Is kept. The new file gets `kAlreadyExists`. |
| `kError` | Is kept, and the request stops. The other files get `kCancelled`. |
| `kRename` | Is kept. The new file is written as `net (1).sys`. |

**Inside one request, the first file wins.** "First" means input order, then entry order, so the result never depends on thread timing. A later file with the same output path gets `kAlreadyExists` (detail 1), or a numbered name with `kRename` or `kFlat`.

| `FolderOptions` | Default | Meaning |
|---|---|---|
| `layout` | `kPerArchive` | See above |
| `overwrite` | `kOverwrite` | See above |
| `keep_timestamps` | `true` | Set each file's modification time from the archive |
| `keep_attributes` | `true` | Unix permission bits (never setuid, setgid or sticky), or the read-only, hidden and system attributes on Windows |
| `durable` | `false` | Flush every file to the disk before it counts as done. Much slower. |
| `verify_crc` | `true` | Check each file's CRC-32 |

**Names are checked before anything is written.** A name that could leave the output folder (a `..` part) is rejected with `kPathRejected`. On Windows, so are names Windows cannot hold: `CON`, `NUL`, `COM1` and friends, the characters `<>:"|?*`, and a trailing dot or space. fbme never follows a symbolic link that is already in the output folder.

**Reading archives.** `req.io.mode` picks how archive files are read:
- `IoMode::kAuto` (default): memory-maps files of 16 MB or more on local disks, and uses plain reads otherwise.
- `kRead`: plain reads only.
- `kMap`: always map.

Network and removable drives are never mapped. Nearby reads are merged (`req.io.coalesce_gap`, 64 KB).

### What the statuses mean

| Status | Meaning |
|---|---|
| `kOk` | Fine. |
| `kSkippedKindMismatch` | The input is a different archive kind than the request asked for (an archive record). |
| `kBadSignature` | The input is not a ZIP or CAB, or a header is damaged. |
| `kTruncated` | The input ends too early. |
| `kIo` | The OS failed to open or read the file. `status.detail()` is the OS error number. |
| `kLimitExceeded` | A safety limit was hit. Detail 0: too many entries. 1: the file's data overlaps another file's (a zip-bomb trick). 2: too big for whole-file delivery (`limits.max_whole_file`; use pieces). 3: compression ratio above `limits.max_ratio`. 4: `limits.max_total_output` reached. 5: an inner archive too big to decode into memory (`limits.max_inner_archive`). |
| `kDirectoryMismatch` | The directory's sizes don't fit the data, or the file decoded to a different size. A streamed inner ZIP: the local header disagrees with the central directory, or the directory lists a wanted file the stream did not contain. |
| `kNoInnerArchive` | Nested kinds: the outer archive holds no inner archive of the right kind (an archive record). |
| `kPathRejected` | The name contains a NUL byte or is longer than `limits.max_name_length`. In folder mode, also a name that is unsafe to write (see above). |
| `kAlreadyExists` | Folder mode: the file was not written because its path is taken. Detail 0: something is already on disk (`disk_path` names it). 1: an earlier file of the same request has this path. 2: a file is in the way of a folder this file needs. |
| `kCrcMismatch` | The decoded bytes don't match the CRC-32 in the directory. |
| `kCorruptData` | The compressed data are invalid. |
| `kBadHuffmanTable` | The compressed data contain an invalid Huffman code. |
| `kEncrypted` | The file is encrypted. Its location is still reported. |
| `kCancelled` | Not delivered because of a stop, a `CancelToken`, or `Overwrite::kError`. |
| `kUnsupported` | A multi-disk ZIP, or a compression method fbme doesn't decode (detail = the ZIP method number, or CAB's typeCompress: Quantum, or an LZX window outside 2^15–2^21). |
| `kCabChecksumMismatch` | A CAB data block does not match its checksum. Every file that needs that block gets this status. |
| `kMissingCabinet` | The file's data continue in another cabinet of a multi-cabinet set (`disk1.cab`, `disk2.cab`...). fbme does not join sets yet. |

## The same request, in C

```c
#include "fbme/fbme_c.h"

fbme_context* ctx = NULL;
fbme_context_create(NULL, &ctx);

const char* archives[] = {"a.zip"};
const char* exts[] = {".sys"};
fbme_request req = {0};
req.size = sizeof(req);  /* Always set size first. */
req.archives = archives;
req.archive_count = 1;
req.kind = FBME_KIND_ZIP;
req.folder = "drivers/x64";
req.extensions = exts;
req.extension_count = 1;
req.recursive = 1;
req.output = FBME_OUTPUT_LOCATIONS;

fbme_manifest* m = NULL;
if (fbme_extract(ctx, &req, &m) == FBME_OK) {
  for (size_t i = 0; i < fbme_manifest_count(m); ++i) {
    fbme_file_record r = {0};
    r.size = sizeof(r);
    fbme_manifest_get(m, i, &r);
    /* r.path, r.ranges[0].offset, r.ranges[0].length, r.status ... */
  }
  fbme_manifest_free(m);
}
fbme_context_destroy(ctx);
```

Strings in `fbme_file_record` are UTF-8 and NUL-terminated. They stay valid until `fbme_manifest_free`.

For bytes instead of locations, set a callback. Zero fields give the C++ defaults: parallel, whole files, CRC checked.

```c
static int on_file(void* user, const fbme_file_record* r, const uint8_t* data,
                   size_t size, uint64_t offset, int last) {
  /* `last` is set on the piece that completes the file (CRC checked). */
  return FBME_CONTINUE; /* or FBME_STOP_ALL, ... */
}

req.output = FBME_OUTPUT_CALLBACK;
req.callback = on_file;
req.callback_user = my_state;
req.callback_serial = 1;   /* Optional: one thread, archive order. */
req.callback_chunked = 1;  /* Optional: pieces of about chunk_size bytes. */
req.chunk_size = 1 << 20;
```

To write the files to disk instead:

```c
req.output = FBME_OUTPUT_FOLDER;
req.output_dir = "out";                   /* Created if needed. */
req.folder_layout = FBME_LAYOUT_FLAT;     /* Optional; 0 = per archive. */
req.overwrite = FBME_OVERWRITE_RENAME;    /* Optional; 0 = replace. */
/* Then read r.disk_path from each record. */
```

Cancel from another thread with `fbme_cancel_token_create`, `req.cancel = token`, then `fbme_cancel_token_cancel(token)`.

## Threads and limits

```cpp
fbme::Context ctx({.threads = 4, .max_open_archives = 8});
ctx.effective();  // The numbers actually used after clamping.
```

| Setting | Default | Hard maximum |
|---|---|---|
| `threads` | performance cores, at most 8 | 16 |
| `max_open_archives` | 8 | 16 |
| `max_active_archives` | 4 | 8 |
| `max_inner_archives` | 4 | 8 |

- Values above the maximum are clamped.
- One `Context` can serve many client threads at once, and the caps apply across all of them.
- `Request::limits` sets the safety limits: entries per archive, name length, and so on.
- `max_inner_archives` caps the inner archives held at once (nested kinds), across all requests. Inner archives never take outer archive slots, so nested requests cannot deadlock.

## Benchmark

```sh
./build/release/bench/fbme_bench        # All benchmarks
./build/release/bench/fbme_bench zip    # Only names containing "zip"
```

## Fuzzing

```sh
cmake --preset fuzz && cmake --build --preset fuzz
./build/fuzz/fuzz/fbme_make_seeds seeds          # Seed inputs for every target
cp testdata/zip/*.zip seeds/zip/ && cp testdata/cab/*.cab seeds/cab/
mkdir -p corpus/cab
./build/fuzz/fuzz/fbme_cab_fuzzer -max_total_time=600 corpus/cab seeds/cab
```

The targets are `fbme_zip_fuzzer`, `fbme_cab_fuzzer`, `fbme_lzx_fuzzer`, `fbme_inflate_fuzzer` and `fbme_path_fuzzer`. Each takes its seeds from the folder of the same name. New inputs go into the first folder (`corpus/cab`), so the next run starts from there. A crash leaves its input in a `crash-*` file, which you can replay with `./build/fuzz/fuzz/fbme_cab_fuzzer crash-...`.

## Continuous integration

`.github/workflows/ci.yml` runs on every push and pull request:
- format and clang-tidy checks;
- the tests in the `release`, `asan` and `tsan` presets on macOS, with `cabextract` installed so the independent CAB check runs too;
- the tests in both Windows presets;
- one minute of every fuzz target.

Every night it fuzzes each target for 30 minutes and keeps the corpus between runs.

## Code style

The code follows the Google C++ Style Guide, and tools check it. These targets need LLVM's `clang-format` and `clang-tidy` (`brew install llvm`).

```sh
cmake --build --preset release --target format        # Reformat
cmake --build --preset release --target format-check  # Fail on differences
cmake --build --preset release --target lint          # clang-tidy
```
