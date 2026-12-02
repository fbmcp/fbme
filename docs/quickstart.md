<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Quickstart

All four archive kinds (ZIP, CAB, ZIP-with-CAB, CAB-with-ZIP) work in all three output modes.

## The three output modes

Every request picks one output mode. The mode decides what fbme does with each matching file.

| Mode | fbme does | You get | Pick it when |
|---|---|---|---|
| **Locations** (`Output::Locations()`) | Reads only the archive directories. Decodes nothing. | For each file: which byte ranges of the archive hold it, and how they are compressed. | You want an index, you read the bytes yourself later, or you hand the offsets to another program. It is the fastest mode. |
| **Callback** (`Output::Callback(fn)`) | Decodes each file and checks its CRC. | Your function is called with the file's bytes, whole or in pieces. It can stop the request early. | You process the bytes in memory (parse, hash, upload) and never need them on disk. |
| **Folder** (`Output::ToFolder(dir)`) | Decodes each file, checks it, and writes it to disk. | Files on disk. Each record's `disk_path` says where it landed. | You want plain files, like an unzip tool would give. |

All three modes give you a `Manifest` at the end, with one record per file. The archive kinds work the same way in every mode:

| Kind | Inputs | Files matched |
|---|---|---|
| `kZip` | ZIP files | Directly inside each ZIP |
| `kCab` | CAB files | Directly inside each CAB |
| `kZipWithCab` | ZIP files | Inside the CABs found in each ZIP |
| `kCabWithZip` | CAB files | Inside the ZIPs found in each CAB |
| `kCabWithCab` | CAB files | Inside the CABs found in each CAB |

