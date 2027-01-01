# AGENTS.md

Mandatory rules for agents working on `fbme`.

## Documentation Structure

Keep documentation organized in this exact layout:

- `README.md` — Flat, starter-friendly overview (what `fbme` does, prerequisites, build/test commands) with a direct link to `[index.md](./index.md)`. Keep detailed design and reference material out of `README.md`.
- `index.md` — Complete map of every Markdown document in the repository (`README.md`, `AGENTS.md`, `docs/architecture.md`, `docs/system-architecture.md`, and every `docs/features/*.md`), using relative links and a one-sentence purpose for each. Update `index.md` whenever a document is added, renamed, or removed.
- `docs/architecture.md` — Internal architecture grounded in `include/`, `src/`, `bindings/`, `cmake/`, and `CMakeLists.txt`.
- `docs/system-architecture.md` — Integration of `fbme` within `fbmcp-suite`.
- `docs/features/<feature>.md` — One focused document per concrete implemented feature.

## Source of Truth and Content Rules

- Treat source code, headers, build scripts, and tests as the sole source of truth. Verify every symbol, flag, default, and behavior in code before documenting it.
- Document only implemented behavior. Do not write roadmaps, speculative designs, unimplemented ideas, or placeholders (no `TODO`, `TBD`, `FIXME`, `planned`, `future`, `coming soon`, or `left for later`).
- Use technical, simple, direct, and grounded prose. Avoid marketing language and rhetorical filler (do not use phrases such as "not only ... but also ...", "seamlessly", "leverages", or "empowers").
- **No documents in code comments.** Never name, link to, or cite a documentation file (`*.md`) in a code comment, docstring, or configuration-file comment. Write the reason in the comment itself. When you edit a comment that names one, remove the reference. Files the program reads or packages at run time are not documentation files.

## Repository Layout

```text
fbme/
├── CMakeLists.txt             # Top-level CMake project (v4.1.0, C++20 / C11)
├── CMakePresets.json          # Configure, build, and test presets
├── cmake/                     # Compiler flags, hardening, vendored libdeflate, PGO, style targets
├── include/fbme/              # Public C++ (fbme.h, status.h, export.h) and C (fbme_c.h) headers
├── src/
│   ├── capi/                  # C ABI implementation (fbme_c.cc)
│   ├── codecs/                # Deflate/Deflate64 Inflater, libdeflate wrappers, LZX, CRC-32
│   ├── core/                  # Arena, bit readers, caps, scratch plan, slot ring, status, text
│   ├── engine/                # Context, Extract, pipeline, formats, matcher, globs, sinks, nested
│   ├── formats/               # ZIP/ZIP64 and CAB binary structure parsers, magic detection
│   ├── license/               # FBM1 Ed25519 verification, attestation, generated public keys
│   └── platform/              # CPU info, CpuGovernor, FairSemaphore, ThreadPool, file/mmap/VM
├── bindings/csharp/Fbme/      # NativeAOT-compatible C# P/Invoke wrapper (net8.0)
├── third_party/libdeflate/    # Vendored libdeflate v1.26 (decompression + CRC-32; compress for tests/bench)
├── tests/                     # GoogleTest suite, C smoke test, Python/cabextract verifiers
├── bench/                     # Micro-benchmark harness (fbme_bench)
├── fuzz/                      # libFuzzer targets and seed generator
├── scripts/                   # FBMINT1 release manifest signing and verification (Node.js)
├── testdata/                  # ZIP, CAB, and license test fixtures
└── docs/                      # Architecture and feature documentation
```

## Format and Lint

- Run `scripts/lint.sh --fix` after every change; `scripts/lint.sh` must pass. The release pipeline runs it as the `lint` job, and `.githooks/pre-commit` runs it before a commit in clones where `git config core.hooksPath .githooks` is set.
- `scripts/lint.sh` uses fixed tool versions. It skips vendored and generated files.
- Run `scripts/scan.sh` before a release and after changing packages; it needs Docker and `uv`. It looks for secrets, packages with known weaknesses, and dangerous code. `.github/workflows/security.yml` runs it on pull requests, on `main`, every week and in the release pipeline. An exception (`.gitleaks.toml`, or a `nosemgrep` comment on the line) says why.

## Build, Test, and Style Commands

Core library rules from `cmake/FbmeFlags.cmake`: the library compiles with `-fno-exceptions -fno-rtti`, hidden symbol visibility by default, and no thrown exceptions across the API.

```bash
# Configure and build (presets: release, relwithdebinfo, debug, asan, tsan, fuzz, pgo-gen, pgo-use)
cmake --preset release
cmake --build --preset release

# Run tests (set FBME_LICENSE in the environment before configuring)
ctest --preset release --output-on-failure

# Run benchmarks
./build/release/bench/fbme_bench [filter]

# clang-tidy (Google C++ style)
cmake --build --preset debug --target lint

# PGO two-step build
cmake --preset pgo-gen && cmake --build --preset pgo-gen --target pgo-train
cmake --preset pgo-use && cmake --build --preset pgo-use

# Fuzzing (Clang only)
cmake --preset fuzz && cmake --build --preset fuzz
./build/fuzz/fuzz/fbme_make_seeds seeds
./build/fuzz/fuzz/fbme_zip_fuzzer -max_total_time=60 corpus/zip seeds/zip

# C# bindings
dotnet build bindings/csharp/Fbme/Fbme.csproj -c Release
```
