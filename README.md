# fbme

`fbme` (v4.1.0) is a C++20 native library for inspecting and extracting ZIP and CAB archives. It reads archive directories without decompressing unmatched entries, supports one-level nested archives (ZIP-in-CAB, CAB-in-ZIP, CAB-in-CAB), and exposes a C++20 API, a versioned C ABI (`libfbme`), and a NativeAOT-compatible C# binding (`Fbme`).

For the full documentation map, see [index.md](./index.md).

## What It Does

- Parses ZIP (including ZIP64 and prepended self-extracting stubs) and Microsoft CAB archives using magic-byte detection.
- Decompresses Stored, Deflate (via vendored `libdeflate` v1.26 and a streaming `Inflater`), Deflate64, MSZIP, and LZX (15–21-bit windows with E8 translation).
- Filters entries by folder, extension, filename glob, and relative path glob (`**`) before decompression.
- Produces output in three modes: byte-range locations (`Locations`), streaming or whole-file callbacks (`Callback`), or direct disk extraction (`ToFolder`).
- Enforces safety limits (entry count, name length, compression ratio, total output, overlapping ZIP ranges, path traversal rejection).
- Verifies `FBM1` Ed25519 license tokens and provides runtime attestation (`fbme_attest`).

## Prerequisites

- CMake >= 3.24
- C++20 and C11 compiler (Clang or GCC)
- Ninja or platform build generator
- Optional: Python 3 (for `PythonVerifyZip` test), `cabextract` (for `CabextractVerifyCab` test), `clang-tidy` (for the `lint` target), `llvm-profdata` (for PGO), Homebrew LLVM or `libclang-rt` (for libFuzzer), .NET 8 SDK (for `bindings/csharp/Fbme`)
- A valid `fbme` license in `FBME_LICENSE` (or `FBME_LICENSE_FILE` / `fbme.lic`) when running tests that execute `Extract()`

## Build and Test

Using the presets in `CMakePresets.json`:

```bash
# Release build (-O3, LTO, exploit mitigations)
cmake --preset release
cmake --build --preset release

# Run unit and verification tests (requires FBME_LICENSE in environment at configure time)
ctest --preset release --output-on-failure

# Debug build and tests
cmake --preset debug
cmake --build --preset debug
ctest --preset debug --output-on-failure
```

Other presets:

```bash
# AddressSanitizer + UndefinedBehaviorSanitizer
cmake --preset asan && cmake --build --preset asan && ctest --preset asan --output-on-failure

# ThreadSanitizer
cmake --preset tsan && cmake --build --preset tsan && ctest --preset tsan --output-on-failure

# Profile-guided optimization (PGO)
cmake --preset pgo-gen && cmake --build --preset pgo-gen --target pgo-train
cmake --preset pgo-use && cmake --build --preset pgo-use

# libFuzzer targets (Clang only)
cmake --preset fuzz && cmake --build --preset fuzz
```

C# binding:

```bash
dotnet build bindings/csharp/Fbme/Fbme.csproj -c Release
```

## Format and Lint

```bash
scripts/lint.sh                        # check every source file (needs uv)
scripts/lint.sh --fix                  # fix what the tools can fix
git config core.hooksPath .githooks    # once per clone: run the check before every commit
```

## Documentation

See [index.md](./index.md) for the complete list of architecture, system integration, and feature documents.
