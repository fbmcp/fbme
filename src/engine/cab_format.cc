// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// CAB behind the ArchiveFormat interface (src/engine/cab_archive.h).

#include <memory>
#include <vector>

#include "src/engine/archive_format.h"
#include "src/engine/cab_archive.h"
#include "src/engine/manifest_builder.h"
#include "src/engine/source.h"
#include "src/formats/detect.h"

namespace fbme::internal {

namespace {

// The folders of one CAB that hold a match; each folder is one unit.
class CabJobSet final : public JobSet {
 public:
  size_t size() const override { return jobs.size(); }
  uint64_t work(size_t unit) const override { return jobs[unit].work; }
  void Run(size_t unit, const Source& source, RequestState& state,
           ArchiveResult& result, std::atomic<bool>& archive_stop,
           Capture* capture) override {
    RunCabFolder(source, state, result, jobs[unit].folder, archive_stop,
                 capture);
  }

  std::vector<CabJob> jobs;
};

class Cab final : public ArchiveFormat {
 public:
  std::string_view name() const override { return "cab"; }
  DetectedKind kind() const override { return DetectedKind::kCab; }
  std::span<const std::string> extensions() const override {
    return extensions_;
  }
  size_t probe_bytes() const override { return 8; }
  bool ProbeHead(std::span<const uint8_t> head) const override {
    return DetectFromHead(head) == DetectedKind::kCab;
  }
  void ReadDirectory(const Source& source, RequestState& state,
                     const Matcher& matcher,
                     ArchiveResult& result) const override {
    ReadCabDirectory(source, state, matcher, result);
  }
  void CheckFiles(const RequestState& state, ArchiveResult& result,
                  bool candidates) const override {
    if (candidates) {
      CheckCabCandidates(state, result);
    } else {
      CheckCabFiles(state, result);
    }
  }
  std::unique_ptr<JobSet> PlanJobs(
      const RequestState& /*state*/, const ArchiveResult& result,
      const std::vector<bool>* only) const override {
    auto set = std::make_unique<CabJobSet>();
    PlanCabJobs(0, result, set->jobs, only);
    return set;
  }
  bool can_stream_capture() const override { return true; }

 private:
  const std::string extensions_[1] = {".cab"};
};

}  // namespace

const ArchiveFormat& CabFormat() {
  static const Cab kFormat;
  return kFormat;
}

}  // namespace fbme::internal