Examples in this guide:
- C++: [one request](#one-request-in-c), [reading the bytes yourself from locations](#reading-the-bytes-yourself-c), [callback mode](#getting-the-bytes-callback-mode), [folder mode](#writing-files-to-disk-folder-mode).
- C: [the C API](#the-same-request-in-c).
- C#: [every mode through the C API](#using-fbme-from-c).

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

`kZipWithCab` takes ZIP inputs and matches the files **inside the CABs** found in each ZIP. `kCabWithZip` does the reverse. `kCabWithCab` takes CAB inputs and matches the files inside the CABs found in each CAB. Files sitting directly in the outer archive are never matched. Nesting is one level deep: a CAB inside a CAB inside a CAB is just a file.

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
- **Locations.** An inner archive stored in one piece (a stored CAB in a ZIP, or a ZIP or CAB in one piece of a stored CAB folder) is read in place, so its files get plain locations in the outer file. Otherwise `location.kind` is `kNested`: the ranges count from the start of the *decoded* inner archive, and `location.inner_kind` says what kind of location they are.
- **Folder mode,** `kPerArchive`: files go to `out/<archive>/<inner archive path>/<path>`, for example `out/drivers/payload/net.cab/net.sys`.
- **An outer archive with no inner archive** gets one record, `kNoInnerArchive`.

**CAB-with-ZIP is streamed** (`inner_zip_mode = fbme::InnerZipMode::kStream`, the default). An inner ZIP compressed in a CAB folder is read front to back as the folder decodes, so it is never held in memory whole. fbme finds each entry by its local header, delivers the matches on the way, and checks them against the ZIP's central directory at the end. A file whose local header disagrees with the directory gets `kDirectoryMismatch` *after* it was delivered: in folder mode its file is deleted again, but a callback has already seen the bytes. `kMaterialize` decodes the inner ZIP into memory first and trusts only the directory; it is the strict choice, and it uses more cores on one big inner ZIP. Streaming switches to it by itself when the local headers cannot be followed.

## Reading the bytes yourself (C++)

Locations mode decodes nothing. This section shows how a client turns a record's location into the file's bytes.

What each location kind needs:

| `location.kind` | What you do | Decoder needed |
|---|---|---|
| `kPhysicalRaw` | Read `ranges[0]` of `source_file`. Those bytes are the file. | None |
| `kPhysicalExtents` | Read every range and join them in order. | None |
| `kPhysicalCompressed` | Read `ranges[0]` and decode it with `method`. Check the result against `crc32`. | Raw Deflate (zlib, libdeflate, .NET `DeflateStream`). Deflate64 needs its own decoder. |
| `kLogicalInFolder` | Decode every range in order, as one CAB folder. Then take `uncompressed_size` bytes at `logical_offset`. | MSZIP: zlib. LZX: an LZX decoder. |
| `kNested` | Decode the inner archive first (`record.inner->location`). Then apply `inner_kind`'s rule to the decoded bytes. | Depends on both archives |

**When you have no decoder for a kind, use callback mode for that file.** fbme decodes all of them.

The example below uses zlib. It handles stored files, Deflate in ZIP, and MSZIP in CAB. It returns nothing for the other kinds.

```cpp
#include <zlib.h>

#include <fstream>
#include <optional>
#include <vector>

#include "fbme/fbme.h"

// Reads one range of the archive file.
std::vector<uint8_t> ReadRange(std::ifstream& in, const fbme::ByteRange& r) {
  std::vector<uint8_t> buf(r.length);
  in.seekg(static_cast<std::streamoff>(r.offset));
  in.read(reinterpret_cast<char*>(buf.data()),
          static_cast<std::streamsize>(r.length));
  return buf;
}

// Decodes raw Deflate data (no zlib header) and appends at most `max_out`
// bytes to `out`. Whatever is already in `out` serves as history that
// back-references may reach (MSZIP blocks need this).
bool Inflate(const std::vector<uint8_t>& in, std::vector<uint8_t>& out,
             size_t max_out) {
  z_stream z{};
  if (inflateInit2(&z, -15) != Z_OK) return false;  // -15 = raw Deflate.
  const size_t start = out.size();
  if (start > 0) {
    const size_t dict = std::min<size_t>(start, 32768);
    inflateSetDictionary(&z, out.data() + start - dict,
                         static_cast<uInt>(dict));
  }
  out.resize(start + max_out + 1);  // +1: zlib needs room even for 0 bytes.
  z.next_in = const_cast<Bytef*>(in.data());
  z.avail_in = static_cast<uInt>(in.size());
  z.next_out = out.data() + start;
  z.avail_out = static_cast<uInt>(max_out + 1);
  const int rc = inflate(&z, Z_FINISH);
  out.resize(out.size() - z.avail_out);
  inflateEnd(&z);
  return rc == Z_STREAM_END && out.size() <= start + max_out;
}

// Returns the file's bytes, or nothing if this location needs a decoder
// this client does not have (then use callback mode for that file).
std::optional<std::vector<uint8_t>> ReadFile(const fbme::FileRecord& f) {
  std::ifstream in(std::string(f.source_file), std::ios::binary);
  const auto& ranges = f.location.ranges;
  std::vector<uint8_t> out;

  switch (f.location.kind) {
    case fbme::LocationKind::kPhysicalRaw:  // The range IS the file.
      return ReadRange(in, ranges[0]);

    case fbme::LocationKind::kPhysicalExtents:  // Pieces; join them.
      for (const fbme::ByteRange& r : ranges) {
        auto piece = ReadRange(in, r);
        out.insert(out.end(), piece.begin(), piece.end());
      }
      return out;

    case fbme::LocationKind::kPhysicalCompressed:  // ZIP, compressed.
      if (f.method != fbme::Method::kDeflate) return std::nullopt;
      if (!Inflate(ReadRange(in, ranges[0]), out, f.uncompressed_size)) {
        return std::nullopt;
      }
      // ZIP files have a CRC-32: check it.
      if (crc32(0, out.data(), static_cast<uInt>(out.size())) != f.crc32) {
        return std::nullopt;
      }
      return out;

    case fbme::LocationKind::kLogicalInFolder: {  // Inside a CAB folder.
      if (f.method != fbme::Method::kMszip) return std::nullopt;
      // Each range is one data block: "CK", then a Deflate block that
      // decodes to 32 KB (the last block: less). It may refer back into
      // the blocks before it.
      for (const fbme::ByteRange& r : ranges) {
        std::vector<uint8_t> block = ReadRange(in, r);
        if (block.size() < 2 || block[0] != 'C' || block[1] != 'K') {
          return std::nullopt;
        }
        block.erase(block.begin(), block.begin() + 2);
        if (!Inflate(block, out, 32768)) return std::nullopt;
      }
      // The file is a slice of the decoded folder.
      const auto first = out.begin() + f.location.logical_offset;
      return std::vector<uint8_t>(first, first + f.uncompressed_size);
    }

    default:  // kNested, LZX, Deflate64...: let fbme decode it.
      return std::nullopt;
  }
}
```

Using it:

```cpp
fbme::Manifest manifest = fbme::Extract(ctx, req);  // Output::Locations()
for (const fbme::FileRecord& f : manifest) {
  if (f.type != fbme::RecordType::kFile || !f.status.ok()) continue;
  if (std::optional<std::vector<uint8_t>> bytes = ReadFile(f)) {
    Use(f.path, *bytes);
  } else {
    need_fbme.push_back(std::string(f.path));  // Fetch these by callback.
  }
}
```

Some details:
- **Link zlib** for this example (`find_package(ZLIB)` and `ZLIB::ZLIB` in CMake). fbme does not export a decoder.
- **Open each archive once** in real code. The example opens it per file to stay short.
- **A CAB file has no CRC.** Only ZIP records can be checked with `crc32`.
- **A MSZIP folder must be decoded from its first block,** even for a file at its end. Files that share a folder share the decoding, so decode a folder once and slice all its files out of it.
- **The reads must match the archive as fbme saw it.** If the archive file can change between `Extract` and your reads, check its size and time first.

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
        },
        {.whole_file = true}),  // The default is pieces (see below).
};
fbme::Manifest manifest = fbme::Extract(ctx, req);
```

- **The callback** takes `(const FileRecord&, ByteView)` or `(const FileRecord&, const Chunk&)`. It returns a `CallbackAction`, or `void`, which means "always continue". It must not throw.
- **By default several threads call it at once,** for different files, so it must be thread-safe.
- **Stored files** come as a zero-copy view of the archive whenever the archive is in memory or memory-mapped.

| `CallbackOptions` | Default | Meaning |
|---|---|---|
| `parallel` | `true` | `false`: one thread (the caller), in archive order, then entry order |
| `whole_file` | `false` | `false`: pieces of about `chunk_size` bytes, so a file of any size needs little memory. `true`: one call per file, only for files up to `limits.max_whole_file` (memory budget / threads by default) |
| `chunk_size` | 1 MB | Piece size when `whole_file` is `false` |
| `verify_crc` | `true` | Check each file's CRC-32 |

**Pieces** (the default) arrive as `Chunk {data, offset, last}`, in order, on one thread per file.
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
    {.chunk_size = 256 << 10}),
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
req.callback_whole_file = 1; /* Optional: whole files instead of pieces. */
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

## Using fbme from C#

C# calls the C API through P/Invoke. The bindings below are one file, `Fbme.cs`, that you copy into your project. They cover every mode and every archive kind.

**Setup:**
- **.NET 8 or later.** The callbacks use `[UnmanagedCallersOnly]` and function pointers.
- **Allow unsafe code** in the project: `<AllowUnsafeBlocks>true</AllowUnsafeBlocks>`.
- **Ship the shared library next to your program.** It is `fbme.dll` on Windows and `libfbme.dylib` on macOS, built by the `fbme_shared` target or found in a release package.
- **Optional:** the `System.IO.Hashing` package, if you check ZIP CRCs yourself (locations mode).

### The bindings: Fbme.cs

```csharp
// Fbme.cs: P/Invoke bindings for fbme's C API (include/fbme/fbme_c.h).
// The structs mirror the C structs field by field; keep the order.
using System.Runtime.InteropServices;

