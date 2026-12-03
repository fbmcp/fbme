<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Safety limits and statuses

Archives come from outside, so fbme checks every size and offset against the real data and caps what one request may produce. Problems are reported per record; only an invalid request or a license problem fails the whole Manifest.

## Limits (`Request::limits`, `include/fbme/fbme.h`)

| Field | Default | Guards against |
|---|---|---|
| `max_entries` | 10,000,000 per archive | huge directories |
| `max_name_length` | 4096 bytes | huge names |
| `max_total_output` | 1 TB | the sum of decoded sizes in one request |
| `max_ratio` | 1000 (`0` = off) | zip bombs: files of 1 MB or more that expand more than this |
| `max_whole_file` | `0` = memory budget ÷ threads, at least 64 MB | whole-file delivery of files too big for memory |
| `max_inner_archive` | `0` = memory budget ÷ `max_inner_archives`, at least 64 MB | inner archives decoded into memory |

Entries whose data overlap another entry's (a zip-bomb trick) are flagged on the later entry.

## Statuses (`include/fbme/status.h`)

Every record has a `Status`: a code and a detail number. `StatusCodeName()` (C: `fbme_status_name()`) gives the stable name, for example `"CrcMismatch"`. The C API uses the same numbers.

| Code | Meaning |
|---|---|
| `kOk` | Fine. |
| `kInvalidArgument` | The request is invalid (Manifest status). |
| `kTruncated` | The input ends too early. |
| `kBadSignature` | Not a ZIP or CAB, or a damaged header. |
| `kBadHuffmanTable`, `kCorruptData` | The compressed data are invalid. |
| `kCrcMismatch` | The decoded bytes do not match the ZIP CRC-32. |
| `kCabChecksumMismatch` | A CAB data block does not match its checksum. |
| `kUnsupported` | A multi-disk ZIP, or a method fbme does not decode. Detail: the ZIP method number or CAB `typeCompress`. |
| `kEncrypted` | The file is encrypted. Its location is still reported. |
| `kPathRejected` | A name with a NUL byte or longer than `max_name_length`; in folder mode also an unsafe output path. |
| `kLimitExceeded` | A limit was hit. Detail 0: more than `max_entries` (an archive record). 1: data overlap another file's. 2: too big for whole-file delivery. 3: ratio above `max_ratio`. 4: `max_total_output` reached. 5: inner archive above `max_inner_archive`. |
| `kMissingCabinet` | The file continues in another cabinet of a set. |
| `kSkippedKindMismatch` | The input is another archive kind than requested (archive record). |
| `kNoInnerArchive` | Nested kinds: no inner archive found (archive record). |
| `kDirectoryMismatch` | The directory's sizes do not fit the data, the file decoded to a different size, or a streamed inner ZIP's local header disagrees with its directory. |
| `kCancelled` | Not delivered because of a stop, a `CancelToken`, or `Overwrite::kError`. Detail 0: never started; 1: stopped part-way. |
| `kIo` | The OS failed to open, read or write. Detail: the OS error number. |
| `kAlreadyExists` | Folder mode: the path is taken (detail 0: on disk; 1: by an earlier file of the request; 2: a file is in the way of a folder). |
| `kLicenseMissing`, `kLicenseInvalid`, `kLicenseExpired` | No usable license (Manifest status). Detail: the `LicenseState`. See [licensing.md](licensing.md). |

`kOutOfMemory` and `kBusy` exist as codes too.

## Archive records

An input that was skipped or failed as a whole gets one record with `type = RecordType::kArchive` and only `source_file` and `status` set. `Manifest::Summary()` counts them as `archives_skipped` or `archives_failed`.
