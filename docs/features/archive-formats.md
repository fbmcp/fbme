# Archive Formats

`fbme` parses ZIP and Microsoft CAB archives by reading only their metadata structures before decompressing any matched file. Format identification relies on magic bytes rather than file extensions.

## Format Detection

Detection is implemented in `src/formats/detect.cc` and `src/engine/format_registry.cc`:

- **Head probe (`ProbeHead`)**: reads up to `kMaxProbeBytes` (4,096 bytes) from offset 0.
  - **CAB**: 4-byte signature `0x4643534D` (`"MSCF"`) followed by 4 zero reserved bytes at offset 4.
  - **ZIP**: 4-byte signature `0x04034B50` (`PK\x03\x04`, local file header), `0x06054B50` (`PK\x05\x06`, empty archive EOCD), `0x08074B50` (`PK\x07\x08`, spanning marker), or `0x30304B50` (`PK00`).
- **Deep probe (`ProbeDeep`)**: invoked only if no format matches `ProbeHead`. ZIP scans the tail of the input (up to `kZipMaxTail = 22 + 65535 + 20` bytes) for an End of Central Directory (EOCD) record, allowing self-extracting executables and archives with prepended stubs to be recognized.
- If an input's detected format does not match the request's expected outer format, `fbme` emits a `RecordType::kArchive` record with `StatusCode::kSkippedKindMismatch`.

## ZIP and ZIP64 Parsing

Implemented in `src/formats/zip.h`, `src/formats/zip.cc`, and `src/engine/zip_archive.cc`:

- **EOCD & prepended data**: `ParseZipEnd` locates the EOCD record, resolves ZIP64 EOCD locator (`0x07064B50`) and ZIP64 EOCD (`0x06064B50`) when present, and computes a signed offset `delta` to adjust all stored offsets when data is prepended before the archive.
- **Central directory walk**: `ForEachZipCentralEntry` walks 46-byte central directory headers (`0x02014B50`) in a single pass and applies `Matcher::Matches` before allocating `FileRecord` state or decoding ZIP64 extra fields.
- **ZIP64 extra fields**: `ApplyZip64Extra` replaces `0xFFFFFFFF` / `0xFFFF` sentinel values for uncompressed size, compressed size, local header offset, and disk start on matched entries.
- **File names and encodings**:
  - Uses UTF-8 directly when general purpose bit 11 (`0x0800`) is set.
  - Checks the Info-ZIP Unicode Path extra field (`0x7075`) when bit 11 is clear and validates its CRC-32 against the raw entry name.
  - Falls back to CP437 (`LegacyCodePage::kCp437`) otherwise, normalizing path separators to `'/'`, stripping leading separators, and replacing invalid UTF-8 with `U+FFFD` (`NormalizeEntryName`).
- **Timestamps and attributes**: `ZipDetails` extracts DOS timestamps, UTC timestamps from extra fields when present (`modified_time_is_utc`), DOS/Windows attributes, Unix `st_mode` (`unix_mode`) for Unix-created entries, encryption flag (`flags & 0x0001`), and compression method (`Method` + `raw_method`).
- **Local headers**: `ReadZipDataOffsets` reads 30-byte local file headers (`0x04034B50`) only for matched entries, coalescing reads within `IoOptions::coalesce_gap` (default 64 KB) to compute exact data offsets.

## CAB Parsing

Implemented in `src/formats/cab.h`, `src/formats/cab.cc`, and `src/engine/cab_archive.cc`:

- **Header (`CFHEADER`, 36 bytes)**: `ParseCabHeader` validates `"MSCF"`, cabinet size, `coffFiles` offset, folder count, file count, flags (`kCabPrevCabinet`, `kCabNextCabinet`, `kCabReservePresent`), reserve sizes (`header_reserve`, `folder_reserve`, `data_reserve`), and optional previous/next cabinet names.
- **Folder table (`CFFOLDER`)**: `ParseCabFolders` parses each folder's starting data offset (`coffCabStart`), block count, and `typeCompress` (low 4 bits: `kNone = 0`, `kMszip = 1`, `kQuantum = 2`, `kLzx = 3`; bits 8–12: LZX window bits 15–21).
- **File table (`CFFILE`)**: `ForEachCabFile` walks null-terminated entry names. Entries with attribute bit `0x80` (`kCabNameIsUtf8`) are treated as UTF-8; others decode as CP1252 (`LegacyCodePage::kCp1252`).
- **Data blocks (`CFDATA`)**: `WalkBlocks` reads only the block headers needed to cover the matched files in each folder (each block decodes to at most `kCabMaxBlockOutput = 32,768` bytes).
- **Multi-cabinet sets**: files referencing `kCabContinuedFromPrev` (`0xFFFD`), `kCabContinuedToNext` (`0xFFFE`), `kCabContinuedPrevAndNext` (`0xFFFF`), a first folder continued from a previous cabinet, or a `CFDATA` block with `cbUncomp == 0` are marked `StatusCode::kMissingCabinet`.

## Format Registry and Named Formats

Each `Context::Impl` owns a `FormatRegistry` (`src/engine/format_registry.h`) pre-populated with `"zip"` (`ZipFormat()`) and `"cab"` (`CabFormat()`).

- `Request::format` and `Request::inner_format` can select formats by name (`"zip"`, `"cab"`) instead of `Request::kind`.
- Passing an unknown format name, or setting `inner_format` without `format`, returns a `Manifest` with `StatusCode::kInvalidArgument`.
- Every `FileRecord` reports both `archive_kind` (`DetectedKind`) and `format` (`"zip"`, `"cab"`, or `""`).
