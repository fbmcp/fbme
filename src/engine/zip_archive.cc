// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/engine/zip_archive.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>
#include <vector>

#include "src/codecs/deflate.h"
#include "src/codecs/inflate.h"
#include "src/core/text.h"
#include "src/engine/archive_format.h"
#include "src/engine/entry_name.h"
#include "src/engine/file_sink.h"
#include "src/engine/folder_output.h"
#include "src/engine/scratch.h"
#include "src/formats/zip.h"
#include "src/platform/fair_semaphore.h"

namespace fbme::internal {

namespace {

// Files whose data lie close together are read with one read of at most
// this size, and decoded by one job. Bigger files get a job of their own.
constexpr uint64_t kMaxGroupBytes = uint64_t{4} << 20;
// Piece size when the compressed data of a big file is streamed.
constexpr size_t kReadPiece = size_t{1} << 20;
// The ratio limit applies only to files at least this big: small files
// can legitimately shrink a lot (a 100 KB file of zeros, say).
constexpr uint64_t kRatioMinSize = uint64_t{1} << 20;

// --- Directory and records ---------------------------------------------

struct MatchedZipEntry {
  ZipCentralEntry entry;
  std::span<const uint8_t> name;  // Effective raw name.
  bool name_is_utf8 = false;
};

// Two entries whose data overlap is a known zip-bomb trick. Flags the later
// entry of each overlapping pair.
void FlagOverlaps(std::vector<FileRecord>& records) {
  std::vector<size_t> order;
  order.reserve(records.size());
  for (size_t i = 0; i < records.size(); ++i) {
    if (records[i].status.ok()) order.push_back(i);
  }
  auto start_of = [&](size_t i) {
    return records[i].location.ranges[0].offset;
  };
  std::sort(order.begin(), order.end(),
            [&](size_t a, size_t b) { return start_of(a) < start_of(b); });
  uint64_t covered_end = 0;
  for (size_t i : order) {
    const ByteRange& range = records[i].location.ranges[0];
    if (range.offset < covered_end) {
      records[i].status = Status(StatusCode::kLimitExceeded, 1);
      records[i].location = Location();
      continue;
    }
    covered_end = range.offset + range.length;
  }
}

// --- Decoding (callback and folder mode) -------------------------------

}  // namespace

Status CheckZipRecord(const FileRecord& r, const RequestState& state,
                      bool whole_file) {
  if (r.is_encrypted) return Status(StatusCode::kEncrypted);
  if (r.method != Method::kStored && r.method != Method::kDeflate &&
      r.method != Method::kDeflate64) {
    return Status(StatusCode::kUnsupported, r.raw_method);
  }
  const Limits& limits = state.request.limits;
  if (limits.max_ratio != 0 && r.uncompressed_size >= kRatioMinSize &&
      r.uncompressed_size / std::max<uint64_t>(r.compressed_size, 1) >
          limits.max_ratio) {
    return Status(StatusCode::kLimitExceeded, 3);
  }
  if (whole_file && (r.uncompressed_size > state.max_whole_file ||
                     r.compressed_size > state.max_whole_file)) {
    return Status(StatusCode::kLimitExceeded, 2);
  }
  return Status::Ok();
}

namespace {

// Input and output of a streaming decode.
struct StreamIo {
  const Source* source = nullptr;
  ByteView memory;  // The whole input, when it is in memory.
  bool memory_given = false;
  uint8_t* buffer = nullptr;  // Non-null when reading from `source`.
  uint64_t offset = 0;
  uint64_t end = 0;
  Status read_status;
  FileSink* sink = nullptr;
};

std::span<const uint8_t> PullInput(void* context) {
  auto& io = *static_cast<StreamIo*>(context);
  if (io.buffer == nullptr) {
    if (io.memory_given) return {};
    io.memory_given = true;
    return io.memory;
  }
  if (io.offset >= io.end) return {};
  const size_t n =
      static_cast<size_t>(std::min<uint64_t>(kReadPiece, io.end - io.offset));
  const Status s = io.source->Read(io.offset, {io.buffer, n});
  if (!s.ok()) {
    io.read_status = s;
    return {};
  }
  io.offset += n;
  return {io.buffer, n};
}

bool PushOutput(void* context, std::span<const uint8_t> data) {
  return static_cast<StreamIo*>(context)->sink->Push(data);
}

// Decodes one file into `sink`. `in` holds its compressed bytes, unless
// `streamed`: then they are read from `source` piece by piece.
Status DecodeZipFile(const Source& source, Scratch& scratch,
                     const FileRecord& r, ByteView in, bool streamed,
                     FileSink& sink, const SinkOptions& options) {
  Arena& arena = scratch.arena;
  const uint64_t data_offset = r.location.ranges[0].offset;
  const uint64_t data_end = data_offset + r.compressed_size;

  if (r.method == Method::kStored) {
    if (!streamed) {
      sink.Push(in);
      return Status::Ok();
    }
    auto* buffer = arena.AllocateArray<uint8_t>(kReadPiece, 64);
    if (buffer == nullptr) return Status(StatusCode::kOutOfMemory);
    for (uint64_t pos = data_offset; pos < data_end;) {
      const size_t n =
          static_cast<size_t>(std::min<uint64_t>(kReadPiece, data_end - pos));
      const Status s = source.Read(pos, {buffer, n});
      if (!s.ok()) return s;
      pos += n;
      if (!sink.Push({buffer, n})) break;
    }
    return Status::Ok();
  }

  const InflateFormat format = r.method == Method::kDeflate64
                                   ? InflateFormat::kDeflate64
                                   : InflateFormat::kDeflate;
  const uint64_t size = r.uncompressed_size;
  if (!streamed && (options.whole_file || size <= options.chunk_size)) {
    // Decode straight into one buffer of the exact size.
    auto* out = arena.AllocateArray<uint8_t>(
        static_cast<size_t>(size) + kBufferSlack, 64);
    if (out == nullptr) return Status(StatusCode::kOutOfMemory);
    const std::span<uint8_t> dst(out, static_cast<size_t>(size));
    const Status s = format == InflateFormat::kDeflate
                         ? InflateWithLibdeflate(scratch.deflate, in, dst)
                         : scratch.inflater->DecodeWhole(format, in, dst);
    if (!s.ok()) return s;
    sink.Push(dst);
    return Status::Ok();
  }

  // Streaming: fixed memory however big the file is.
  const size_t chunk = std::clamp<size_t>(options.chunk_size, size_t{64} << 10,
                                          size_t{16} << 20);
  auto* work =
      arena.AllocateArray<uint8_t>(Inflater::StreamBufferSize(chunk), 64);
  if (work == nullptr) return Status(StatusCode::kOutOfMemory);
  StreamIo io;
  io.source = &source;
  io.memory = in;
  io.offset = data_offset;
  io.end = data_end;
  io.sink = &sink;
  if (streamed) {
    io.buffer = arena.AllocateArray<uint8_t>(kReadPiece, 64);
    if (io.buffer == nullptr) return Status(StatusCode::kOutOfMemory);
  }
  const Status s = scratch.inflater->DecodeStream(
      format, PullInput, PushOutput, &io,
      {work, Inflater::StreamBufferSize(chunk)}, chunk);
  if (!io.read_status.ok()) return io.read_status;
  return s;
}

}  // namespace

std::span<const uint8_t> ZipEntryName(const ZipCentralEntry& e, bool& utf8) {
  utf8 = e.is_utf8();
  if (!utf8 && !e.extra.empty()) {
    const std::span<const uint8_t> unicode = ZipUnicodePath(e);
    if (!unicode.empty()) {
      utf8 = true;
      return unicode;
    }
  }
  return e.name;
}

FileRecord MakeZipRecord(Arena& arena, ZipCentralEntry& entry,
                         std::span<const uint8_t> name, bool utf8,
                         std::string_view source_name, const Limits& limits) {
  FileRecord r;
  r.source_file = source_name;
  r.archive_kind = DetectedKind::kZip;
  r.format = ZipFormat().name();
  bool has_nul = false;
  r.path =
      NormalizeEntryName(arena, name, utf8, LegacyCodePage::kCp437, has_nul);
  SplitPath(arena, r);

  Status status = ApplyZip64Extra(entry);
  const ZipEntryDetails d = ZipDetails(entry);
  r.uncompressed_size = entry.uncompressed_size;
  r.compressed_size = entry.compressed_size;
  r.crc32 = entry.crc32;
  r.method = d.method;
  r.raw_method = d.raw_method;
  r.modified_time = d.modified_time;
  r.modified_time_is_utc = d.modified_time_is_utc;
  r.attributes = d.attributes;
  r.unix_mode = d.unix_mode;
  r.is_encrypted = d.is_encrypted;
  if (status.ok() && (has_nul || name.size() > limits.max_name_length)) {
    status = Status(StatusCode::kPathRejected);
  }
  r.status = status;
  return r;
}

void ReadZipDirectory(const Source& source, RequestState& state,
                      const Matcher& matcher, ArchiveResult& result) {
  const Request& request = state.request;
  auto archive_error = [&](Status status) {
    result.records.push_back(ArchiveRecord(
        StoreString(result.arena, source.name()), &ZipFormat(), status));
  };

  // End record.
  const size_t tail_size =
      static_cast<size_t>(std::min<uint64_t>(source.size(), kZipMaxTail));
  thread_local std::vector<uint8_t> tail;
  std::span<const uint8_t> tail_view =
      source.View(source.size() - tail_size, tail_size);
  if (tail_view.empty() && tail_size != 0) {
    tail.resize(tail_size);
    const Status s = source.Read(source.size() - tail_size, tail);
    if (!s.ok()) return archive_error(s);
    tail_view = tail;
  }
  Result<ZipLayout> layout = ParseZipEnd(source, tail_view, source.size());
  if (!layout.ok()) return archive_error(layout.status());
  if (layout->entry_count > request.limits.max_entries) {
    return archive_error(Status(StatusCode::kLimitExceeded));
  }

  // Nothing is stored in the arena yet, so it can be replaced by one sized
  // from the real directory size (docs/performance/memory.md).
  const size_t reserve = static_cast<size_t>(layout->cd_size) * 4;
  if (reserve > kMinArchiveReserve) {
    Result<Arena> arena = Arena::Create(reserve);
    if (!arena.ok()) return archive_error(arena.status());
    result.arena = std::move(arena).value();
  }
  result.processed = true;

  // Central directory: a view when there is one, else one read.
  std::span<const uint8_t> cd = source.View(layout->cd_offset, layout->cd_size);
  if (cd.empty() && layout->cd_size != 0) {
    auto* buf = result.arena.AllocateArray<uint8_t>(
        static_cast<size_t>(layout->cd_size) + kBufferSlack, 64);
    if (buf == nullptr) return archive_error(Status(StatusCode::kOutOfMemory));
    const Status s = source.Read(layout->cd_offset,
                                 {buf, static_cast<size_t>(layout->cd_size)});
    if (!s.ok()) return archive_error(s);
    cd = {buf, static_cast<size_t>(layout->cd_size)};
  }

  // Walk the directory once and keep only matches.
  std::vector<MatchedZipEntry> matched;
  thread_local std::string utf8_name;
  uint64_t seen = 0;
  bool too_many = false;

  const Status walk = ForEachZipCentralEntry(cd, [&](const ZipCentralEntry& e) {
    if (++seen > request.limits.max_entries) {
      too_many = true;
      return false;
    }
    bool utf8 = false;
    const std::span<const uint8_t> name = ZipEntryName(e, utf8);
    const std::string_view candidate = MatchableName(
        name, utf8, LegacyCodePage::kCp437, matcher.needs_utf8(), utf8_name);
    if (matcher.Matches(candidate)) matched.push_back({e, name, utf8});
    return true;
  });
  if (too_many) return archive_error(Status(StatusCode::kLimitExceeded));
  if (!walk.ok()) return archive_error(walk);

  // Records for the matches. Sizes and metadata come from the directory.
  const std::string_view source_name = StoreString(result.arena, source.name());
  result.records.reserve(matched.size());
  std::vector<uint64_t> locals;
  std::vector<size_t> needs_offset;
  for (MatchedZipEntry& m : matched) {
    FileRecord r = MakeZipRecord(result.arena, m.entry, m.name, m.name_is_utf8,
                                 source_name, request.limits);
    const Status status = r.status;
    if (status.ok()) {
      needs_offset.push_back(result.records.size());
      locals.push_back(m.entry.local_offset +
                       static_cast<uint64_t>(layout->delta));
    }
    result.records.push_back(r);
  }

  // Where each file's data start: one 30-byte local header per file, with
  // nearby headers fetched together.
  std::vector<Result<uint64_t>> offsets(locals.size(),
                                        Status(StatusCode::kTruncated));
  ReadZipDataOffsets(source, locals, request.io.coalesce_gap, offsets);
  const uint64_t cd_start = layout->cd_offset;  // Data must lie before it.
  for (size_t k = 0; k < needs_offset.size(); ++k) {
    FileRecord& r = result.records[needs_offset[k]];
    if (!offsets[k].ok()) {
      r.status = offsets[k].status();
      continue;
    }
    const uint64_t offset = offsets[k].value();
    if (offset > cd_start || r.compressed_size > cd_start - offset ||
        (r.method == Method::kStored && !r.is_encrypted &&
         r.compressed_size != r.uncompressed_size)) {
      // Data running into the directory, or a stored entry whose two sizes
      // differ: the directory does not describe the data.
      r.status = Status(StatusCode::kDirectoryMismatch);
      continue;
    }
    auto* range = result.arena.AllocateArray<ByteRange>(1);
    if (range == nullptr) {
      r.status = Status(StatusCode::kOutOfMemory);
      continue;
    }
    range->offset = offset;
    range->length = r.compressed_size;
    r.location.ranges = {range, 1};
    const bool raw = r.method == Method::kStored && !r.is_encrypted;
    r.location.kind =
        raw ? LocationKind::kPhysicalRaw : LocationKind::kPhysicalCompressed;
    r.location.directly_readable = raw;
  }
  FlagOverlaps(result.records);
}

void CheckZipFiles(const RequestState& state, ArchiveResult& result) {
  for (FileRecord& r : result.records) {
    if (r.type == RecordType::kFile && r.status.ok()) {
      r.status = CheckZipRecord(r, state, state.sink.whole_file);
    }
  }
}

void CheckZipCandidates(const RequestState& state, ArchiveResult& result) {
  for (FileRecord& r : result.records) {
    if (r.type == RecordType::kFile && r.status.ok()) {
      r.status = CheckZipRecord(r, state, false);
    }
  }
}

void PlanZipGroups(uint32_t archive, const RequestState& state,
                   const ArchiveResult& result, std::vector<FileJob>& jobs,
                   std::vector<ReadGroup>& groups,
                   const std::vector<bool>* only) {
  const size_t first_job = jobs.size();
  uint64_t total = 0;
  for (size_t i = 0; i < result.records.size(); ++i) {
    const FileRecord& r = result.records[i];
    if (r.type != RecordType::kFile || !r.status.ok()) continue;
    if (only != nullptr && !(*only)[i]) continue;
    jobs.push_back({i, r.location.ranges[0].offset, r.compressed_size});
    total += r.compressed_size;
  }

  // Group neighbours (records are in directory order, which is usually
  // file order) so small files share one read and one job. Groups are kept
  // small enough to give every thread several jobs.
  const uint64_t gap = state.request.io.coalesce_gap;
  const uint64_t jobs_wanted =
      state.parallel
          ? 4 * static_cast<uint64_t>(state.context.pool.parallelism())
          : 1;
  const uint64_t max_group = std::clamp<uint64_t>(
      total / jobs_wanted, uint64_t{64} << 10, kMaxGroupBytes);
  const size_t first_group = groups.size();
  for (size_t j = first_job; j < jobs.size(); ++j) {
    const FileJob& job = jobs[j];
    const uint64_t work =
        result.records[job.record].uncompressed_size + job.size;
    if (groups.size() > first_group) {
      ReadGroup& g = groups.back();
      const uint64_t g_end = g.offset + g.length;
      if (job.offset >= g_end && job.offset - g_end <= gap &&
          job.offset + job.size - g.offset <= max_group) {
        g.length = job.offset + job.size - g.offset;
        ++g.count;
        g.work += work;
        continue;
      }
    }
    groups.push_back(
        {archive, static_cast<uint32_t>(j), 1, job.offset, job.size, work});
  }
}

void RunZipGroup(const Source& source, RequestState& state,
                 ArchiveResult& result, std::span<const FileJob> jobs,
                 const ReadGroup& g, std::atomic<bool>& archive_stop,
                 Capture* capture) {
  auto fail_from = [&](uint32_t k, Status s) {
    for (; k < g.count; ++k) {
      FileRecord& r = result.records[jobs[g.first + k].record];
      r.status = s;
      r.disk_path = {};
    }
  };
  auto stopped = [&] {
    return state.Stopped() || archive_stop.load(std::memory_order_relaxed);
  };
  if (stopped()) return fail_from(0, Status(StatusCode::kCancelled));

  ScratchLease lease(state.context.scratch);
  if (!lease) return fail_from(0, Status(StatusCode::kOutOfMemory));
  Arena& arena = lease->arena;
  const SinkOptions& options = capture != nullptr ? capture->sink : state.sink;

  // The group's compressed bytes: a view, one read, or (one big file in
  // chunked mode) streamed later.
  ByteView group_bytes;
  const bool streamed = !source.has_view() && g.count == 1 &&
                        !options.whole_file && g.length > kMaxGroupBytes;
  if (source.has_view()) {
    source.Prefetch(g.offset, g.length);
    group_bytes = source.View(g.offset, g.length);
  } else if (!streamed) {
    auto* buffer = arena.AllocateArray<uint8_t>(
        static_cast<size_t>(g.length) + kBufferSlack, 64);
    if (buffer == nullptr) {
      return fail_from(0, Status(StatusCode::kOutOfMemory));
    }
    const Status s =
        source.Read(g.offset, {buffer, static_cast<size_t>(g.length)});
    if (!s.ok()) return fail_from(0, s);
    group_bytes = {buffer, static_cast<size_t>(g.length)};
  }

  const Arena::Mark mark = arena.GetMark();
  const uint64_t max_total = state.request.limits.max_total_output;
  for (uint32_t k = 0; k < g.count; ++k) {
    const FileJob& job = jobs[g.first + k];
    FileRecord& r = result.records[job.record];
    if (stopped()) {
      fail_from(k, Status(StatusCode::kCancelled));
      return;
    }
    const ByteView in =
        streamed
            ? ByteView()
            : group_bytes.subspan(static_cast<size_t>(job.offset - g.offset),
                                  static_cast<size_t>(job.size));
    if (capture != nullptr) {
      // Into memory (an inner archive); counted by the caller.
      MemoryConsumer consumer(capture->slots[job.record]);
      FileSink sink(state, archive_stop, r, options, consumer);
      const Status decoded =
          DecodeZipFile(source, *lease.get(), r, in, streamed, sink, options);
      r.status = sink.Finish(decoded);
      arena.Rewind(mark);
      continue;
    }
    const uint64_t before = state.output_total.fetch_add(
        r.uncompressed_size, std::memory_order_relaxed);
    if (before > max_total || r.uncompressed_size > max_total - before) {
      state.output_total.fetch_sub(r.uncompressed_size,
                                   std::memory_order_relaxed);
      r.status = Status(StatusCode::kLimitExceeded, 4);
      r.disk_path = {};
      continue;
    }
    if (state.folder != nullptr) {
      FolderWriter writer(*state.folder, state, r, result);
      const Status opened = writer.Open();
      if (!opened.ok()) {
        // Nothing will be written, so the file does not count.
        state.output_total.fetch_sub(r.uncompressed_size,
                                     std::memory_order_relaxed);
        r.status = opened;
        continue;
      }
      FileSink sink(state, archive_stop, r, options, writer);
      const Status decoded =
          DecodeZipFile(source, *lease.get(), r, in, streamed, sink, options);
      r.status = sink.Finish(decoded);
    } else {
      CallbackConsumer consumer(state.request.output.callback());
      FileSink sink(state, archive_stop, r, options, consumer);
      const Status decoded =
          DecodeZipFile(source, *lease.get(), r, in, streamed, sink, options);
      r.status = sink.Finish(decoded);
    }
    arena.Rewind(mark);
  }
}

}  // namespace fbme::internal
