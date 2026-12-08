<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# fbme

fbme is a fast bare metal extractor. It is a C++20 library with a C API that pulls only the files you ask for out of ZIP and CAB archives, including CABs inside ZIPs and ZIPs inside CABs. It reads only the archive directories, keeps only matching files, and either reports where their bytes are, hands the bytes to a callback, or writes them to a folder.

```cpp
fbme::Context ctx;
fbme::Request req{
    .archives = {"setup.zip"},
    .kind = fbme::ArchiveKind::kZip,
    .folder = "drivers/x64",
    .match = fbme::Match::Ext({".sys", ".inf"}),
    .output = fbme::Output::Locations(),  // or Callback(fn), ToFolder("out")
};
fbme::Manifest manifest = fbme::Extract(ctx, req);
```

A license token is required to run requests ([docs/features/licensing.md](docs/features/licensing.md)).

## Build and test

Requirements: CMake 3.24+ and a C++20 compiler (Apple clang 15+, MSVC 2022, or clang-cl). Platforms: macOS ARM64, Linux x64 and ARM64, and Windows x64 (MSVC and clang-cl), each built and tested in CI.

```sh
cmake --preset release
cmake --build --preset release
ctest --preset release
```

Link with `fbme::fbme` (static) or `fbme::fbme_shared`, and include `fbme/fbme.h` or `fbme/fbme_c.h`.

Every build has exploit mitigations on (`FBME_HARDEN`, `cmake/FbmeHardening.cmake`): stack protector, `_FORTIFY_SOURCE`, stack clash probes, full RELRO on Linux and Control Flow Guard on Windows. Sanitizer and fuzzer builds leave them off.

## Documentation

- [docs/architecture.md](docs/architecture.md): layers and modules
- [docs/data-flow.md](docs/data-flow.md): one request, end to end
- [docs/testing.md](docs/testing.md): tests, fuzzing, CI
- Features
  - [archive-formats.md](docs/features/archive-formats.md): ZIP, CAB, detection, locations
  - [matching.md](docs/features/matching.md): folder, extensions, globs
  - [output-modes.md](docs/features/output-modes.md): locations, callback, folder
  - [nested-archives.md](docs/features/nested-archives.md): archives inside archives
  - [limits-and-statuses.md](docs/features/limits-and-statuses.md): safety limits and status codes
  - [context.md](docs/features/context.md): threads, caps, memory budget, CPU limit
  - [c-api.md](docs/features/c-api.md): the C API and its C# binding (`bindings/csharp`)
  - [licensing.md](docs/features/licensing.md): license tokens
- Performance
  - [memory.md](docs/performance/memory.md): arenas, scratch reuse
  - [io.md](docs/performance/io.md): reads, maps, merged reads
  - [directory-filtering.md](docs/performance/directory-filtering.md): matching while walking the directory
  - [scheduling.md](docs/performance/scheduling.md): thread pool, windows, CPU governor
  - [decoders.md](docs/performance/decoders.md): inflater, LZX, CRC
  - [folder-writes.md](docs/performance/folder-writes.md): writing files
  - [pgo.md](docs/performance/pgo.md): build flags and PGO
  - [benchmarks.md](docs/performance/benchmarks.md): `fbme_bench`

## License

MIT, see [LICENSE](LICENSE). It bundles [libdeflate](https://github.com/ebiggers/libdeflate) (MIT), see `third_party/libdeflate/COPYING`.
