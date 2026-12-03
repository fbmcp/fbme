// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// kZipWithCab, kCabWithZip and kCabWithCab (docs/features/nested-archives.md):
// files inside the inner archives found in each outer archive. Nesting is
// exactly one level.
//
// For each window of outer archives:
//   1. Read the outer directories with the candidate matcher ("*.cab" /
//      "*.zip" names, or every file with InnerDetect::kMagicAll).
//   2. kMagicAll: decode the first bytes of compressed candidates, and keep
//      only those that start like the inner kind.
//   3. In batches of at most max_inner_archives (taken from the Context's
//      inner semaphore all at once):
//      - an inner archive stored in one piece is read in place, as a slice
//        of the outer source;
//      - kCabWithZip with InnerZipMode::kStream: any other inner ZIP is
//        streamed through its CAB folder (src/engine/zip_stream.h), and
//        only decoded into memory if streaming has to give up;
//      - any other is decoded into memory, up to
//        Limits::max_inner_archive;
//      - its first bytes must be the inner kind's magic (else it is just a
//        file with a misleading name, and is skipped);
//      - its directory is read with the request's matcher, output paths
//        are planned, and its files are decoded like any archive's;
//      - locations: a slice's offsets are folded into the outer file; a
//        decoded inner archive's records become kNested.
//   4. An outer archive with no inner archive gets kNoInnerArchive.

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "src/engine/context_impl.h"
#include "src/engine/folder_output.h"
#include "src/engine/out_path.h"
#include "src/engine/pipeline.h"
#include "src/engine/zip_stream.h"

namespace fbme::internal {

namespace {

constexpr uint64_t kMinInnerLimit = uint64_t{64} << 20;
// Decoded inner archives are captured in pieces of this size.
constexpr size_t kCaptureChunk = size_t{4} << 20;
// Peeks decode at most one piece of this size (the decoders' minimum).
constexpr size_t kPeekChunk = size_t{64} << 10;
// Streamed inner ZIPs arrive in pieces of this size.
constexpr size_t kStreamChunk = size_t{1} << 20;

// One inner archive candidate: a file record of an outer archive.
struct Candidate {
  size_t outer = 0;   // Index in the window.
  size_t record = 0;  // In the outer candidate result.
  bool slice = false;
  uint64_t offset = 0;  // Slices: where the inner archive starts.
  std::unique_ptr<uint8_t[]> buffer;
  std::optional<Source> source;
  Status status;          // Not Ok: reported as an inner archive record.
  bool skip = false;      // Not an inner archive after all; not reported.
  bool stream = false;    // A streamed inner ZIP (not materialized).
  bool fallback = false;  // Streaming gave up: materialize it after all.
};

// Copies `loc` with its ranges into `arena`.
Location CopyLocation(Arena& arena, const Location& loc) {
  Location out = loc;
  if (loc.ranges.empty()) return out;
  auto* ranges = arena.AllocateArray<ByteRange>(loc.ranges.size());
  if (ranges == nullptr) {
    out.ranges = {};
    return out;
  }
  std::copy(loc.ranges.begin(), loc.ranges.end(), ranges);
  out.ranges = {ranges, loc.ranges.size()};
  return out;
}

// The description every record of an inner archive points to.
const InnerArchive* Describe(Arena& arena, const FileRecord& candidate,
                             const ArchiveFormat& format) {
  auto* inner = arena.AllocateArray<InnerArchive>(1);
  if (inner == nullptr) return nullptr;
  new (inner) InnerArchive();
  inner->path = StoreString(arena, candidate.path);
  inner->kind = format.kind();
  inner->format = format.name();
  inner->method = candidate.method;
  inner->raw_method = candidate.raw_method;
  inner->size = candidate.uncompressed_size;
  inner->crc32 = candidate.crc32;
  inner->location = CopyLocation(arena, candidate.location);
  return inner;
}

// An inner archive that could not be opened: one archive record.
ArchiveResult Failure(const FileRecord& candidate, const ArchiveFormat& format,
                      Status status) {
  ArchiveResult r;
  Result<Arena> arena = Arena::Create(size_t{64} << 10);
  if (arena.ok()) r.arena = std::move(arena).value();
  FileRecord record = ArchiveRecord(StoreString(r.arena, candidate.source_file),
                                    &format, status);
  record.inner = Describe(r.arena, candidate, format);
  r.records.push_back(record);
  return r;
}

// Makes the records of an inner archive point into the outer file: adds
// the slice's offset to every range (once per shared range array).
void FoldSlice(ArchiveResult& r, uint64_t base) {
  std::unordered_map<const ByteRange*, size_t> arrays;
  for (const FileRecord& f : r.records) {
    if (f.location.ranges.empty()) continue;
    size_t& n = arrays[f.location.ranges.data()];
    n = std::max(n, f.location.ranges.size());
  }
  // Each array is shifted once; the order does not matter.
  // NOLINTNEXTLINE(bugprone-nondeterministic-pointer-iteration-order)
  for (const auto& [ranges, n] : arrays) {
    auto* mutable_ranges = const_cast<ByteRange*>(ranges);
    for (size_t i = 0; i < n; ++i) mutable_ranges[i].offset += base;
  }
}

// Records of a decoded inner archive: their ranges count from its start.
void MarkNested(ArchiveResult& r) {
  for (FileRecord& f : r.records) {
    if (f.location.kind == LocationKind::kNone) continue;
    f.location.inner_kind = f.location.kind;
    f.location.kind = LocationKind::kNested;
    f.location.directly_readable = false;
  }
}

class NestedWindow {
 public:
  NestedWindow(RequestState& state, const Matcher& candidates,
               std::span<ArchiveResult> results, size_t first_input)
      : state_(state),
        ctx_(state.context),
        candidate_matcher_(candidates),
        results_(results),
        first_input_(first_input),
        outer_format_(*state.outer),
        inner_format_(*state.inner),
        peek_bytes_(state.inner->probe_bytes()),
        by_extension_(state.request.inner_detect ==
                      InnerDetect::kExtensionThenMagic),
        // Only an outer format whose jobs can hand out pieces, and an inner
        // one that can be read from them (today: ZIPs in CAB folders).
        streams_(state.outer->can_stream_capture() &&
                 state.inner->can_stream_inner() &&
                 state.request.inner_zip_mode == InnerZipMode::kStream) {
    inner_limit_ = state.request.limits.max_inner_archive;
    if (inner_limit_ == 0) {
      inner_limit_ =
          std::max(ctx_.effective.memory_budget /
                       static_cast<uint64_t>(ctx_.effective.max_inner_archives),
                   kMinInnerLimit);
    }
  }

