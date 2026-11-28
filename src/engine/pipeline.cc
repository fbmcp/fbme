// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/engine/pipeline.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <vector>

#include "src/engine/context_impl.h"
#include "src/engine/format_registry.h"

namespace fbme::internal {

namespace {

// A batch with less work than this runs on the calling thread: waking the
// pool would cost more than it saves.
constexpr uint64_t kSmallBatchWork = uint64_t{1} << 20;

}  // namespace

void ReadDirectory(const Source& source, const ArchiveFormat& format,
                   RequestState& state, const Matcher& matcher, bool candidates,
                   ArchiveResult& result) {
  result.format = &format;
  format.ReadDirectory(source, state, matcher, result);
  if (!result.processed) return;
  if (candidates || state.decode) format.CheckFiles(state, result, candidates);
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
        ArchiveRecord(StoreString(result.arena, input.path), nullptr,
                      Status(StatusCode::kCancelled)));
    return;
  }
  Result<Source> source = Source::Open(input, state.request.io);
  if (!source.ok()) {
    result.records.push_back(ArchiveRecord(
        StoreString(result.arena, input.path), nullptr, source.status()));
    return;
  }

  const FormatRegistry& formats = state.context.formats;
  uint8_t head[kMaxProbeBytes];
  const size_t head_size = static_cast<size_t>(
      std::min<uint64_t>(source->size(), formats.probe_bytes()));
  if (head_size != 0) {
    const Status s = source->Read(0, {head, head_size});
    if (!s.ok()) {
      result.records.push_back(
          ArchiveRecord(StoreString(result.arena, source->name()), nullptr, s));
      return;
    }
  }
  const ArchiveFormat* format = formats.Detect({head, head_size}, *source);

  auto small_record = [&](Status status) {
    result.records.push_back(ArchiveRecord(
        StoreString(result.arena, source->name()), format, status));
  };
  if (format == nullptr) {
    return small_record(Status(StatusCode::kBadSignature));
  }
  if (format != state.outer) {
    return small_record(Status(StatusCode::kSkippedKindMismatch));
  }
  ReadDirectory(*source, *format, state, matcher, candidates, result);
  if (keep != nullptr && result.processed) {
    keep->emplace(std::move(source).value());
  }
}

namespace {

// One unit of one archive's JobSet.
struct WindowJob {
  uint32_t archive;  // Index into the window.
  uint32_t unit;
  uint64_t work;
};

}  // namespace

void RunJobs(RequestState& state, std::span<ArchiveResult> results,
             std::span<std::optional<Source>> sources,
             std::span<Capture* const> captures, bool may_parallel) {
  std::vector<std::unique_ptr<JobSet>> sets(results.size());
  std::vector<WindowJob> all;
  auto capture_of = [&](size_t k) -> Capture* {
    return captures.empty() ? nullptr : captures[k];
  };
  for (size_t k = 0; k < results.size(); ++k) {
    if (!sources[k].has_value() || results[k].format == nullptr) continue;
    if (!captures.empty() && captures[k] == nullptr) continue;
    const std::vector<bool>* only =
        capture_of(k) != nullptr ? &capture_of(k)->wanted : nullptr;
    sets[k] = results[k].format->PlanJobs(state, results[k], only);
    if (sets[k] == nullptr) continue;
    for (size_t u = 0; u < sets[k]->size(); ++u) {
      all.push_back({static_cast<uint32_t>(k), static_cast<uint32_t>(u),
                     sets[k]->work(u)});
    }
  }
  uint64_t work = 0;
  for (const WindowJob& j : all) work += j.work;
  std::unique_ptr<std::atomic<bool>[]> archive_stop(
      new std::atomic<bool>[results.size()]);
  for (size_t k = 0; k < results.size(); ++k) archive_stop[k] = false;
  auto run = [&](size_t i) {
    const WindowJob& j = all[i];
    sets[j.archive]->Run(j.unit, *sources[j.archive], state, results[j.archive],
                         archive_stop[j.archive], capture_of(j.archive));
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
