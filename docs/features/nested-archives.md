# Nested Archives

`fbme` supports one-level nested archive extraction across all three output modes (`Locations`, `Callback`, `ToFolder`), implemented in `src/engine/nested.cc` and `src/engine/zip_stream.cc`.

## Supported Nesting Modes

Configured via `Request::kind`:
- `ArchiveKind::kZipWithCab`: outer ZIP archives containing inner CAB archives.
- `ArchiveKind::kCabWithZip`: outer CAB archives containing inner ZIP archives.
- `ArchiveKind::kCabWithCab`: outer CAB archives containing inner CAB archives.

Alternatively, `Request::format` and `Request::inner_format` can specify any pair of registered format names (`"zip"`, `"cab"`).

Nesting is strictly one level deep. An outer archive that is valid and processed but contains no matching inner archives emits an archive record with `StatusCode::kNoInnerArchive`.

## Inner Archive Discovery

- `Request::inner_folder`: restricts candidate inner archives to a folder inside the outer archive (`""` searches everywhere recursively).
- `Request::inner_detect`:
  - `InnerDetect::kExtensionThenMagic` (default): matches outer entries whose extension matches the inner format (`".cab"` or `".zip"`), then verifies the leading magic bytes. Entries with a misleading extension whose magic bytes do not match are silently skipped.
  - `InnerDetect::kMagicAll`: inspects every outer entry. For stored entries, reads the leading `probe_bytes()` directly; for compressed entries, runs a peek decode pass (`kPeekChunk = 64 KB`) to check magic bytes before deciding which candidates to process.

## Three Reading Strategies for Inner Archives

Inner candidates are processed in batches bounded by `ContextOptions::max_inner_archives` (default 4, hard max 8) using `Context::Impl::inner_archives` (`FairSemaphore`):

1. **Zero-copy slice**: if an inner archive is stored uncompressed in a single contiguous range (`LocationKind::kPhysicalRaw` and not encrypted), `fbme` wraps it with `Source::Slice` without copying or decompressing it. Its size is not limited by `Limits::max_inner_archive`, and its child records have their byte offsets folded directly into the outer `source_file` (`FoldSlice`).
2. **Streamed inner ZIP (`InnerZipMode::kStream`, default for `kCabWithZip`)**: when the outer format supports streaming capture (`CabFormat`, `can_stream_capture() == true`) and the inner format supports streamed reading (`ZipFormat`, `can_stream_inner() == true`), `StreamInnerZip` (`src/engine/zip_stream.h`, `src/engine/zip_stream.cc`) reads the inner ZIP front to back while its CAB folder is decoded in `1 MB` pieces (`kStreamChunk`), without holding the entire inner ZIP in memory:
   - Parses local headers in stream order, matches names against the request `Matcher`, and decodes/delivers matches on the fly (including Deflate entries using data descriptors / flag bit 3).
   - At the end of the stream, reads the central directory via a `Source::Window` tail view and verifies every delivered entry's name, offset, method, sizes, and CRC-32 against the central directory. Discrepancies mark the record `StatusCode::kDirectoryMismatch` (and delete the written file in folder mode). Missing central-directory matches are also reported as `kDirectoryMismatch`.
   - Falls back (`StreamedZip::End::kFallback`) to materialization when local headers cannot be followed (such as a Stored or encrypted entry with flag bit 3, unknown signature, damaged bit-3 Deflate stream, or misplaced central directory). `MergeMaterialized` then validates already-delivered records against the materialized central directory and suppresses duplicate delivery.
3. **Materialized in memory (`InnerZipMode::kMaterialize` or non-streamable inner archives)**: decodes the inner archive into a temporary buffer in `4 MB` chunks (`kCaptureChunk`), subject to:
   - `Limits::max_inner_archive` (when `0`, defaults to `max(memory_budget / max_inner_archives, 64 MB)`). Exceeding it marks the inner archive record `StatusCode::kLimitExceeded` (detail `5`).
   - `Limits::max_total_output` (materialized inner archive bytes are added to `RequestState::output_total` so a small outer archive cannot hide an oversized inner archive; exceeding it yields `StatusCode::kLimitExceeded` with detail `4`).
   - Child records are marked `LocationKind::kNested` with `inner_kind` recording their location kind inside the inner archive, and `FileRecord::inner` pointing to an `InnerArchive` descriptor (path, kind, format, method, size, crc32, and location in `source_file`).