namespace Fbme;

public static class Kind { public const int Zip = 0, Cab = 1, ZipWithCab = 2, CabWithZip = 3, CabWithCab = 4; }
public static class OutputMode { public const int Locations = 0, Callback = 1, Folder = 2; }
public static class Layout { public const int PerArchive = 0, RelativeToFolder = 1, Flat = 2; }
public static class Overwrite { public const int Replace = 0, Skip = 1, Error = 2, Rename = 3; }
public static class Action { public const int Continue = 0, SkipRestOfFile = 1, StopArchive = 2, StopAll = 3; }
public static class RecordType { public const int File = 0, Archive = 1; }
public static class LocationKind
{
    public const int None = 0, PhysicalRaw = 1, PhysicalCompressed = 2,
        PhysicalExtents = 3, LogicalInFolder = 4, Nested = 5;
}
// fbme::Method values.
public static class Method { public const int Stored = 0, Deflate = 1, Deflate64 = 2, Mszip = 9, Lzx = 10; }

[StructLayout(LayoutKind.Sequential)]
public struct ByteRange { public ulong Offset, Length; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct Request
{
    public uint Size;
    public nint* Archives; public nuint ArchiveCount;
    public ulong HintArchiveCount, HintTotalBytes, HintExpectedEntries;
    public int Kind;
    public nint Folder;
    public nint* Extensions; public nuint ExtensionCount;
    public nint* Globs; public nuint GlobCount;
    public nint* PathGlobs; public nuint PathGlobCount;
    public int Recursive, CaseSensitive;
    public int Output;
    public delegate* unmanaged[Cdecl]<nint, FileRecord*, byte*, nuint, ulong, int, int> Callback;
    public nint CallbackUser;
    public int CallbackSerial, CallbackChunked;
    public ulong ChunkSize;
    public int SkipCrcCheck, IoMode;
    public nint Cancel;
    public nint OutputDir;
    public int FolderLayout, Overwrite, SkipTimestamps, SkipAttributes, Durable;
    public int InnerDetect;
    public nint InnerFolder;
    public int InnerZipMode;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct FileRecord
{
    public uint Size;
    public int Type;
    nint path, folder, name, extension, sourceFile;
    public int ArchiveKind;
    public ulong UncompressedSize, CompressedSize;
    public uint Crc32;
    public int Method;
    public uint RawMethod;
    public long ModifiedTime;
    public int ModifiedTimeIsUtc;
    public uint Attributes, UnixMode;
    public int IsEncrypted;
    public int Status;
    public long StatusDetail;
    public int LocationKind, DirectlyReadable;
    ByteRange* ranges; nuint rangeCount;
    nint diskPath;
    public ulong LogicalOffset;
    public int InnerKind;
    nint innerArchive;
    public int InnerArchiveKind, InnerArchiveMethod;
    public ulong InnerArchiveSize;
    public int InnerArchiveLocationKind;
    ByteRange* innerArchiveRanges; nuint innerArchiveRangeCount;
    public ulong InnerArchiveLogicalOffset;

    // Copies of the C strings. In a callback, read them during the call.
    public string Path => Marshal.PtrToStringUTF8(path)!;
    public string SourceFile => Marshal.PtrToStringUTF8(sourceFile)!;
    public string DiskPath => Marshal.PtrToStringUTF8(diskPath)!;
    public string InnerArchive => Marshal.PtrToStringUTF8(innerArchive)!;
    public ReadOnlySpan<ByteRange> Ranges => new(ranges, checked((int)rangeCount));
    public bool Ok => Status == 0;
}

public static unsafe class Native
{
    const string Lib = "fbme";  // fbme.dll, libfbme.dylib
    [DllImport(Lib)] public static extern nint fbme_version();
    [DllImport(Lib)] public static extern nint fbme_status_name(int status);
    [DllImport(Lib)] public static extern int fbme_context_create(void* options, out nint context);
    [DllImport(Lib)] public static extern void fbme_context_destroy(nint context);
    [DllImport(Lib)] public static extern int fbme_cancel_token_create(out nint token);
    [DllImport(Lib)] public static extern void fbme_cancel_token_cancel(nint token);
    [DllImport(Lib)] public static extern void fbme_cancel_token_destroy(nint token);
    [DllImport(Lib)] public static extern int fbme_extract(nint context, Request* request, out nint manifest);
    [DllImport(Lib)] public static extern nuint fbme_manifest_count(nint manifest);
    [DllImport(Lib)] public static extern int fbme_manifest_get(nint manifest, nuint index, FileRecord* record);
    [DllImport(Lib)] public static extern void fbme_manifest_free(nint manifest);

