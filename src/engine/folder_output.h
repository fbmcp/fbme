// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Output::ToFolder (docs/features/output-modes.md).
//
// Writing happens in two steps per window of archives:
//
// 1. PlanOutputPaths, on one thread, in input order: every matched file
//    gets its output path, after the path is cleaned and checked for
//    collisions with the files planned before it. Then each new folder is
//    created once, parents first. Because this runs in a fixed order, the
//    Manifest does not depend on thread timing.
// 2. Decoding jobs, on many threads: each file is created right before it
//    is decoded, written piece by piece, and deleted again if anything
//    fails (bad CRC, cancel, disk error).

#ifndef FBME_SRC_ENGINE_FOLDER_OUTPUT_H_
#define FBME_SRC_ENGINE_FOLDER_OUTPUT_H_

#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "fbme/fbme.h"
#include "src/engine/file_sink.h"
#include "src/engine/manifest_builder.h"
#include "src/engine/matcher.h"
#include "src/engine/request_state.h"
#include "src/platform/out_file.h"

namespace fbme::internal {

struct FolderState {
  FolderState(OutputTree t, const FolderOptions& o)
      : tree(std::move(t)), options(o) {}

  enum class Claim : uint8_t { kFile, kDir };

  OutputTree tree;
  const FolderOptions options;
  // kPerArchive: the folder name of each input, unique among the inputs.
  std::vector<std::string> archive_dirs;

  // Guards `claims` and `failed_dirs`, and the archive arenas when a file
  // is renamed while being written.
  std::mutex mutex;
  // Every output path of this request (folded keys), and the folders.
  std::unordered_map<std::string, Claim> claims;
  // Folders that could not be created, and why.
  std::unordered_map<std::string, Status> failed_dirs;
};

// Sets FolderState::archive_dirs for `inputs`.
void NameArchiveDirs(FolderState& folder, std::span<const ArchiveInput> inputs);

// Gives every Ok file record of `results` its disk_path, or a failing
// status, and creates the folders they need. In kPerArchive, the files of
// results[k] go below prefixes[k] (the archive's folder, and for nested
// kinds the inner archive's path).
void PlanOutputPaths(FolderState& folder, const Matcher& matcher,
                     std::span<ArchiveResult> results,
                     std::span<const std::string> prefixes);

// The same for one record of `archive`, whose files go below `prefix`.
// Streamed inner ZIPs use it: their records appear one at a time, in
// stream order.
void PlanOutputPath(FolderState& folder, const Matcher& matcher,
                    ArchiveResult& archive, FileRecord& r,
                    std::string_view prefix);

// Deletes the file written for `r` and clears its disk_path.
void RemoveOutput(FolderState& folder, FileRecord& r);

// Writes one file. Open() it before decoding, then hand it to a FileSink.
class FolderWriter final : public ChunkConsumer {
 public:
  FolderWriter(FolderState& folder, RequestState& state, FileRecord& record,
               ArchiveResult& archive)
      : folder_(folder), state_(state), record_(record), archive_(archive) {}

  // Creates the file, applying the Overwrite policy. On failure the record
  // must not be decoded; the status says why.
  Status Open();

  CallbackAction Consume(const FileRecord& record, const Chunk& chunk) override;
  Status End(Status status) override;

 private:
  // kRename: claims the next free "name (n).ext" and points the record at
  // it. Returns false when no number is free.
  // `leaf` keeps the planned file name across calls; `next` the number.
  bool ClaimRenamed(std::string& leaf, int& next);

  FolderState& folder_;
  RequestState& state_;
  FileRecord& record_;
  ArchiveResult& archive_;
  OutFile file_;
};

}  // namespace fbme::internal

#endif  // FBME_SRC_ENGINE_FOLDER_OUTPUT_H_
