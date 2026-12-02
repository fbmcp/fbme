<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# fbme

fbme is a fast bare metal extractor. It is a C++ library (with a C API) that pulls only the files you ask for out of ZIP, CAB, ZIP-with-CAB and CAB-with-ZIP archives, as fast as the hardware allows.

> **Status: all 7 phases are built.** All four archive kinds (ZIP, CAB, ZIP-with-CAB, CAB-with-ZIP) work in all three output modes:
> - **Locations:** fbme tells you exactly where each matching file's bytes are.
> - **Callback:** fbme decodes each file and hands you its bytes, whole or in pieces, with early stop and cancellation.
> - **Folder:** fbme writes each file to disk, in one of three layouts, with safe names and a choice of what happens when a file already exists.
>
> A ZIP inside a CAB is streamed as the CAB decodes, and checked against its central directory at the end.
>
> The Windows code is written and has a CI job (`.github/workflows/ci.yml`), but it has not been compiled or run yet.

```cpp
fbme::Context ctx;
fbme::Request req{
    .archives = {"setup.zip"},
    .kind = fbme::ArchiveKind::kZip,
    .folder = "drivers/x64",
    .match = fbme::Match::Ext({".sys", ".inf"}),
    .output = fbme::Output::Locations(),
};
fbme::Manifest manifest = fbme::Extract(ctx, req);
for (const fbme::FileRecord& f : manifest) {
  // f.path, f.location.ranges[0].offset / .length, f.method, f.crc32 ...
}

// Or get the bytes: each file is decoded, CRC-checked and handed over in
// pieces (or whole, with {.whole_file = true}).
req.output = fbme::Output::Callback(
    [](const fbme::FileRecord& f, const fbme::Chunk& piece) { /* ... */ });

// Or write the files to disk; f.disk_path says where each one landed.
req.output = fbme::Output::ToFolder("out");
```

## Support

| | |
|---|---|
| Archive kinds | `kZip`, `kCab`, `kZipWithCab`, `kCabWithZip`, `kCabWithCab`: all done |
| ZIP methods | Stored, Deflate (libdeflate), Deflate64: all done |
| CAB methods | Stored, MSZIP, LZX (all window sizes, E8): all done. Quantum is not supported. Files split across a multi-cabinet set are reported as `kMissingCabinet`. |
| Platforms | macOS ARM64, Windows x86-64 |
| Outputs | byte locations, bytes to a callback, write to a folder: all done |

## Build

```sh
cmake --preset release
cmake --build --preset release
ctest --preset release
```

For the fastest build, use profile-guided optimisation: `cmake --preset pgo-gen && cmake --build --preset pgo-gen --target pgo-train`, then `cmake --preset pgo-use && cmake --build --preset pgo-use`.

Requirements: CMake 3.24+ and a C++20 compiler (Apple clang 15+, MSVC 2022, or clang-cl). GoogleTest is downloaded at configure time, for tests only.

## Docs

- [docs/quickstart.md](docs/quickstart.md): the three output modes, examples in C++, C and C#, reading bytes from locations, building, testing, benchmarking.
- [docs/architecture.md](docs/architecture.md): how fbme works inside.

## License

MIT, see [LICENSE](LICENSE). It bundles [libdeflate](https://github.com/ebiggers/libdeflate) (MIT), see `third_party/libdeflate/COPYING`.
