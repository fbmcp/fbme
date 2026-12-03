// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// One CAB input (docs/features/archive-formats.md): directory, matching
// and records with locations, then (in callback and folder mode) one
// decoding job per folder that holds a match.
//
// A folder is one compressed stream, so its files can only be reached by
// decoding it from the start. A job decodes its folder block by block,
// hands each matched file its bytes as they appear, and stops right after
// the last matched file.

#ifndef FBME_SRC_ENGINE_CAB_ARCHIVE_H_
#define FBME_SRC_ENGINE_CAB_ARCHIVE_H_

#include <atomic>
#include <cstdint>
#include <vector>

#include "src/engine/file_sink.h"
#include "src/engine/manifest_builder.h"
#include "src/engine/matcher.h"
#include "src/engine/request_state.h"
#include "src/engine/source.h"
#include "src/formats/cab.h"

namespace fbme::internal {

// One CFDATA block of a folder.
struct CabBlockRef {
  uint64_t offset = 0;     // Of its header in the source.
  uint64_t out_start = 0;  // Where its output starts in the decoded folder.
  uint16_t compressed = 0;
  uint16_t uncompressed = 0;
};

// A folder that holds at least one match.
struct CabFolderPlan {
  uint16_t compression = 0;  // typeCompress.
  // From the folder's first block to the one where the last match ends.
  std::vector<CabBlockRef> blocks;
  // The matched records of this folder, sorted by where they start in the
  // decoded folder, with those start offsets.
  std::vector<size_t> records;
  std::vector<uint64_t> starts;
};

struct CabPlan {
  uint8_t data_reserve = 0;
  std::vector<CabFolderPlan> folders;
};

// The plan ReadCabDirectory left in `result`, or null.
inline const CabPlan* CabPlanOf(const ArchiveResult& result) {
  return static_cast<const CabPlan*>(result.plan.get());
}

// Reads the directory and fills `result` with one record per match, each
// with its location, and result.plan with what decoding needs.
// `matcher` is the request's, or (nested kinds) the one that finds inner
// archives.
void ReadCabDirectory(const Source& source, RequestState& state,
                      const Matcher& matcher, ArchiveResult& result);

// Marks the records that cannot be decoded (unsupported method or window,
// limits) with their status.
void CheckCabFiles(const RequestState& state, ArchiveResult& result);

// The same checks for inner archive candidates, which are never delivered
// whole.
void CheckCabCandidates(const RequestState& state, ArchiveResult& result);

// One folder to decode.
struct CabJob {
  uint32_t archive;  // Index into the scheduler's window of archives.
  uint32_t folder;   // Index into CabPlan::folders.
  uint64_t work;     // Bytes to read and produce; bigger jobs start first.
};

// Appends a job for each folder that still has an Ok record (one set in
// `only`, if given).
void PlanCabJobs(uint32_t archive, const ArchiveResult& result,
                 std::vector<CabJob>& jobs,
                 const std::vector<bool>* only = nullptr);

// Decodes one folder and hands its matched files to the callback or the
// output folder, or into memory when `capture` is given (then only the
// records in capture->wanted), or to capture->stream if that is set.
void RunCabFolder(const Source& source, RequestState& state,
                  ArchiveResult& result, uint32_t folder,
                  std::atomic<bool>& archive_stop, Capture* capture = nullptr);

}  // namespace fbme::internal

#endif  // FBME_SRC_ENGINE_CAB_ARCHIVE_H_
