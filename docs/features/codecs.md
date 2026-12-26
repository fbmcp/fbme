# Codecs and Checksums

`fbme` decompresses matched entries from ZIP and CAB archives using vendored `libdeflate` v1.26 and two custom C++20 decoders (`Inflater` and `LzxDecoder`).

## Supported Compression Methods

| Archive | Method | `fbme::Method` | Decoder | Notes |
| --- | --- | --- | --- | --- |
| ZIP / CAB | Stored / None | `kStored` | Direct copy / read | Zero decompression overhead |
| ZIP | Deflate (method 8) | `kDeflate` | `libdeflate` (whole-buffer) or `Inflater` (streaming) | Uses `libdeflate` when whole-file or `uncompressed_size <= chunk_size` and not streamed |
| ZIP | Deflate64 (method 9) | `kDeflate64` | `Inflater` (`InflateFormat::kDeflate64`) | 64 KB window, length code 285 with 16 extra bits, distance codes 30–31 |
| CAB | MSZIP (type 1) | `kMszip` | `Inflater::DecodeWithHistory` | Per-block Deflate stream with up to 32 KB history from the prior block |
| CAB | LZX (type 3) | `kLzx` | `LzxDecoder` | Window sizes 15–21 bits (32 KB to 2 MB), 32 KB frames, E8 translation |

Other methods parsed from archive headers (`kBzip2`, `kLzma`, `kZstd`, `kXz`, `kPpmd`, `kAes`, `kQuantum`, `kOther`) are reported in `FileRecord::method` and `FileRecord::raw_method` in `Locations` mode, and return `StatusCode::kUnsupported` (with `detail = raw_method`) or `StatusCode::kEncrypted` when decompression is requested.

## Whole-Buffer Deflate (`libdeflate`)

- Vendored in `third_party/libdeflate/` (`libdeflate` v1.26, built via `cmake/Libdeflate.cmake`).
- Wrapped in `src/codecs/deflate.h` (`InflateWithLibdeflate`).
- Maps `LIBDEFLATE_SHORT_OUTPUT` and `LIBDEFLATE_INSUFFICIENT_SPACE` to `StatusCode::kDirectoryMismatch`, and `LIBDEFLATE_BAD_DATA` to `StatusCode::kCorruptData`.
- One `libdeflate_decompressor*` is allocated per `Scratch` slot in `ScratchPool` and reused across jobs.

## Streaming Deflate and Deflate64 (`Inflater`)

Implemented in `src/codecs/inflate.h` and `src/codecs/inflate.cc`:

- Three entry points:
  - `DecodeWhole`: single-buffer Deflate or Deflate64 decode; requires exact output size match (`kDirectoryMismatch` otherwise).
  - `DecodeWithHistory`: decodes a block that can reference `history` bytes immediately preceding `out.data()` (used for CAB MSZIP 32 KB cross-block history).
  - `DecodeStream`: pull/push streaming (`InflatePullFn` / `InflatePushFn`) using a caller-provided sliding buffer of size `Inflater::StreamBufferSize(chunk) = 65536 + chunk + 65538 + 64`. Keeps the last 64 KB as history between chunks so matches never wrap around.
- Uses 11-bit primary literal/length table (`2342` entries), 8-bit distance table (`402` entries), and 7-bit precode table (`128` entries).
- Matches `libdeflate` edge-case handling for incomplete Huffman codes and invalid symbols (litlen 286/287 and plain-Deflate distance 30/31).

## CAB LZX (`LzxDecoder`)

Implemented in `src/codecs/lzx.h` and `src/codecs/lzx.cc`:

- Supports window sizes from `kMinWindowBits = 15` (32 KB) to `kMaxWindowBits = 21` (2 MB). Other window sizes return `StatusCode::kUnsupported`.
- Reads 16-bit little-endian words MSB-first via `MsbWordBitReader` (`src/core/bit_reader.h`).
- Supports all three LZX block types: verbatim (1), aligned-offset (2), and uncompressed (3), carrying repeat offsets (`R0`, `R1`, `R2`), delta-coded Huffman tree lengths, and the LZ77 window across 32 KB frames within a CAB folder.
- **E8 Intel CALL translation**: when the header flag is set and `frame_index < 32768`, undoes `0xE8` absolute-to-relative target translation on a copy of the decoded frame (`out`) rather than in the LZ77 history window, preserving untranslated bytes for subsequent matches.
- Passing `out = nullptr` to `DecodeFrame` advances decoder state while skipping frames not needed by any matched file.

## Integrity Verification

- **ZIP CRC-32** (`src/codecs/crc32.h`): uses `libdeflate_crc32` (runtime-dispatched ARMv8 CRC32/PMULL or x86 PCLMULQDQ/VPCLMULQDQ). Computed incrementally in `FileSink` (`src/engine/file_sink.cc`). When `verify_crc` is true (default), `FileSink` verifies the CRC-32 before delivering the final chunk (`Chunk::last == true`), failing with `StatusCode::kCrcMismatch` on mismatch.
- **CAB block checksums** (`src/formats/cab.cc`): CAB files do not store per-file CRCs. When a `CFDATA` block has a non-zero `checksum`, `CabBlockChecksumOk` verifies the 32-bit XOR checksum (accepting both payload-only and reserve+payload checksums for compatibility across CAB tools), failing with `StatusCode::kCabChecksumMismatch` on mismatch.
