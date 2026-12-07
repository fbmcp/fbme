<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Architecture

fbme is one library, built as a static and a shared target from the same object files (`CMakeLists.txt`), with a C++ API, a C API and a C# binding. Its code is split into layers.

For the parts of a request see [data-flow.md](data-flow.md).

## Context

fbme runs inside its caller's process. It has no network code and no state outside a `Context`.

```mermaid
flowchart LR
  app["Caller<br/>(C++, C, or .NET through bindings/csharp)"]
  subgraph proc["Caller's process"]
    api["fbme API<br/>fbme.h (C++), fbme_c.h (C)"]
    lib["libfbme<br/>static or shared"]
  end
  lic[("fbme.lic<br/>or token string")]
  in[("ZIP and CAB archives<br/>file paths or memory")]
  cb["Callback<br/>(decoded bytes, in pieces)"]
  out[("Output folder")]
  man["Manifest<br/>records, statuses,<br/>byte locations; JSON / CSV"]

  app --> api --> lib
  lic --> lib
  in --> lib
  lib -- "Output::Locations()" --> man
  lib -- "Output::Callback()" --> cb
  lib -- "Output::ToFolder()" --> out
  lib --> man
```

## Layers

Each layer only uses the layers below it.

```mermaid
flowchart TB
  pub["include/fbme/<br/>public API: fbme.h (C++), fbme_c.h (C), status.h"]
  capi["src/capi/<br/>C API over the C++ API"]
  engine["src/engine/<br/>the request pipeline"]
  formats["src/formats/<br/>ZIP, CAB structures"]
  codecs["src/codecs/<br/>Deflate, Deflate64, LZX, CRC-32"]
  license["src/license/<br/>FBM1, Ed25519"]
  platform["src/platform/<br/>files, mmap, threads, CPU governor"]
  core["src/core/<br/>arena, bit readers, text helpers"]
  ld["third_party/libdeflate"]
  cs["bindings/csharp/Fbme<br/>.NET wrapper over fbme_c.h"]

  cs --> pub
  pub --> capi --> engine
  engine --> formats & codecs & license
  codecs --> ld
  formats --> platform
  codecs --> platform
  license --> core
  engine --> platform --> core
```

### What each layer holds

| Path | Responsibility |
|---|---|
| `include/fbme/` | The public API. `fbme.h` holds `Context`, `Request`, `Match`, `Output`, `Manifest` and `FileRecord`. `fbme_c.h` is the stable C ABI. `status.h` holds `Status` and `Result<T>`. Everything under `src/` is internal. |
| `src/core/` | Arena allocator, bit readers, thread and archive caps, status names, text helpers (CP437, CP1252, UTF-8, DOS time). Also a slot ring and a scratch planner that are built and tested but not used yet. |
| `src/platform/` | Positioned file reads and memory maps (`file.h`), output files (`out_file.h`), virtual memory, CPU detection, the thread pool, the CPU governor, the fair semaphore, and the Windows fault guard (`guarded.h`). OS-specific code sits in `*_posix.cc` and `*_win.cc`. |
| `src/codecs/` | fbme's own Deflate/Deflate64 inflater (`inflate.h`), the LZX decoder (`lzx.h`), the libdeflate wrapper (`deflate.h`) and CRC-32 (`crc32.h`). |
| `src/formats/` | Raw archive structures: magic-byte detection (`detect.h`), the ZIP end record, central directory, extras and local headers (`zip.h`), and the CAB header, folders, files, data blocks and block checksum (`cab.h`). |
| `src/license/` | `FBM1` token checking with Ed25519 (`license.h`, `ed25519_verify.h`). See [features/licensing.md](features/licensing.md). |
| `src/engine/` | Everything that runs a request. See below. |
| `src/capi/` | `fbme_c.cc` turns C structs into C++ requests and back. |
| `bindings/csharp/Fbme/` | The .NET binding: P/Invoke over `fbme_c.h`, with the C structs mirrored field by field. |
| `third_party/libdeflate/` | Vendored libdeflate (MIT). The library ships only its decompressor and CRC-32 (`fbme_libdeflate`); its compressor is linked only into tests and benchmarks. |

## The engine

