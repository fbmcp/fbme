# fbme Internal Architecture

`fbme` v4.0.0 is a C++20 archive extraction engine built around zero-exception error handling (`Status` / `Result<T>`), virtual-memory arenas, bounded concurrency, and direct directory parsing without decompressing unmatched entries.

## High-Level Module Layout

```text
include/fbme/          Public API: fbme.h (C++20), fbme_c.h (C ABI), status.h, export.h
src/capi/              C ABI bridge (fbme_c.cc) with struct-size versioning
src/engine/            Orchestration: Context, Extract, FormatRegistry, Matcher, Pipeline,
                       FolderOutput, FileSink, NestedWindow, ZipStream, Manifest, ScratchPool
src/formats/           Pure binary structure parsers (detect, zip, cab) — no decompression
src/codecs/            Decompressors (libdeflate wrapper, Inflater, LzxDecoder) and CRC-32
src/core/              Arena, bit readers, caps, scratch_plan, slot_ring, status, text
src/platform/          OS abstractions: file I/O, mmap, guarded copy, virtual memory,
                       CPU topology, ThreadPool, CpuGovernor, FairSemaphore
src/license/           Ed25519 FBM1 license verification, discovery, and runtime attestation
third_party/libdeflate Vendored libdeflate v1.26 (decompress + CRC-32 linked into libfbme)
bindings/csharp/Fbme/  NativeAOT-compatible .NET 8 P/Invoke wrapper
```

## Archive Format Abstraction

The engine interacts with archive formats through `internal::ArchiveFormat` (`src/engine/archive_format.h`), stored in an immutable `FormatRegistry` (`src/engine/format_registry.h`) inside each `Context::Impl`.

- Built-in formats: `ZipFormat()` (`"zip"`, extension `".zip"`) and `CabFormat()` (`"cab"`, extension `".cab"`).
- Detection (`FormatRegistry::Detect`): reads up to `probe_bytes()` (capped at `kMaxProbeBytes = 4096`) and calls `ProbeHead` on each format. If none match, it tries `ProbeDeep` (used by ZIP to locate an End of Central Directory record when data is prepended, such as a self-extracting stub).
- Directory reading (`ReadDirectory`): parses only archive metadata, runs `Matcher::Matches` on entry names, records `FileRecord` and `Location` entries into an archive-owned `Arena`, and constructs a format-specific decoding plan.
- Decoding (`PlanJobs` / `JobSet`): splits matched entries into parallel work units (ZIP read groups or CAB folders), sorted largest-first by estimated work.

## Execution Pipeline

`fbme::Extract(Context&, const Request&)` (`src/engine/extract.cc`) executes a request in five stages:

1. **License & validation**: calls `license::CheckCachedLicense` (O(1) cached status plus expiry timestamp check), validates request options, compiles `Matcher::Create`, resolves outer and optional inner `ArchiveFormat` pointers, and computes `whole_file_limit`.
2. **Locations-only fast path**: for non-nested `Output::Locations()`, dispatches one `ProcessArchive` task per input on `ctx.pool.ParallelFor`, bounded by `ctx.open_archives` (`FairSemaphore`). No data is decompressed.
3. **Windowed / sliding decode**:
   - In parallel `Output::Callback` mode with multiple archives, uses a sliding window of up to `max_active_archives` slots so each slot immediately advances to the next archive.
   - In `Output::ToFolder` or serial mode, processes fixed windows of up to `max_active_archives` archives: opens and reads directories, runs `PlanOutputPaths` on one thread in deterministic input/entry order, creates destination directories, and runs combined `JobSet` batches across the window.
4. **Nested extraction**: when `inner` format is set, delegates to `RunNested` (`src/engine/nested.cc`), which runs a sliding window over outer archives and batches inner candidates up to `max_inner_archives`.
5. **Manifest assembly**: moves all `ArchiveResult` records and their owning `Arena` instances into `Manifest` via `ManifestBuilder::Build`, preserving input order and entry order and building `by_path` and `by_archive` lookup maps.

## Codecs and Checksums

