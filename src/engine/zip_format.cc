// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// ZIP behind the ArchiveFormat interface (src/engine/zip_archive.h).

#include <algorithm>
#include <memory>
#include <vector>

#include "src/engine/archive_format.h"
#include "src/engine/manifest_builder.h"
#include "src/engine/source.h"
#include "src/engine/zip_archive.h"
#include "src/formats/detect.h"
#include "src/formats/zip.h"

namespace fbme::internal {

namespace {

// The read groups of one ZIP; each group is one unit.
class ZipJobSet final : public JobSet {
 public:
  size_t size() const override { return groups.size(); }
  uint64_t work(size_t unit) const override { return groups[unit].work; }
  void Run(size_t unit, const Source& source, RequestState& state,
           ArchiveResult& result, std::atomic<bool>& archive_stop,
           Capture* capture) override {
    RunZipGroup(source, state, result, jobs, groups[unit], archive_stop,
                capture);
  }

  std::vector<FileJob> jobs;
  std::vector<ReadGroup> groups;
};

class Zip final : public ArchiveFormat {
 public:
  std::string_view name() const override { return "zip"; }
  DetectedKind kind() const override { return DetectedKind::kZip; }
  std::span<const std::string> extensions() const override {
    return extensions_;
  }
  size_t probe_bytes() const override { return 8; }
  bool ProbeHead(std::span<const uint8_t> head) const override {
    return DetectFromHead(head) == DetectedKind::kZip;
  }
  bool ProbeDeep(const Source& source) const override {
    // A ZIP may have data in front of it (a self-extracting .exe). Only a
    // valid end record makes it a ZIP; reading the directory re-reads it
    // cheaply.
    if (source.size() == 0) return false;
    std::vector<uint8_t> tail(
        static_cast<size_t>(std::min<uint64_t>(source.size(), kZipMaxTail)));
    return source.Read(source.size() - tail.size(), tail).ok() &&
           ParseZipEnd(source, tail, source.size()).ok();
  }
  void ReadDirectory(const Source& source, RequestState& state,
                     const Matcher& matcher,
                     ArchiveResult& result) const override {
    ReadZipDirectory(source, state, matcher, result);
  }
  void CheckFiles(const RequestState& state, ArchiveResult& result,
                  bool candidates) const override {
    if (candidates) {
      CheckZipCandidates(state, result);
    } else {
      CheckZipFiles(state, result);
    }
  }
  std::unique_ptr<JobSet> PlanJobs(
      const RequestState& state, const ArchiveResult& result,
      const std::vector<bool>* only) const override {
    auto set = std::make_unique<ZipJobSet>();
    PlanZipGroups(0, state, result, set->jobs, set->groups, only);
    return set;
  }
  bool can_stream_inner() const override { return true; }

 private:
  const std::string extensions_[1] = {".zip"};
};

}  // namespace

const ArchiveFormat& ZipFormat() {
  static const Zip kFormat;
  return kFormat;
}

}  // namespace fbme::internal