| File | Role |
|---|---|
| `context.cc`, `context_impl.h` | `Context::Impl` owns the shared state: the resolved limits, the verified license, the thread pool, three fair semaphores (open, active and inner archives), the scratch pool and the format registry. |
| `extract.cc` | `Extract()`: checks the license and the request, builds the matcher, picks the formats, and runs one of three paths (locations, decode, nested). |
| `matcher.h`, `glob.h` | Decides which directory entries are wanted. See [features/matching.md](features/matching.md). |
| `source.h` | One open input: a file read with `pread`, a memory map, or bytes in memory. |
| `archive_format.h`, `format_registry.h` | The interface every archive format implements, and the list of formats a Context knows (ZIP and CAB). |
| `zip_format.cc`, `zip_archive.cc` | ZIP: read the directory, plan read groups, decode. |
| `cab_format.cc`, `cab_archive.cc` | CAB: read the directory, walk data blocks, decode one folder per job. |
| `pipeline.cc` | Steps shared by all formats: `ProcessArchive` (open, detect, read the directory) and `RunJobs` (run the decoding jobs, largest first). |
| `nested.cc`, `zip_stream.cc` | Archives inside archives, and the inner ZIP streamed out of a CAB folder. See [features/nested-archives.md](features/nested-archives.md). |
| `file_sink.h` | Receives decoded bytes in order, re-cuts them into pieces, checks the CRC, and hands them to a consumer (the callback or the folder writer). |
| `folder_output.cc`, `out_path.cc` | Folder mode: plan and clean output paths, create folders, write files. |
| `scratch.h` | A pool of per-job working memory: an arena, a libdeflate decompressor and an fbme inflater. |
| `manifest.cc`, `manifest_builder.h` | Builds the Manifest from per-archive results, and exports JSON and CSV. |

## The format interface

The engine knows formats only through `ArchiveFormat` (`src/engine/archive_format.h`). A format can probe an input's first bytes (`ProbeHead`, `ProbeDeep`), read its directory into records (`ReadDirectory`), mark files it cannot decode (`CheckFiles`), and plan decoding jobs (`PlanJobs`). Matching, limits, CRC checks, chunking, folder output, scheduling and the Manifest stay in the engine. So ZIP and CAB share all of that code.

`FormatRegistry::Add` can append more formats, and a request can name formats with `Request::format` and `Request::inner_format`. There is no public function yet to add a format to a Context, so in practice only `"zip"` and `"cab"` exist.

## How the parts connect

1. The client creates a `Context` once. It resolves the caps, verifies the license, and starts the thread pool.
2. `Extract(context, request)` builds a `RequestState` that every job of the request shares: the matcher, the sink options, the stop flag and the running output total (`src/engine/request_state.h`).
3. `ProcessArchive` opens each input as a `Source`, detects its format, and calls the format's `ReadDirectory`. The result is an `ArchiveResult`: records in an arena, plus a private decode plan.
4. In the decoding modes, `RunJobs` asks each format for a `JobSet` and runs its units on the pool. Each unit decodes and pushes bytes through a `FileSink`.
5. `ManifestBuilder::Build` takes over the per-archive arenas and returns the Manifest.

```mermaid
sequenceDiagram
  autonumber
  participant App as Caller
  participant Ctx as Context
  participant X as Extract()
  participant PA as ProcessArchive
  participant F as ArchiveFormat (ZIP / CAB)
  participant RJ as RunJobs (thread pool)
  participant S as FileSink
  participant MB as ManifestBuilder

  App->>Ctx: create (caps, license, threads)
  Ctx->>Ctx: verify license, start pool
  App->>X: Extract(context, request)
  X->>X: check license and request, build matcher, RequestState
  loop each input
    X->>PA: open Source, detect format
    PA->>F: ReadDirectory
    F-->>PA: records + decode plan
  end
  alt Locations
    X->>MB: records with byte ranges
  else Callback or Folder
    X->>RJ: JobSet per archive, largest first
    RJ->>F: decode unit (inflate, LZX, nested)
    F->>S: bytes in order
    S->>S: re-cut pieces, check CRC
    S-->>App: callback, or file written
  end
  X->>MB: Build
  MB-->>App: Manifest
```

[data-flow.md](data-flow.md) follows one request through these steps.

## Errors

The library never throws. It is built with `-fno-exceptions -fno-rtti` (`cmake/FbmeFlags.cmake`). Every operation that can fail returns a `Status` (a code plus a detail number) or a `Result<T>`. A problem with one file or one archive goes into that record's status. Only an invalid request, or a missing or invalid license, fails the whole Manifest (`Manifest::status()`).