- **Vendored `libdeflate` v1.26** (`cmake/Libdeflate.cmake`):
  - Only `utils.c`, `arm/cpu_features.c`, `x86/cpu_features.c`, `deflate_decompress.c`, and `crc32.c` ship inside `libfbme`. `deflate_compress.c` is built as a separate static library (`fbme_libdeflate_compress`) for tests and benchmarks only.
  - Shared-library builds hide all `libdeflate_*` symbols (`-unexported_symbol,_libdeflate_*` on macOS, `--version-script` exporting `*fbme*` on Linux) so callers linking their own `libdeflate` do not hit symbol collisions.
  - Used for whole-buffer Deflate (`InflateWithLibdeflate`) and hardware-accelerated CRC-32 (`Crc32`).
- **Custom `Inflater`** (`src/codecs/inflate.h`, `src/codecs/inflate.cc`):
  - Handles streaming Deflate (fixed memory via a `[64 KB history | chunk | 65538-byte max match | 64-byte slack]` sliding buffer), Deflate64 (64 KB window, length code 285 with 16 extra bits, distance codes 30/31), and MSZIP blocks (`DecodeWithHistory`, referencing 32 KB of prior block output).
- **Custom `LzxDecoder`** (`src/codecs/lzx.h`, `src/codecs/lzx.cc`):
  - Decodes CAB LZX folders with 15–21-bit windows (32 KB to 2 MB), 32 KB output frames, verbatim/aligned/uncompressed blocks, `MsbWordBitReader`, and Intel E8 call translation on a copy of each frame (never mutating the LZ77 history window).

## Memory, Concurrency, and I/O

- **Virtual-memory `Arena`** (`src/core/arena.h`): reserves address space up front, commits physical pages on demand, allocates via bump pointer without moving pointers, rewinds in bulk, and chains up to 32 blocks if exhausted.
- **`ScratchPool`** (`src/engine/scratch.h`): lives in `Context::Impl` and leases one `Scratch` (a scratch `Arena`, `libdeflate_decompressor*`, `Inflater`, and lazy-initialized `LzxDecoder`) per concurrent job. On release, arenas rewind and trim committed memory above a small working set.
- **Bounded concurrency**:
  - `ThreadPool` (`src/platform/thread_pool.h`): fixed pool with caller-runs batches, atomic job counter on the hot path, brief worker spin before sleep, and optional `CpuGovernor`.
  - `CpuGovernor` (`src/platform/cpu_governor.h`): credit-based steady-clock pacer that caps average busy threads when `max_cpu_percent < 100`.
  - `FairSemaphore` (`src/platform/fair_semaphore.h`): FIFO ticket semaphore enforcing `max_open_archives`, `max_active_archives`, and `max_inner_archives` across all concurrent requests on a `Context`.
- **Archive `Source` I/O** (`src/engine/source.h`, `src/engine/source.cc`):
  - Supports disk files, client memory spans, zero-copy `Slice` views (for stored inner archives), and `Window` views (for streamed inner ZIP tails).
  - `IoMode::kAuto` memory-maps local files >= `map_threshold` (default 16 MB) and uses positioned reads (`pread` / `ReadFile`) otherwise.
  - Coalesces nearby local header reads within `coalesce_gap` (default 64 KB) and groups nearby ZIP data reads up to 4 MB (`kMaxGroupBytes`).
  - On Windows, mapped file reads always copy through `GuardedCopy` (`src/platform/guarded_win.c`) using SEH to convert `EXCEPTION_IN_PAGE_ERROR` into `StatusCode::kIo`.

## Safety Limits and Defenses

- **Zip-bomb and resource limits** (`Limits` in `include/fbme/fbme.h`):
  - `max_entries` (default 10,000,000 per archive).
  - `max_name_length` (default 4,096 bytes; NUL bytes in names also yield `kPathRejected`).
  - `max_total_output` (default 1 TB across a request, tracked atomically including materialized inner archives).
  - `max_ratio` (default 1000 for files >= 1 MB; 0 disables).
  - `FlagOverlaps` (`src/engine/zip_archive.cc`): sorts ZIP entry byte ranges and rejects overlapping ranges with `kLimitExceeded` (detail `1`).
  - `max_whole_file` and `max_inner_archive` bound single-buffer memory usage.