    public static string StatusName(int status) => Marshal.PtrToStringUTF8(fbme_status_name(status))!;
}

// Holds UTF-8 copies of strings for the duration of one fbme_extract call.
public sealed unsafe class Utf8 : IDisposable
{
    readonly List<nint> owned = new();

    public nint Str(string? s)
    {
        if (s is null) return 0;
        nint p = Marshal.StringToCoTaskMemUTF8(s);
        owned.Add(p);
        return p;
    }

    // An array of C strings; returns its address and sets `count`.
    public nint* Array(IReadOnlyList<string> items, out nuint count)
    {
        count = (nuint)items.Count;
        if (items.Count == 0) return null;
        var array = (nint*)Marshal.AllocCoTaskMem(items.Count * sizeof(nint));
        owned.Add((nint)array);
        for (int i = 0; i < items.Count; i++) array[i] = Str(items[i]);
        return array;
    }

    public void Dispose() { foreach (nint p in owned) Marshal.FreeCoTaskMem(p); }
}

// The results of one request. Dispose it to free the native manifest.
public sealed unsafe class Manifest : IDisposable
{
    nint handle;
    internal Manifest(nint h) => handle = h;

    public int Count => (int)Native.fbme_manifest_count(handle);

    // Strings and ranges in the record live until Dispose().
    public FileRecord this[int i]
    {
        get
        {
            FileRecord r = default;
            r.Size = (uint)sizeof(FileRecord);
            int rc = Native.fbme_manifest_get(handle, (nuint)i, &r);
            if (rc != 0) throw new IndexOutOfRangeException();
            return r;
        }
    }

