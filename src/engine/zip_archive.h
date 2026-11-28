// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// One ZIP input: directory, matching and records with locations, then (in
// callback and folder mode) the decoding jobs for the matched files.

#ifndef FBME_SRC_ENGINE_ZIP_ARCHIVE_H_
#define FBME_SRC_ENGINE_ZIP_ARCHIVE_H_

#include <atomic>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "src/engine/file_sink.h"
#include "src/engine/manifest_builder.h"
#include "src/engine/matcher.h"
#include "src/engine/request_state.h"
#include "src/engine/source.h"
#include "src/formats/zip.h"

namespace fbme::internal {

// Reads the directory and fills `result` with one record per match, each
// with its location.
// `matcher` is the request's, or (nested kinds) the one that finds inner
// archives.
void ReadZipDirectory(const Source& source, RequestState& state,
                      const Matcher& matcher, ArchiveResult& result);

// Marks the records that cannot be decoded (encrypted, unsupported
// method, limits) with their status.
void CheckZipFiles(const RequestState& state, ArchiveResult& result);

// The same checks for inner archive candidates, which are never delivered
// whole.
void CheckZipCandidates(const RequestState& state, ArchiveResult& result);

// The name to use for `e`: its Info-ZIP Unicode Path if it has a valid
// one, else its raw name. Sets `utf8` to how the name is encoded.
std::span<const uint8_t> ZipEntryName(const ZipCentralEntry& e, bool& utf8);

// The record of one entry (from the central directory, or a local header
// of a streamed inner ZIP), without a location. ZIP64 sizes are applied;
// a bad name or ZIP64 field is its status.
FileRecord MakeZipRecord(Arena& arena, ZipCentralEntry& entry,
                         std::span<const uint8_t> name, bool utf8,
                         std::string_view source_name, const Limits& limits);

// Why a record cannot be decoded (encrypted, unsupported method, limits),
// or Ok. `whole_file`: it must also fit in one buffer.
Status CheckZipRecord(const FileRecord& r, const RequestState& state,
                      bool whole_file);

// One file to decode.
struct FileJob {
  size_t record;
  uint64_t offset;  // Of the compressed data in the source.
  uint64_t size;    // Compressed size.
};

// Neighbouring files read with one read and decoded by one job.
struct ReadGroup {
  uint32_t archive;  // Index into the scheduler's window of archives.
  uint32_t first;    // Index of the first job.
  uint32_t count;
  uint64_t offset;
  uint64_t length;
  uint64_t work;  // Bytes to read and produce; bigger groups start first.
};

// Appends the jobs and groups for the Ok records of `result` (only those
// set in `only`, if given).
void PlanZipGroups(uint32_t archive, const RequestState& state,
                   const ArchiveResult& result, std::vector<FileJob>& jobs,
                   std::vector<ReadGroup>& groups,
                   const std::vector<bool>* only = nullptr);

// Decodes one group and hands its files to the callback or the folder,
// or into memory when `capture` is given.
void RunZipGroup(const Source& source, RequestState& state,
                 ArchiveResult& result, std::span<const FileJob> jobs,
                 const ReadGroup& group, std::atomic<bool>& archive_stop,
                 Capture* capture = nullptr);

}  // namespace fbme::internal

#endif  // FBME_SRC_ENGINE_ZIP_ARCHIVE_H_