- **Output path sanitization** (`src/engine/out_path.cc`):
  - Rejects empty components, `.`, `..`, components > `kMaxComponentBytes`, embedded NUL/`/`/`\`, control characters `< 0x20`, Windows forbidden characters (`<>:"|?*`), trailing dots/spaces, and Windows device names (`CON`, `PRN`, `AUX`, `NUL`, `COM0–9`, `LPT0–9`, including superscript digits `¹²³`).
  - `Output::ToFolder` never sets setuid, setgid, or sticky permission bits, deletes partially written files on failure, and resolves case-insensitive collisions deterministically via `FolderState::claims`.

## Licensing and Integrity

- `src/license/license.cc` verifies `FBM1.<base64url-json>.<base64url-ed25519-sig>` tokens against XOR-masked compiled-in production Ed25519 keys (`src/license/pubkeys.generated.h`) with `FBME_BUILD_EPOCH` as a clock-skew floor.
- `license.cc` and `ed25519_verify.cc` are compiled with `FBME_OBFUSCATE_FLAGS` (`-O3 -fomit-frame-pointer -ffunction-sections -fdata-sections` plus `-fno-semantic-interposition` on Linux; `/Oi /Ob1` on MSVC).
- `fbme_attest` (`src/license/license.cc`) runs an Ed25519 self-test (valid and tampered vectors) and returns a SHA-512 MAC over `"FBMATTEST1|fbme|<version>|<nonce>|<pubkey>"`.

## C ABI and Bindings

- `include/fbme/fbme_c.h` and `src/capi/fbme_c.cc` expose an `extern "C"` ABI where every input/output struct begins with `uint32_t size` set to `sizeof(struct)`. `UsableSize()` copies the minimum of caller and library struct sizes for forward/backward ABI compatibility.
- Static assertions enforce layout equivalence between `fbme_byte_range` and `fbme::ByteRange` and enum alignment between C constants and C++ enums.
- `bindings/csharp/Fbme/` provides a `net8.0`, `IsAotCompatible` C# wrapper using `LibraryImport` / `[UnmanagedCallersOnly]` callbacks and `FbmeLibrary` dynamic library resolution.

## Build, Hardening, PGO, and Fuzzing

- **Targets** (`CMakeLists.txt`): `fbme_objects` compiled once and linked into `fbme` (static, `fbme_static` on Windows) and `fbme_shared` (`libfbme.so` / `libfbme.dylib` / `fbme.dll`, version `4.0.0`, SOVERSION `4`).
- **No exceptions / no RTTI**: enforced on library targets via `cmake/FbmeFlags.cmake`.
- **Exploit mitigations** (`cmake/FbmeHardening.cmake`, `FBME_HARDEN=ON` by default, disabled in sanitizer/fuzzer builds):
  - POSIX: `-fstack-protector-strong`, `-fstack-clash-protection` (when supported); on Linux additionally `-D_FORTIFY_SOURCE=2` (non-Debug), `-Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack`.
  - MSVC: `/GS /guard:cf` and `/guard:cf /DYNAMICBASE /NXCOMPAT`.
- **LTO & stripping**: IPO enabled in `Release` / `RelWithDebInfo` when `FBME_LTO=ON` and sanitizers are off; Release link flags strip symbols and dead-strip sections.
- **PGO** (`cmake/Pgo.cmake`): `pgo-gen` instruments both `fbme` and vendored `libdeflate`, `pgo-train` runs `fbme_bench` and merges profiles (`llvm-profdata`), and `pgo-use` rebuilds with the merged profile.
- **Fuzzing** (`fuzz/CMakeLists.txt`): 5 libFuzzer targets (`fbme_cab_fuzzer`, `fbme_inflate_fuzzer`, `fbme_lzx_fuzzer`, `fbme_path_fuzzer`, `fbme_zip_fuzzer`) plus `fbme_make_seeds`.