  void Run();

 private:
  void ReadOuter();
  void FindCandidates();
  void Peek();
  void RunBatch(size_t begin, size_t end);
  // Decodes into memory the candidates that need it: the fallbacks only,
  // or every one that is neither a slice nor streamed.
  void Materialize(std::span<Candidate> batch, bool fallbacks);
  void Stream(std::span<Candidate> batch, std::span<const std::string> prefixes,
              std::span<ArchiveResult> streamed,
              std::span<StreamedZip> outcomes);

  FileRecord& RecordOf(const Candidate& c) {
    return outer_[c.outer].records[c.record];
  }

  RequestState& state_;
  Context::Impl& ctx_;
  const Matcher& candidate_matcher_;
  std::span<ArchiveResult> results_;
  const size_t first_input_;
  const ArchiveFormat& outer_format_;
  const ArchiveFormat& inner_format_;
  // Leading bytes that tell whether a candidate is an inner archive.
  const size_t peek_bytes_;
  const bool by_extension_;
  const bool streams_;
  uint64_t inner_limit_ = 0;

  std::vector<ArchiveResult> outer_;  // Candidate records per outer archive.
  std::vector<std::optional<Source>> sources_;
  std::vector<Candidate> candidates_;
};

void NestedWindow::Run() {
  ReadOuter();
  FindCandidates();
  if (!by_extension_) Peek();
  const auto batch = static_cast<size_t>(ctx_.effective.max_inner_archives);
  for (size_t begin = 0; begin < candidates_.size(); begin += batch) {
    RunBatch(begin, std::min(candidates_.size(), begin + batch));
  }
  for (size_t k = 0; k < results_.size(); ++k) {
    ArchiveResult& r = results_[k];
    r.processed = outer_[k].processed;
    r.arena = std::move(outer_[k].arena);
    // Errors of the outer archive itself are its archive records.
    for (const FileRecord& f : outer_[k].records) {
      if (f.type == RecordType::kArchive) r.records.push_back(f);
    }
    const std::optional<Source>& source = sources_[k];
    if (r.processed && r.records.empty() && r.inner.empty() &&
        source.has_value()) {
      r.records.push_back(ArchiveRecord(StoreString(r.arena, source->name()),
                                        &outer_format_,
                                        Status(StatusCode::kNoInnerArchive)));
    }
  }
}

void NestedWindow::ReadOuter() {
  const size_t count = results_.size();
  outer_.resize(count);
  sources_.resize(count);
  auto read = [&](size_t k) {
    ProcessArchive(state_.request.archives[first_input_ + k], state_,
                   candidate_matcher_, true, outer_[k], &sources_[k]);
  };
  if (state_.parallel) {
    ctx_.pool.ParallelFor(count, read);
  } else {
    for (size_t k = 0; k < count; ++k) read(k);
  }
}

void NestedWindow::FindCandidates() {
  for (size_t k = 0; k < outer_.size(); ++k) {
    if (!sources_[k].has_value()) continue;
    for (size_t i = 0; i < outer_[k].records.size(); ++i) {
      const FileRecord& r = outer_[k].records[i];
      if (r.type != RecordType::kFile) continue;
      Candidate c;
      c.outer = k;
      c.record = i;
      if (!r.status.ok()) {
        // A file named like an inner archive that cannot be read is
        // reported; with kMagicAll we do not know that it is one.
        if (!by_extension_) continue;
        c.status = r.status;
      } else if (r.location.kind == LocationKind::kPhysicalRaw &&
                 !r.is_encrypted) {
        c.slice = true;
        c.offset = r.location.ranges[0].offset;
      }
      candidates_.push_back(std::move(c));
    }
  }
}

// kMagicAll: decode the first bytes of every candidate that is not stored
// in one piece, in one pass per outer archive.
void NestedWindow::Peek() {
  const size_t count = outer_.size();
  std::vector<Capture> captures(count);
  std::vector<Capture*> pointers(count, nullptr);
  std::vector<std::vector<Status>> saved(count);
  std::vector<std::unique_ptr<uint8_t[]>> heads;
  for (Candidate& c : candidates_) {
    if (!c.status.ok()) continue;
    FileRecord& r = RecordOf(c);
    if (r.uncompressed_size < peek_bytes_) {
      c.skip = true;
      continue;
    }
    if (c.slice) {
      uint8_t head[kMaxProbeBytes];
      const std::span<uint8_t> want(head, peek_bytes_);
      const std::optional<Source>& source = sources_[c.outer];
      if (!source.has_value() || !source->Read(c.offset, want).ok() ||
          !inner_format_.ProbeHead(want)) {
        c.skip = true;
      }
      continue;
    }
    Capture& cap = captures[c.outer];
    if (pointers[c.outer] == nullptr) {
      const size_t n = outer_[c.outer].records.size();
      cap.sink = {false, kPeekChunk, state_.sink.verify_crc};
      cap.slots.resize(n);
      cap.wanted.assign(n, false);
      saved[c.outer].resize(n);
      for (size_t i = 0; i < n; ++i) {
        saved[c.outer][i] = outer_[c.outer].records[i].status;
      }
      pointers[c.outer] = &cap;
    }
    heads.emplace_back(new uint8_t[peek_bytes_]);
    cap.slots[c.record] = {heads.back().get(), peek_bytes_, 0};
    cap.wanted[c.record] = true;
  }
  RunJobs(state_, outer_, sources_, pointers);
  for (Candidate& c : candidates_) {
    if (!c.status.ok() || c.slice || c.skip) continue;
    const CaptureSlot& slot = captures[c.outer].slots[c.record];
    if (slot.filled < peek_bytes_ ||
        !inner_format_.ProbeHead({slot.data, peek_bytes_})) {
      c.skip = true;
    }
  }
  // A peek stops decoding early, which marks the records cancelled; they
  // are decoded again in full below.
  for (size_t k = 0; k < count; ++k) {
    for (size_t i = 0; i < saved[k].size(); ++i) {
      outer_[k].records[i].status = saved[k][i];
    }
  }
}

void NestedWindow::Materialize(std::span<Candidate> batch, bool fallbacks) {
  const size_t count = outer_.size();
  std::vector<Capture> captures(count);
  std::vector<Capture*> pointers(count, nullptr);
  std::vector<Candidate*> chosen;
  for (Candidate& c : batch) {
    if (!c.status.ok() || c.skip || c.slice || c.stream) continue;
    if (c.fallback != fallbacks) continue;
    const FileRecord& r = RecordOf(c);
    if (r.uncompressed_size > inner_limit_) {
      c.status = Status(StatusCode::kLimitExceeded, 5);
      continue;
    }
    c.buffer.reset(new (std::nothrow)
                       uint8_t[r.uncompressed_size + kBufferSlack]);
    if (c.buffer == nullptr) {
      c.status = Status(StatusCode::kOutOfMemory);
      continue;
    }
    Capture& cap = captures[c.outer];
    if (pointers[c.outer] == nullptr) {
      const size_t n = outer_[c.outer].records.size();
      cap.sink = {false, kCaptureChunk, state_.sink.verify_crc};
      cap.slots.resize(n);
      cap.wanted.assign(n, false);
      pointers[c.outer] = &cap;
    }
    cap.slots[c.record] = {c.buffer.get(), r.uncompressed_size, 0};
    cap.wanted[c.record] = true;
    chosen.push_back(&c);
  }
  if (chosen.empty()) return;
  RunJobs(state_, outer_, sources_, pointers);
  const uint64_t max_total = state_.request.limits.max_total_output;
  for (Candidate* chosen_candidate : chosen) {
    Candidate& c = *chosen_candidate;
    if (!c.status.ok()) continue;
    FileRecord& r = RecordOf(c);
    const CaptureSlot& slot = captures[c.outer].slots[c.record];
    if (!r.status.ok()) {
      c.status = r.status;
    } else if (slot.filled != r.uncompressed_size) {
      c.status = Status(StatusCode::kDirectoryMismatch);
    } else {
      // Decoded inner archives count against the request's output limit,
      // so a small outer archive cannot hide a huge one.
      const uint64_t before = state_.output_total.fetch_add(
          r.uncompressed_size, std::memory_order_relaxed);
      if (before > max_total || r.uncompressed_size > max_total - before) {
        c.status = Status(StatusCode::kLimitExceeded, 4);
      }
    }
  }
}

void NestedWindow::Stream(std::span<Candidate> batch,
                          std::span<const std::string> prefixes,
                          std::span<ArchiveResult> streamed,
                          std::span<StreamedZip> outcomes) {
  const size_t count = outer_.size();
  std::vector<Capture> captures(count);
  std::vector<Capture*> pointers(count, nullptr);
  // Per outer archive: candidate record -> index in the batch.
  std::vector<std::unordered_map<size_t, size_t>> by_record(count);
  std::vector<ZipStreamTarget> targets(batch.size());
  // One byte each: worker threads set them at the same time.
  std::vector<uint8_t> called(batch.size(), 0);
  std::vector<std::vector<Status>> saved(count);
  for (size_t i = 0; i < batch.size(); ++i) {
    Candidate& c = batch[i];
    if (!c.stream) continue;
    const FileRecord& candidate = RecordOf(c);
    Result<Arena> arena = Arena::Create(kMinArchiveReserve);
    if (arena.ok()) streamed[i].arena = std::move(arena).value();
    streamed[i].processed = true;
    ZipStreamTarget& t = targets[i];
    t.result = &streamed[i];
    t.inner = Describe(streamed[i].arena, candidate, inner_format_);
    t.source_name = StoreString(streamed[i].arena, candidate.source_file);
    t.prefix = prefixes[i];
    t.size = candidate.uncompressed_size;
    // Until the stream runs, it has not even started.
    outcomes[i].end = StreamedZip::End::kFailed;
    outcomes[i].status = Status(StatusCode::kCancelled);

    Capture& cap = captures[c.outer];
    if (pointers[c.outer] == nullptr) {
      const size_t n = outer_[c.outer].records.size();
      cap.sink = {false, kStreamChunk, state_.sink.verify_crc};
      cap.wanted.assign(n, false);
      const size_t k = c.outer;
      cap.stream = [&, k](size_t record, PieceSource& bytes) {
        const size_t index = by_record[k].at(record);
        called[index] = 1;
        outcomes[index] = StreamInnerZip(state_, targets[index], bytes);
      };
      saved[c.outer].resize(n);
      for (size_t r = 0; r < n; ++r) {
        saved[c.outer][r] = outer_[c.outer].records[r].status;
      }
      pointers[c.outer] = &cap;
    }
    cap.wanted[c.record] = true;
    by_record[c.outer][c.record] = i;
  }
  // Flat and folder-relative layouts can make files of different inner
  // archives collide; planning them in a fixed order keeps the renames
  // the same on every run.
  const bool may_parallel =
      state_.folder == nullptr ||
      state_.folder->options.layout == FolderLayout::kPerArchive;
  RunJobs(state_, outer_, sources_, pointers, may_parallel);
  for (size_t i = 0; i < batch.size(); ++i) {
    if (!batch[i].stream || called[i] != 0) continue;
    // Its CAB folder failed before reaching it.
    const Status s = RecordOf(batch[i]).status;
    if (!s.ok()) outcomes[i].status = s;
  }
  // Streaming ends the candidates' records in many ways; a fallback
  // decodes them again in full.
  for (size_t k = 0; k < count; ++k) {
    for (size_t r = 0; r < saved[k].size(); ++r) {
      outer_[k].records[r].status = saved[k][r];
    }
  }
}

void NestedWindow::RunBatch(size_t begin, size_t end) {
  const std::span<Candidate> batch(candidates_.data() + begin, end - begin);
  // Inner archives held at once, across all requests
  // (docs/features/nested-archives.md).
  SemaphoreSlot slots(ctx_.inner_archives, static_cast<int>(batch.size()));
  const bool stopped = state_.Stopped();
  bool any_stream = false;
  if (stopped) {
    for (Candidate& c : batch) {
      if (c.status.ok() && !c.skip) c.status = Status(StatusCode::kCancelled);
    }
  } else {
    for (Candidate& c : batch) {
      c.stream = streams_ && c.status.ok() && !c.skip && !c.slice;
      any_stream |= c.stream;
    }
    Materialize(batch, false);
  }

  // Folder mode, kPerArchive: the files of each inner archive go below the
  // archive's folder and the inner archive's path.
  std::vector<std::string> prefixes(batch.size());
  if (state_.folder != nullptr) {
    std::string clean;
    for (size_t i = 0; i < batch.size(); ++i) {
      const Candidate& c = batch[i];
      prefixes[i] = state_.folder->archive_dirs[first_input_ + c.outer];
      prefixes[i] += '/';
      prefixes[i] += CleanOutputPath(RecordOf(c).path, kWindowsPathRules, clean)
                         ? clean
                         : std::string("archive");
    }
  }

  // Streamed inner ZIPs: their files are delivered while streaming.
  std::vector<ArchiveResult> streamed(batch.size());
  std::vector<StreamedZip> outcomes(batch.size());
  if (any_stream) {
    Stream(batch, prefixes, streamed, outcomes);
    bool any_fallback = false;
    for (size_t i = 0; i < batch.size(); ++i) {
      Candidate& c = batch[i];
      if (!c.stream) continue;
      switch (outcomes[i].end) {
        case StreamedZip::End::kDone:
          break;
        case StreamedZip::End::kNotZip:
          // Named like an inner archive, but it is not one.
          c.stream = false;
          c.skip = true;
          break;
        case StreamedZip::End::kFallback:
          c.stream = false;
          c.fallback = true;
          any_fallback = true;
          break;
        case StreamedZip::End::kFailed: {
          FileRecord record = ArchiveRecord(
              StoreString(streamed[i].arena, RecordOf(c).source_file),
              &inner_format_, outcomes[i].status);
          record.inner =
              streamed[i].records.empty()
                  ? Describe(streamed[i].arena, RecordOf(c), inner_format_)
                  : streamed[i].records.front().inner;
          streamed[i].records.push_back(record);
          break;
        }
      }
    }
    if (any_fallback && !state_.Stopped()) Materialize(batch, true);
  }

  // Open each inner archive and read its directory.
  std::vector<ArchiveResult> inner(batch.size());
  std::vector<std::optional<Source>> inner_sources(batch.size());
  std::vector<bool> used(batch.size(), false);
  for (size_t i = 0; i < batch.size(); ++i) {
    Candidate& c = batch[i];
    if (c.skip || c.stream) continue;
    const FileRecord& candidate = RecordOf(c);
    const Source& outer = *sources_[c.outer];
    if (c.fallback && c.buffer == nullptr && c.status.ok()) {
      c.status = Status(StatusCode::kCancelled);
    }
    if (c.status.ok()) {
      if (c.slice) {
        inner_sources[i].emplace(
            Source::Slice(outer, c.offset, candidate.uncompressed_size));
      } else {
        Result<Source> s = Source::Open(
            ArchiveInput::FromMemory(
                outer.name(),
                {c.buffer.get(),
                 static_cast<size_t>(candidate.uncompressed_size)}),
            state_.request.io);
        if (s.ok()) {
          inner_sources[i].emplace(std::move(s).value());
        } else {
          c.status = s.status();
        }
      }
    }
    if (c.status.ok() && !c.fallback) {
      uint8_t head[kMaxProbeBytes] = {};
      const size_t n = static_cast<size_t>(
          std::min<uint64_t>(peek_bytes_, inner_sources[i]->size()));
      if (!inner_sources[i]->Read(0, {head, n}).ok() ||
          !inner_format_.ProbeHead({head, n})) {
        // Named like an inner archive, but it is not one.
        c.skip = true;
        inner_sources[i].reset();
        continue;
      }
    }
    used[i] = true;
    if (!c.status.ok()) {
      inner[i] = Failure(candidate, inner_format_, c.status);
      // Files streamed before the fallback can no longer be checked.
      if (c.fallback) {
        MergeMaterialized(state_, nullptr, outcomes[i], streamed[i], inner[i]);
      }
      continue;
    }
    Result<Arena> arena = Arena::Create(kMinArchiveReserve);
    if (arena.ok()) inner[i].arena = std::move(arena).value();
    ReadDirectory(*inner_sources[i], inner_format_, state_, state_.matcher,
                  false, inner[i]);
    // Allocated after reading: reading may replace the arena.
    const InnerArchive* description =
        Describe(inner[i].arena, candidate, inner_format_);
    for (FileRecord& r : inner[i].records) r.inner = description;
    if (c.fallback) {
      // Check what streaming delivered, and do not deliver it again.
      MergeMaterialized(state_, &*inner_sources[i], outcomes[i], streamed[i],
                        inner[i]);
    }
    if (!inner[i].processed) inner_sources[i].reset();
  }

  if (state_.folder != nullptr) {
    PlanOutputPaths(*state_.folder, state_.matcher, inner, prefixes);
  }
  if (state_.decode) RunJobs(state_, inner, inner_sources);

  for (size_t i = 0; i < batch.size(); ++i) {
    Candidate& c = batch[i];
    if (c.stream || c.fallback) {
      // Streamed records come first: they were delivered first.
      MarkNested(streamed[i]);
      results_[c.outer].inner.push_back(std::move(streamed[i]));
    }
    if (!used[i]) continue;
    if (c.status.ok()) {
      if (c.slice) {
        FoldSlice(inner[i], c.offset);
      } else {
        MarkNested(inner[i]);
      }
    }
    results_[c.outer].inner.push_back(std::move(inner[i]));
  }
  // The decoded inner archives are no longer needed.
  inner_sources.clear();
  for (Candidate& c : batch) c.buffer.reset();
}

}  // namespace

void RunNested(RequestState& state, const Matcher& candidates,
               std::vector<ArchiveResult>& results) {
  Context::Impl& ctx = state.context;
  const size_t window =
      state.parallel ? static_cast<size_t>(ctx.effective.max_active_archives)
                     : 1;
  // A sliding window: each slot takes the next outer archive as soon as its
  // last one is done, so a slow archive holds one slot, not a whole window
  // (docs/performance/scheduling.md). Records stay in input order: each
  // archive has its own result.
  std::atomic<size_t> next{0};
  auto slot = [&](size_t) {
    for (;;) {
      const size_t i = next.fetch_add(1, std::memory_order_relaxed);
      if (i >= results.size()) return;
      SemaphoreSlot open(ctx.open_archives, 1);
      SemaphoreSlot active(ctx.active_archives, 1);
      NestedWindow w(state, candidates,
                     std::span<ArchiveResult>(results.data() + i, 1), i);
      w.Run();
    }
  };
  const size_t slots = std::min(window, results.size());
  if (slots <= 1) {
    slot(0);
  } else {
    ctx.pool.ParallelFor(slots, slot);
  }
}

}  // namespace fbme::internal
