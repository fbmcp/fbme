<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Testing, fuzzing and CI

## Tests

```sh
cmake --preset release && cmake --build --preset release && ctest --preset release
```

GoogleTest is downloaded at configure time. `tests/CMakeLists.txt` passes a real license to every test as `FBME_LICENSE`: `FBME_LICENSE` at configure time, else `../fbmcp-l/fbme/issued/fbmcp-ci.lic` (docs/features/licensing.md).

- **Unit tests** cover each building block (`tests/*_test.cc`).
- **Test writers** make inputs no tool on macOS can: `tests/zip_builder.h` (ZIP edge cases), `tests/deflate_writer.h` (Deflate64 streams), `tests/cab_builder.h` (CABs) and `tests/lzx_writer.h` (an LZX encoder).
- **Real fixtures** from Info-ZIP and Python are in `testdata/zip/`; CABs in `testdata/cab/`.
- **Independent checks:** `tests/tools/verify_locations.py` (ctest `PythonVerifyZip`) compares locations, callback bytes and folder output with Python's `zipfile`. `tests/tools/verify_cab.py` (ctest `CabextractVerifyCab`) compares every CAB fixture with `cabextract`; it runs only when `cabextract` is installed.
- **Sanitizers:** presets `asan` (AddressSanitizer + UBSan) and `tsan` (ThreadSanitizer).

## Fuzzing (`fuzz/`)

```sh
cmake --preset fuzz && cmake --build --preset fuzz
./build/fuzz/fuzz/fbme_make_seeds seeds
./build/fuzz/fuzz/fbme_cab_fuzzer -max_total_time=600 corpus/cab seeds/cab
```

Targets: `fbme_zip_fuzzer`, `fbme_cab_fuzzer` (whole requests on arbitrary input, including the nested kinds), `fbme_inflate_fuzzer` (against libdeflate), `fbme_lzx_fuzzer`, `fbme_path_fuzzer` (output paths and the matcher's fast path). On macOS they need Homebrew LLVM's libFuzzer runtime.

The ZIP and CAB fuzzers call `Extract`, so they need a real `FBME_LICENSE` in the environment; without it every run stops at the license check.

## CI and releases (`.github/workflows/`)

Only a pushed `vX.Y.Z` tag starts CI; branches and pull requests run nothing. The tag must match the version in `CMakeLists.txt`. CI runs format and lint checks, the tests in `release`, `asan` and `tsan` on macOS, both Windows presets, and one minute of each fuzz target. Then it builds, tests and packages fbme for `macos-arm64`, `linux-x64`, `linux-arm64` and `windows-x64` (`fbme-X.Y.Z-<platform>.tar.gz`, `.zip` on Windows) and publishes them in a GitHub release with `fbme-X.Y.Z-SHA256SUMS.txt`. Every fbmcp repository releases the same way (the `fbmcp-release` skill in fbmcp-skills).

## Code style

Google C++ style, checked with `clang-format` and `clang-tidy`:

```sh
cmake --build --preset release --target format-check
cmake --build --preset release --target lint
```
