# C ABI and C# Bindings

`fbme` exposes a stable C ABI in `include/fbme/fbme_c.h` (`src/capi/fbme_c.cc`) and a NativeAOT-compatible .NET 8 C# binding in `bindings/csharp/Fbme/`.

## C ABI (`include/fbme/fbme_c.h`)

### Struct-Size Versioning

Every struct passed across the C boundary begins with `uint32_t size`:
- `fbme_context_options`
- `fbme_license_info`
- `fbme_request`
- `fbme_file_record`

Callers set `s.size = sizeof(s)` before calling any API function. `src/capi/fbme_c.cc` copies `min(s->size, sizeof(T))` bytes (`UsableSize`), allowing newer versions of `libfbme` to append fields without breaking older callers.

### Exported C Functions

| Function | Purpose |
| --- | --- |
| `fbme_version()` | Returns library version string (`"4.0.0"`) |
| `fbme_status_name(int status)` | Returns short status code name (e.g., `"CrcMismatch"`) or `"Unknown"` |
| `fbme_attest(nonce[32], out_mac[64])` | Computes SHA-512 runtime integrity attestation MAC |
| `fbme_context_create(options, &out)` | Creates an `fbme_context` (`options` may be `NULL`) |
| `fbme_context_license_info(ctx, &out)` | Reads current `fbme_license_info` for a context |
| `fbme_verify_license(token, &out)` | Verifies an `FBM1` token offline |
| `fbme_context_destroy(ctx)` | Destroys a context |
| `fbme_cancel_token_create(&out)` | Allocates a cancellation token |
| `fbme_cancel_token_cancel(token)` | Signals cancellation from any thread |
| `fbme_cancel_token_destroy(token)` | Destroys a cancellation token |
| `fbme_extract(ctx, req, &out)` | Runs an extraction request and returns an `fbme_manifest` |
| `fbme_manifest_count(m)` | Returns total record count |
| `fbme_manifest_get(m, index, &out)` | Copies record `index` into `out` (strings valid until `fbme_manifest_free`) |
| `fbme_manifest_find(m, path, &index)` | Finds the index of the first file record matching `path` |
| `fbme_manifest_write_json(m, path)` | Writes manifest JSON to `path` |
| `fbme_manifest_write_csv(m, path)` | Writes manifest CSV to `path` |
| `fbme_manifest_free(m)` | Frees a manifest |

All functions return `FBME_OK` (`0`) or an `FBME_*` status code matching `fbme::StatusCode`. `fbme_extract` returns non-zero only for request-level failures (invalid arguments, out of memory, license errors); per-archive and per-file errors are recorded in the manifest records.

## C# Bindings (`bindings/csharp/Fbme/`)

`Fbme.csproj` targets `net8.0` with `<AllowUnsafeBlocks>true</AllowUnsafeBlocks>` and `<IsAotCompatible>true</IsAotCompatible>`. It does not bundle the native library.

### Key Types

- `FbmeLibrary`: registers a `DllImportResolver` that resolves `fbme` in this order:
  1. `FBME_LIBRARY` environment variable (exact file path; fails if invalid rather than falling back silently).
  2. `<AppContext.BaseDirectory>/runtimes/<rid>/native/<fileName>` (`libfbme.so`, `libfbme.dylib`, or `fbme.dll`).
  3. Default .NET library search paths.
- `FbmeContext`: `IDisposable` wrapper over `fbme_context` (`FbmeContextHandle`), exposing `Version`, `GetLicenseInfo()`, `VerifyLicense(token)`, and `Extract(request, onChunk, cancel)`.
- `FbmeRequest` & `FbmeContextOptions`: managed records mapping directly to `fbme_request` and `fbme_context_options`.
- `FbmeChunk` & `FbmeChunkHandler`: `ref struct` wrapping a zero-copy `ReadOnlySpan<byte>` inside an `[UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]` callback trampoline. Managed exceptions thrown inside `onChunk` are captured via `ExceptionDispatchInfo`, stop native extraction with `StopAll`, and are rethrown after `fbme_extract` returns. Chunks larger than `int.MaxValue` throw `NotSupportedException` (chunked mode is the default: `CallbackChunked = true`).
- `FbmeManifest`, `FbmeFileRecord`, `FbmeCancelToken`, `FbmeLicenseInfo`, `FbmeException`: managed wrappers with `SafeHandle` lifetime management and UTF-8 marshaling via `Utf8Arena`.
- `InternalsVisibleTo("Fbmcp.Native.Tests")`: allows `fbmcp-w` ABI tests to verify native struct layouts against `fbme_c.h`.