    public IEnumerable<FileRecord> Records()
    {
        for (int i = 0; i < Count; i++) yield return this[i];
    }

    public void Dispose()
    {
        if (handle != 0) Native.fbme_manifest_free(handle);
        handle = 0;
    }
}

// One fbme context: create once, reuse for every request. Thread-safe.
public sealed unsafe class Context : IDisposable
{
    nint handle;

    public Context()
    {
        int rc = Native.fbme_context_create(null, out handle);
        if (rc != 0) throw new InvalidOperationException(Native.StatusName(rc));
    }

    // Runs a request. `req.Size` is set here.
    public Manifest Extract(ref Request req)
    {
        req.Size = (uint)sizeof(Request);
        nint m;
        int rc;
        fixed (Request* p = &req) rc = Native.fbme_extract(handle, p, out m);
        if (rc != 0) throw new ArgumentException($"fbme_extract: {Native.StatusName(rc)}");
        return new Manifest(m);
    }

    public void Dispose()
    {
        if (handle != 0) Native.fbme_context_destroy(handle);
        handle = 0;
    }
}
```

Some details:
- **`Utf8` keeps the strings alive.** fbme reads the request's strings during `Extract` only, so dispose the `Utf8` after it returns.
- **`Manifest` owns the records' memory.** The strings and ranges of a `FileRecord` are valid until the `Manifest` is disposed.
- **Status codes are numbers.** `0` is `Ok`. `Native.StatusName(code)` gives the name, for example `"CrcMismatch"`. The full list is [above](#what-the-statuses-mean).

### Locations mode in C#

fbme reports where each file's bytes are. The example then reads stored files and Deflate files itself. `DeflateStream` decodes raw Deflate, which is exactly what ZIP stores.

```csharp
using System.IO.Compression;
using Fbme;

using var ctx = new Context();  // Create once and reuse.
using var s = new Utf8();
var req = new Request
{
    Archives = s.Array(new[] { @"C:\dl\a.zip" }, out var archiveCount),
    ArchiveCount = archiveCount,
    Kind = Kind.Zip,
    Folder = s.Str("drivers/x64"),
    Extensions = s.Array(new[] { ".sys", ".inf" }, out var extCount),
    ExtensionCount = extCount,
    Recursive = 1,
    Output = OutputMode.Locations,
};
using Manifest m = ctx.Extract(ref req);
foreach (FileRecord f in m.Records())
{
    if (f.Type == RecordType.Archive)
    {
        Console.WriteLine($"{f.SourceFile}: {Native.StatusName(f.Status)}");
        continue;
    }
    if (!f.Ok) continue;
    byte[]? bytes = ReadFile(f);  // null: use callback mode for this one.
}

// Reads a file at its location, or returns null when fbme must decode it.
static byte[]? ReadFile(in FileRecord f)
{
    using var file = File.OpenRead(f.SourceFile);
    switch (f.LocationKind)
    {
        case LocationKind.PhysicalRaw:  // The range IS the file.
            return ReadRange(file, f.Ranges[0]);
        case LocationKind.PhysicalExtents:  // Pieces; join them.
            var all = new MemoryStream();
            foreach (ByteRange r in f.Ranges) all.Write(ReadRange(file, r));
            return all.ToArray();
        case LocationKind.PhysicalCompressed when f.Method == Method.Deflate:
            var packed = new MemoryStream(ReadRange(file, f.Ranges[0]));
            using (var inflate = new DeflateStream(packed, CompressionMode.Decompress))
            {
                var bytes = new byte[f.UncompressedSize];
                inflate.ReadExactly(bytes);
                if (System.IO.Hashing.Crc32.HashToUInt32(bytes) != f.Crc32) return null;
                return bytes;
            }
        default:  // MSZIP/LZX CAB folders, Deflate64, nested: use fbme.
            return null;
    }
}

static byte[] ReadRange(FileStream file, ByteRange r)
{
    var buf = new byte[r.Length];
    file.Position = (long)r.Offset;
    file.ReadExactly(buf);
    return buf;
}
```

MSZIP CAB folders can be decoded the same way as in the [C++ example](#reading-the-bytes-yourself-c), but `DeflateStream` cannot take the history of earlier blocks. Use callback mode for CAB files instead.

### Callback mode in C#

fbme decodes each file and calls a static C# method with its bytes. Your own state reaches the method through a `GCHandle`.

```csharp
using System.Collections.Concurrent;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Fbme;

var files = new ConcurrentDictionary<string, byte[]>();
GCHandle state = GCHandle.Alloc(files);
try
{
    using var s = new Utf8();
    var req = new Request
    {
        Archives = s.Array(new[] { @"C:\dl\a.zip", @"C:\dl\b.zip" }, out var n),
        ArchiveCount = n,
        Kind = Kind.Zip,
        Folder = s.Str("drivers/x64"),
        Extensions = s.Array(new[] { ".sys" }, out var e),
        ExtensionCount = e,
        Recursive = 1,
        Output = OutputMode.Callback,
        Callback = &Callbacks.OnFile,
        CallbackUser = GCHandle.ToIntPtr(state),
    };
    using Manifest m = ctx.Extract(ref req);
    // `files` now holds every matching file, CRC-checked.
}
finally { state.Free(); }

static unsafe class Callbacks
{
    // fbme calls this on its own threads, several at once.
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int OnFile(nint user, FileRecord* record, byte* data,
                             nuint size, ulong offset, int last)
    {
        try
        {
            var files = (ConcurrentDictionary<string, byte[]>)GCHandle.FromIntPtr(user).Target!;
            // `data` is valid only during this call: copy what you keep.
            files[record->Path] = new ReadOnlySpan<byte>(data, checked((int)size)).ToArray();
            return Fbme.Action.Continue;  // Or StopArchive, StopAll.
        }
        catch
        {
            return Fbme.Action.StopAll;  // An exception must never leave this method.
        }
    }
}
```

The code that sets `Callback = &Callbacks.OnFile` must be in an `unsafe` block or method.

Some details:
- **The method runs on fbme's threads, several at once,** so its state must be thread-safe. Set `CallbackSerial = 1` for one thread in archive order.
- **An exception that leaves the method ends the process.** Catch everything and return `Action.StopAll`.
- **`data` and `record` are valid only during the call.** Copy the bytes and strings you keep.

**Big files: pieces.** With `CallbackChunked = 1`, each file comes in pieces of about `ChunkSize` bytes, in order. A file is complete and verified only once `last` is non-zero. This hashes every file without holding any file whole:

```csharp
// In the request:
//   Callback = &Callbacks.OnPiece, CallbackUser = GCHandle.ToIntPtr(state),
//   CallbackChunked = 1, ChunkSize = 256 << 10,
//   CallbackSerial = 1,  // One thread, so the Hasher needs no lock.

[UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
public static int OnPiece(nint user, FileRecord* record, byte* data,
                          nuint size, ulong offset, int last)
{
    try
    {
        var hasher = (Hasher)GCHandle.FromIntPtr(user).Target!;
        hasher.Add(record->Path, new ReadOnlySpan<byte>(data, checked((int)size)), last != 0);
        return Fbme.Action.Continue;
    }
    catch { return Fbme.Action.StopAll; }
}

class Hasher
{
    readonly Dictionary<string, IncrementalHash> open = new();
    public readonly Dictionary<string, string> Done = new();

    public void Add(string path, ReadOnlySpan<byte> piece, bool last)
    {
        if (!open.TryGetValue(path, out var h))
            open[path] = h = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
        h.AppendData(piece);
        if (last)
        {
            Done[path] = Convert.ToHexString(h.GetHashAndReset());
            open.Remove(path);
        }
    }
}
```

`IncrementalHash` is in `System.Security.Cryptography`.

### Folder mode in C#

fbme writes the files to disk. Each record's `DiskPath` says where its file landed.

```csharp
using var s = new Utf8();
var req = new Request
{
    Archives = s.Array(new[] { @"C:\dl\a.zip", @"C:\dl\b.zip" }, out var n),
    ArchiveCount = n,
    Kind = Kind.Zip,
    Folder = s.Str("drivers/x64"),
    Extensions = s.Array(new[] { ".sys", ".inf" }, out var e),
    ExtensionCount = e,
    Recursive = 1,
    Output = OutputMode.Folder,
    OutputDir = s.Str(@"C:\out"),       // Created if needed.
    FolderLayout = Layout.PerArchive,   // Or RelativeToFolder, Flat.
    Overwrite = Overwrite.Rename,       // Or Replace (the default), Skip, Error.
};
using Manifest m = ctx.Extract(ref req);
foreach (FileRecord f in m.Records())
{
    if (f.Ok) Console.WriteLine($"wrote {f.DiskPath}");  // Complete and CRC-checked.
    else Console.WriteLine($"{(f.Type == RecordType.Archive ? f.SourceFile : f.Path)}: {Native.StatusName(f.Status)}");
}
```

The other folder settings are `SkipTimestamps`, `SkipAttributes` and `Durable`. They work like the [C++ `FolderOptions`](#writing-files-to-disk-folder-mode).

### CAB and nested archives in C#

Only `Kind` changes. Everything else works the same in all three modes.

```csharp
var req = new Request
{
    Archives = s.Array(new[] { @"C:\dl\drivers.zip" }, out var n),
    ArchiveCount = n,
    Kind = Kind.ZipWithCab,             // Or Cab, CabWithZip, CabWithCab.
    Folder = s.Str("drivers/x64"),      // Inside the inner CABs.
    Extensions = s.Array(new[] { ".sys" }, out var e),
    ExtensionCount = e,
    Recursive = 1,
    InnerFolder = s.Str("payload"),     // Only CABs below payload/.
    Output = OutputMode.Locations,
};
using Manifest m = ctx.Extract(ref req);
foreach (FileRecord f in m.Records())
{
    // f.InnerArchive is the inner CAB, for example "payload/net.cab".
    // f.LocationKind is Nested when that CAB is compressed in the ZIP;
    // then f.InnerKind says how to read the ranges inside the decoded CAB.
}
```

- `InnerDetect = 1` finds inner archives by their magic bytes instead of their names.
- `InnerZipMode = 1` (CAB-with-ZIP) decodes the inner ZIP into memory first, instead of streaming it.

### Cancelling from C#

```csharp
Native.fbme_cancel_token_create(out nint token);
req.Cancel = token;
// Run ctx.Extract(ref req) on one thread. On any other thread:
Native.fbme_cancel_token_cancel(token);
// After Extract returns:
Native.fbme_cancel_token_destroy(token);
```

Files not delivered get status `16` (`Cancelled`).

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

### Memory budget

```cpp
fbme::Context ctx({.memory_budget_percent = 50,               // half of RAM...
                   .max_memory_budget = uint64_t{8} << 30});  // ...but at most 8 GB
ctx.effective().memory_budget;                                // the budget it gives
```

- `memory_budget` sets the budget in bytes. When it is `0`, the budget is `memory_budget_percent` of RAM (1-100, default 75), at most `max_memory_budget` (default 16 GB). If RAM cannot be read, it is 1 GB.
- The budget divided by the thread count is the largest file delivered whole (`limits.max_whole_file`), and the budget divided by `max_inner_archives` the largest inner archive decoded into memory.
- In C, set the same fields in `fbme_context_options`.

### CPU limit

```cpp
fbme::Context ctx({.max_cpu_percent = 90});   // keep at most 90% of all cores busy
ctx.effective().threads;                      // the thread count it gives
```

`max_cpu_percent` is the share of all logical cores fbme may keep busy, from 1 to 100. `0` means 100 (no limit). In C, set `max_cpu_percent` in `fbme_context_options`.
- fbme first lowers the thread count to the cores the limit allows, rounded up. On 4 cores, 90% allows 3.6 cores, so fbme keeps 4 threads.
- The pool then pauses its threads between jobs, so that on average only 3.6 of them are busy. Over a whole run, the CPU use stays within a few percent of the limit.
- The limit covers fbme's own threads only. It cannot hold down other programs.
- At 100 nothing is paced and nothing is measured, so the default costs nothing.

With fbmp, set the same value in both Contexts. Who does the work depends on the mode:

| Mode | Whose threads do the work | Setting that matters |
|---|---|---|
| fbme whole-file callback → fbmp `ParseBytes` | fbme's | fbme's `max_cpu_percent` |
| fbme locations → fbmp `Parse` | fbme's, then fbmp's, one after the other | each library's own setting |
| fbme chunked callback → fbmp `Stream` | fbme's | fbme's `max_cpu_percent` |

**A hard limit from the OS.** `max_cpu_percent` is enforced by fbme itself. If the OS must enforce a limit for the whole process, set it in your application: on Windows, put the process in a Job Object with `JOB_OBJECT_CPU_RATE_CONTROL_HARD_CAP`. macOS has no such limit, so use `max_cpu_percent` there. fbme never sets these itself, because they affect the whole host process.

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

## Continuous integration and releases

CI runs only when you push a version tag. Pushing a branch or opening a pull request runs nothing. To release, set the version in `CMakeLists.txt`, commit, then tag and push:

```sh
git tag v0.5.3
git push origin v0.5.3
```

`.github/workflows/release.yml` then runs these stages in order, and stops at the first one that fails:
1. It checks that the tag matches the version in `CMakeLists.txt`.
2. It runs the CI in `.github/workflows/ci.yml`:
   - format and clang-tidy checks;
   - the tests in the `release`, `asan` and `tsan` presets on macOS, with `cabextract` installed so the independent CAB check runs too;
   - the tests in both Windows presets;
   - one minute of every fuzz target, keeping the corpus between runs.
3. It builds, tests and packages fbme for macOS (arm64) and Windows (x64).
4. It creates a GitHub release for the tag, with both packages and a `SHA256SUMS.txt` attached.

## Code style

The code follows the Google C++ Style Guide, and tools check it. These targets need LLVM's `clang-format` and `clang-tidy` (`brew install llvm`).

```sh
cmake --build --preset release --target format        # Reformat
cmake --build --preset release --target format-check  # Fail on differences
cmake --build --preset release --target lint          # clang-tidy
```
