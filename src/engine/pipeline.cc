#include "src/engine/pipeline.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <vector>

#include "src/engine/cab_archive.h"
#include "src/engine/context_impl.h"
#include "src/engine/zip_archive.h"
#include "src/formats/detect.h"
#include "src/formats/zip.h"

namespace fbme::internal {

namespace {

// A batch with less work than this runs on the calling thread: waking the
// pool would cost more than it saves.
constexpr uint64_t kSmallBatchWork = uint64_t{1} << 20;

bool ProcessesKind(ArchiveKind kind, DetectedKind detected) {
  switch (kind) {
    case ArchiveKind::kZip:
    case ArchiveKind::kZipWithCab:
      return detected == DetectedKind::kZip;
    case ArchiveKind::kCab:
    case ArchiveKind::kCabWithZip:
    case ArchiveKind::kCabWithCab:
      return detected == DetectedKind::kCab;
  }
  return false;
}

}  // namespace

void ReadDirectory(const Source& source, DetectedKind kind, RequestState& state,
                   const Matcher& matcher, bool candidates,
                   ArchiveResult& result) {
  if (kind == DetectedKind::kCab) {
    ReadCabDirectory(source, state, matcher, result);
    if (!result.processed) return;
    if (candidates) {
      CheckCabCandidates(state, result);
    } else if (state.decode) {
      CheckCabFiles(state, result);
    }
    return;
  }
  ReadZipDirectory(source, state, matcher, result);
  if (!result.processed) return;
  if (candidates) {
    CheckZipCandidates(state, result);
  } else if (state.decode) {
    CheckZipFiles(state, result);
  }
}

void ProcessArchive(const ArchiveInput& input, RequestState& state,
                    const Matcher& matcher, bool candidates,
                    ArchiveResult& result, std::optional<Source>* keep) {
  // A small arena for the records' strings; reading the directory may
  // replace it with one sized from it. If even this fails, names stay
  // empty.
  Result<Arena> arena = Arena::Create(kMinArchiveReserve);
  if (arena.ok()) result.arena = std::move(arena).value();

  if (state.Stopped()) {
    result.records.push_back(
        ArchiveRecord(StoreString(result.arena, input.path),
                      DetectedKind::kUnknown, Status(StatusCode::kCancelled)));
    return;
  }
  Result<Source> source = Source::Open(input, state.request.io);
  if (!source.ok()) {
    result.records.push_back(
        ArchiveRecord(StoreString(result.arena, input.path),
                      DetectedKind::kUnknown, source.status()));
    return;
  }

  uint8_t head[8] = {};
  const size_t head_size =
      static_cast<size_t>(std::min<uint64_t>(source->size(), sizeof(head)));
  if (head_size != 0) {
    const Status s = source->Read(0, {head, head_size});
    if (!s.ok()) {
      result.records.push_back(
          ArchiveRecord(StoreString(result.arena, source->name()),
                        DetectedKind::kUnknown, s));
      return;
    }
  }
  DetectedKind kind = DetectFromHead({head, head_size});
  if (kind == DetectedKind::kUnknown && source->size() > 0) {
    // A ZIP may have data in front of it (a self-extracting .exe). Only a
    // valid end record makes it a ZIP; reading the directory re-reads it
    // cheaply.
    std::vector<uint8_t> tail(
        static_cast<size_t>(std::min<uint64_t>(source->size(), kZipMaxTail)));
    if (source->Read(source->size() - tail.size(), tail).ok() &&
        ParseZipEnd(*source, tail, source->size()).ok()) {
      kind = DetectedKind::kZip;
    }
  }

  auto small_record = [&](Status status) {
    result.records.push_back(
        ArchiveRecord(StoreString(result.arena, source->name()), kind, status));
  };
  if (kind == DetectedKind::kUnknown) {
    return small_record(Status(StatusCode::kBadSignature));
  }
  if (!ProcessesKind(state.request.kind, kind)) {
    return small_record(Status(StatusCode::kSkippedKindMismatch));
  }
  ReadDirectory(*source, kind, state, matcher, candidates, result);
  if (keep != nullptr && result.processed) {
    keep->emplace(std::move(source).value());
  }
}

namespace {

// One job: a ZIP read group or a CAB folder.
struct WindowJob {
  bool cab;
  uint32_t index;  // Into the window's groups or cab_jobs.
  uint64_t work;
};

}  // namespace

void RunJobs(RequestState& state, std::span<ArchiveResult> results,
             std::span<std::optional<Source>> sources,
             std::span<Capture* const> captures, bool may_parallel) {
  std::vector<FileJob> jobs;
  std::vector<ReadGroup> groups;
  std::vector<CabJob> cab_jobs;
  std::vector<WindowJob> all;
  auto capture_of = [&](size_t k) -> Capture* {
    return captures.empty() ? nullptr : captures[k];
  };
  for (size_t k = 0; k < results.size(); ++k) {
    if (!sources[k].has_value()) continue;
    if (!captures.empty() && captures[k] == nullptr) continue;
    const auto archive = static_cast<uint32_t>(k);
    const std::vector<bool>* only =
        capture_of(k) != nullptr ? &capture_of(k)->wanted : nullptr;
    if (results[k].cab != nullptr) {
      const size_t first = cab_jobs.size();
      PlanCabJobs(archive, results[k], cab_jobs, only);
      for (size_t j = first; j < cab_jobs.size(); ++j) {
        all.push_back({true, static_cast<uint32_t>(j), cab_jobs[j].work});
      }
    } else {
      const size_t first = groups.size();
      PlanZipGroups(archive, state, results[k], jobs, groups, only);
      for (size_t j = first; j < groups.size(); ++j) {
        all.push_back({false, static_cast<uint32_t>(j), groups[j].work});
      }
    }
  }
  uint64_t work = 0;
  for (const WindowJob& j : all) work += j.work;
  std::unique_ptr<std::atomic<bool>[]> archive_stop(
      new std::atomic<bool>[results.size()]);
  for (size_t k = 0; k < results.size(); ++k) archive_stop[k] = false;
  auto run = [&](size_t i) {
    const WindowJob& j = all[i];
    if (j.cab) {
      const CabJob& c = cab_jobs[j.index];
      RunCabFolder(*sources[c.archive], state, results[c.archive], c.folder,
                   archive_stop[c.archive], capture_of(c.archive));
    } else {
      const ReadGroup& g = groups[j.index];
      RunZipGroup(*sources[g.archive], state, results[g.archive], jobs, g,
                  archive_stop[g.archive], capture_of(g.archive));
    }
  };
  if (may_parallel && state.parallel && work >= kSmallBatchWork) {
    // Largest jobs first, so no thread is left with a big one at the end.
    std::stable_sort(
        all.begin(), all.end(),
        [](const WindowJob& a, const WindowJob& b) { return a.work > b.work; });
    state.context.pool.ParallelFor(all.size(), run);
  } else {
    // Input order, then directory order.
    for (size_t i = 0; i < all.size(); ++i) run(i);
  }
}

}  // namespace fbme::internal
