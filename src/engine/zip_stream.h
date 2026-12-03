// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// kCabWithZip with InnerZipMode::kStream (docs/features/nested-archives.md):
// an inner ZIP read front to back while its CAB folder is decoded, never
// held whole.
//
// Every ZIP entry is preceded by a local header with its name, method and
// (usually) sizes, so the entries can be found in stream order:
//   local header -> data -> (data descriptor) -> next local header ...
// Each local name is matched against the request. A match is decoded on
// the fly and delivered; anything else is skipped. An entry whose sizes
// come only after its data (flag bit 3) is decoded anyway, as Deflate
// marks its own end.
//
// The central directory at the end is then the judge. Every delivered
// record is checked against it (name, offset, method, sizes, CRC), since a
// crafted ZIP can make its local headers lie. A record that disagrees gets
// kDirectoryMismatch, and in folder mode its file is deleted again. A
// matching file the directory lists but the stream did not show is
// reported with kDirectoryMismatch too.
//
// Streaming gives up (kFallback) when the local headers cannot be
// followed: a Stored or encrypted entry with bit 3 (its end cannot be
// found), an unknown signature, a damaged Deflate stream with bit 3, or a
// directory that is not where the stream ended. The caller then decodes
// the inner ZIP into memory and reads it like any ZIP, and
// MergeMaterialized keeps it from delivering the same files twice.

#ifndef FBME_SRC_ENGINE_ZIP_STREAM_H_
#define FBME_SRC_ENGINE_ZIP_STREAM_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "fbme/fbme.h"
#include "src/engine/file_sink.h"
#include "src/engine/manifest_builder.h"
#include "src/engine/request_state.h"
#include "src/engine/source.h"

namespace fbme::internal {

// A matched entry as its local header (and data descriptor) told it.
struct StreamedEntry {
  size_t record = 0;  // In the streamed ArchiveResult.
  uint64_t local_offset = 0;
  uint64_t data_offset = 0;
  std::string name;  // Raw bytes of the name used for matching.
  bool utf8 = false;
  bool encrypted = false;
  uint16_t method = 0;
  uint32_t crc32 = 0;
  uint64_t compressed_size = 0;
  uint64_t uncompressed_size = 0;
};

struct StreamedZip {
  enum class End : uint8_t {
    kDone,      // Streamed to the end and checked against the directory.
    kNotZip,    // Does not start like a ZIP: a file with a misleading name.
    kFallback,  // Materialize it; `entries` were already delivered.
    kFailed,    // Ended with `status`; the records so far stay.
  };
  End end = End::kDone;
  Status status;
  std::vector<StreamedEntry> entries;
};

struct ZipStreamTarget {
  ArchiveResult* result = nullptr;      // Records are appended here.
  const InnerArchive* inner = nullptr;  // Set on every record.
  std::string_view source_name;         // The outer archive (source_file).
  std::string_view prefix;  // Folder mode, kPerArchive: files go here.
  uint64_t size = 0;        // Bytes of the inner ZIP.
};

// Streams one inner ZIP whose bytes come from `bytes`.
StreamedZip StreamInnerZip(RequestState& state, const ZipStreamTarget& target,
                           PieceSource& bytes);

// After kFallback: checks the records already delivered (`streamed`, whose
// records are in `delivered`) against the directory of the materialized
// inner ZIP `zip`, and removes from `materialized` the records of those
// entries, so they are not delivered twice. With no `zip` (it could not
// be decoded), the delivered records cannot be checked and get
// kDirectoryMismatch.
void MergeMaterialized(RequestState& state, const Source* zip,
                       StreamedZip& streamed, ArchiveResult& delivered,
                       ArchiveResult& materialized);

}  // namespace fbme::internal

#endif  // FBME_SRC_ENGINE_ZIP_STREAM_H_
