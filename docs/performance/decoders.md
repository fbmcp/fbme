<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Decoders and checksums

fbme picks the fastest decoder for each case, and writes its own where no library fits.

| Data | Decoder |
|---|---|
| Deflate, whole file or at most one piece | libdeflate, straight into a buffer of the exact size (`src/codecs/deflate.h`) |
| Deflate bigger than one piece; all Deflate64 | fbme's inflater (`src/codecs/inflate.h`) |
| MSZIP (CAB) | fbme's inflater, whole-buffer mode with the previous 32 KB as history (`DecodeWithHistory`) |
| LZX (CAB) | fbme's LZX decoder (`src/codecs/lzx.h`) |
| CRC-32 | libdeflate's kernels: ARMv8 CRC32 + PMULL, or x86 PCLMULQDQ / VPCLMULQDQ, chosen at runtime (`src/codecs/crc32.h`) |
| CAB block checksum | XOR of 32-bit words, done two 64-bit words at a time |

## fbme's inflater (`src/codecs/inflate.cc`)

libdeflate only decodes whole buffers and has no Deflate64. fbme's inflater adds both, at the same speed.

- **Streaming with fixed memory.** It keeps one buffer `[64 KB history | piece | slack]`. When the piece is full, the new bytes are pushed out and the last 64 KB slide to the front. Matches never wrap around, so copy loops have no ring arithmetic.
- **Table layout** follows zlib: an 11-bit literal/length table and an 8-bit distance table, with subtables for longer codes. One 32-bit entry holds the symbol, its code length and its extra-bit count, so a symbol and its extra bits are consumed with one shift.
- **A fast loop without bounds checks** runs while at least 32 input bytes and 320 output bytes of room remain (`kFastInput`, `kFastRoom`, `src/codecs/inflate.cc:33`). It uses libdeflate's tricks: up to three literals per refill, preloading the next table entry before a match copy, and copying the first 32 or 40 bytes of a match unconditionally. A careful loop with every check handles the end.
- **Same verdicts as libdeflate.** It accepts and rejects exactly the same streams, including the odd corner cases. A test feeds 12,000 corrupted streams to both and requires the same result and the same bytes.

## Bit readers (`src/core/bit_reader.h`)

Both readers keep a 64-bit bit buffer with a refill that has no branches.

| Reader | Used by | Bit order | Refill |
|---|---|---|---|
| `LsbBitReader` | Deflate, MSZIP | least significant bit first | one unaligned 8-byte load; 56 bits guaranteed |
| `MsbWordBitReader` | LZX | most significant bit of each 16-bit word first | one 4-byte load, halves swapped; 32 bits guaranteed |

Past the end of the input, both feed zero bits and count them. A decoder checks `IsOverrun()` once at the end instead of on every read.

## LZX (`src/codecs/lzx.cc`)

LZX decodes 32 KB frames with windows from 32 KB to 2 MB. Huffman tables are read with one primary table indexed by the next 8–12 bits plus second-level tables. E8 translation (x86 CALL targets) is undone on a copy of the frame, never in the window, and the scan for `0xE8` bytes uses `memchr`. Frames before the next needed file are decoded without copying their output.

LZX has no fast loop yet: it refills its bit buffer before every symbol. It reaches about 0.43 GB/s (2 MB window, E8), against 1.19 GB/s for MSZIP.

## Compiler hints

Hot loops use `FBME_ALWAYS_INLINE` and `FBME_LIKELY` / `FBME_UNLIKELY` (`src/core/compiler.h`). The library is built with `-O3`, link-time optimisation, hidden symbols, and without exceptions or RTTI (`cmake/FbmeFlags.cmake`). See [pgo.md](pgo.md).

## Measured

`fbme_bench inflate` and `fbme_bench cab` on an Apple M4, one thread:

| Benchmark | Result |
|---|---|
| fbme inflater vs libdeflate, text (ratio 4.8) | 2.18 vs 2.10 GB/s |
| Same, text with 25% random blocks | 1.07 vs 1.13 GB/s |
| fbme inflater, streaming in 1 MB pieces | same as whole-buffer |
| CRC-32 | 65 GB/s |
| CAB folder: stored / MSZIP / LZX | 37.6 / 1.19 / 0.43 GB/s of output |
