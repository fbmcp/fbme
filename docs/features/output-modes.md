# Output Modes and Manifests

`fbme` supports three output modes configured via `Request::output`, and returns a `Manifest` describing every matched file and any archive-level errors or skips.

## 1. Locations Mode (`Output::Locations()`)

Decodes nothing. Reads archive directories and populates each `FileRecord::location` with exact byte locations in `source_file`:

| `LocationKind` | Meaning | `directly_readable` |
| --- | --- | --- |
| `kNone` | Archive record or failed entry | `false` |
| `kPhysicalRaw` | One contiguous byte range in `source_file` holding uncompressed bytes | `true` |
| `kPhysicalCompressed` | One byte range in `source_file` compressed with `FileRecord::method` | `false` |
| `kPhysicalExtents` | Multiple byte ranges in `source_file` to concatenate (e.g., stored CAB spanning blocks) | `true` |
| `kLogicalInFolder` | CAB `CFDATA` block payload ranges from folder start to file end; decode in order and slice `uncompressed_size` bytes at `logical_offset` | `false` |
| `kNested` | File inside a compressed inner archive; `ranges` and `logical_offset` are relative to the decoded inner archive (`FileRecord::inner`), with `inner_kind` giving its location kind | `false` |

Stored inner archives that occupy one contiguous range have their offsets folded directly into `source_file` and use plain location kinds rather than `kNested`.

## 2. Callback Mode (`Output::Callback(fn, options)`)

Decompresses matched entries and invokes `fn` with `(const FileRecord&, const Chunk&)` or `(const FileRecord&, ByteView)`. Callbacks must not throw.

Options (`CallbackOptions`):
- `parallel` (default `true`): invokes callbacks concurrently across worker threads for different files. When `false`, runs on one thread in input order and entry order.
- `whole_file` (default `false`): when `false`, delivers chunks of roughly `chunk_size` bytes (default `1 MB`). When `true`, delivers one call per file up to `Limits::max_whole_file`.
- `chunk_size` (default `1 MB`): target piece size in chunked mode; must be non-zero when `whole_file` is `false`.
- `verify_crc` (default `true`): verifies ZIP CRC-32 (or CAB block checksums) before delivering the chunk with `Chunk::last == true`.

Early termination via `CallbackAction`:
- `kContinue`: continue decoding.
- `kSkipRestOfFile`: stop decoding the current file (marks record `kCancelled` with detail `1` if not yet on `last`).
- `kStopArchive`: stop decoding remaining files in the current archive.
- `kStopAll`: stop the entire request.

## 3. Folder Mode (`Output::ToFolder(dir, options)`)

Decompresses matched entries and writes them under `dir` (created if needed), populating `FileRecord::disk_path` with the absolute normalized path.

To keep output deterministic under multithreaded decoding, folder mode plans all output paths on a single thread per archive window (`PlanOutputPaths` in `src/engine/folder_output.h`) before parallel decoding begins. Failed files (bad CRC, I/O error, cancellation) are deleted automatically (`RemoveOutput`).

Options (`FolderOptions`):
- `layout` (`FolderLayout`):
  - `kPerArchive` (default): `<archive name>/<path below request folder>` (duplicate archive stems become `name (1)`, `name (2)`, ...). For nested archives, includes the cleaned inner archive path.
  - `kRelativeToFolder`: `<path below request folder>` across all archives.
  - `kFlat`: `<file name>` only (collisions numbered `name (1).ext`, ...).
- `overwrite` (`Overwrite`, comparing paths ASCII case-insensitively):
  - `kOverwrite` (default): replace existing files on disk (never replaces directories).
  - `kSkip`: keep existing files; mark record `kAlreadyExists`.
  - `kError`: like `kSkip`, and stop the rest of the request (`kCancelled`).
  - `kRename`: write as `name (1).ext`, `name (2).ext`, ....
  - `kAlreadyExists` detail values: `0` (already on disk; `disk_path` names the existing file), `1` (earlier file in the same request claimed the path), `2` (a file blocks a required directory).
- `keep_timestamps` (default `true`): restores file modification time from archive metadata.
- `keep_attributes` (default `true`): restores Unix mode bits (never setting setuid, setgid, or sticky bits) or Windows read-only/hidden/system attributes.
- `durable` (default `false`): flushes each file to disk before reporting completion.
- `verify_crc` (default `true`): verifies ZIP CRC-32 / CAB block checksums before finalizing.

Internal chunk size for folder writes is `4 MB` (`kFolderChunk`). On Windows, `OutputTree::Drain()` waits for background file closes before `Extract()` returns.

## Manifest and Export

`Manifest` (`include/fbme/fbme.h`, `src/engine/manifest.cc`) holds all `FileRecord` entries in archive order then entry order, backed by moved archive `Arena` instances:

- `records()`, `size()`, `operator[]`, `begin()`, `end()`
- `Find(path)`: O(1) lookup of the first `RecordType::kFile` record with `path`
- `ForArchive(source_file)`: slice of records belonging to one input
- `Summary()`: returns `ManifestSummary` (`files_ok`, `files_failed`, `archives_processed`, `archives_skipped`, `archives_failed`, `bytes`)
- `status()`: request-level `Status` (e.g., `kInvalidArgument`, `kLicenseMissing`, `kLicenseExpired`)
- Serialization: `ToJson()`, `WriteJson(path)`, `ToCsv()`, `WriteCsv(path)`
