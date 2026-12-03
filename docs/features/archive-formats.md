<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Archive formats: ZIP and CAB

fbme reads ZIP and CAB archives. A request says which kind it wants with `Request::kind`.

| Kind | Inputs | Files matched |
|---|---|---|
| `kZip` | ZIP files | directly inside each ZIP |
| `kCab` | CAB files | directly inside each CAB |
| `kZipWithCab`, `kCabWithZip`, `kCabWithCab` | ZIP or CAB files | inside the archives found in each input (see [nested-archives.md](nested-archives.md)) |

## Detection

fbme detects an input's format from its first 8 bytes, never from its file name (`src/formats/detect.cc`).
- **ZIP:** `PK\3\4`, `PK\5\6`, or a spanning marker (`PK\7\8`, `PK00`).
- **CAB:** `MSCF` followed by a reserved field of zero.
- **ZIP with data in front** (a self-extracting `.exe`): if no magic matches, a valid ZIP end record at the end of the file still makes it a ZIP (`ProbeDeep` in `src/engine/zip_format.cc`).

An input of the wrong kind gets one archive record with `kSkippedKindMismatch`. An unknown input gets `kBadSignature`.

## ZIP support (`src/formats/zip.h`, `src/engine/zip_archive.cc`)

- **Methods decoded:** Stored, Deflate, Deflate64. Other methods are listed with their location but get `kUnsupported` when they must be decoded.
- **ZIP64**, including the ZIP64 extra field, which replaces only the 32-bit fields that are `0xFFFFFFFF`.
- **Prepended data:** if the stored directory offset is wrong by a fixed amount, fbme computes that amount and adds it to every offset.
- **Names:** UTF-8 when the flag says so, else code page 437. The Info-ZIP Unicode Path extra (`0x7075`) wins when its CRC matches. Invalid UTF-8 becomes U+FFFD, so the Manifest is always valid UTF-8.
- **Times:** from the NTFS extra (UTC), else the extended timestamp (UTC), else the DOS fields (local time, `modified_time_is_utc = false`).
- **Encryption:** encrypted entries (including WinZip AES, extra `0x9901`) get `kEncrypted`. Their location is still reported.
- **Not supported:** multi-disk archives (`kUnsupported`).

## CAB support (`src/formats/cab.h`, `src/engine/cab_archive.cc`)

A CAB stores files in **folders**. A folder is one compressed stream, and its files sit back to back inside it. A folder can only be decoded from its start.

- **Methods decoded:** Stored, MSZIP, and LZX with every window size (2^15 to 2^21) and E8 translation. Quantum gets `kUnsupported`.
- **No file CRC.** CAB has none, so `crc32` and `compressed_size` are 0. fbme checks each data block's checksum instead, when the CAB has one. A mismatch gives `kCabChecksumMismatch` to every file that needs that block.
- **Names:** UTF-8 when attribute `0x80` is set, else code page 1252. `\` becomes `/`.
- **`raw_method`** is the folder's `typeCompress`. For LZX, bits 8–12 hold the window size as a power of two.
- **Multi-cabinet sets are not joined.** A file that continues into another cabinet gets `kMissingCabinet`, even when all parts are in the request.

## Locations

Every record carries a `Location`: where its bytes are in `source_file`. In locations mode this is the whole answer.

| `location.kind` | Meaning | What the client does |
|---|---|---|
| `kPhysicalRaw` | One range is the file, as is. | Read it. |
| `kPhysicalExtents` | Several ranges, joined, are the file (a stored CAB folder, cut by block headers). | Read and join them. |
| `kPhysicalCompressed` | One range holds the file compressed with `method` (ZIP). | Decode it, then check `crc32`. |
| `kLogicalInFolder` | The payloads of a CAB folder's blocks, from the first block to the one where the file ends. | Decode them in order; the file is `uncompressed_size` bytes at `logical_offset`. |
| `kNested` | The file is inside an inner archive that is compressed in `source_file`. Ranges count from the start of the decoded inner archive; `inner_kind` says which kind they are. | Decode the inner archive first. |

`directly_readable` is true when no decoding is needed. When a client has no decoder for a location, it can ask for that file in callback mode instead; fbmcp-w's `auto` strategy does exactly this.
