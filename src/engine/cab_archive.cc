// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/engine/cab_archive.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <memory>
#include <new>
#include <numeric>
#include <optional>
#include <string>

#include "src/codecs/inflate.h"
#include "src/codecs/lzx.h"
#include "src/core/text.h"
#include "src/engine/archive_format.h"
#include "src/engine/entry_name.h"
#include "src/engine/file_sink.h"
#include "src/engine/folder_output.h"
#include "src/engine/scratch.h"

namespace fbme::internal {

namespace {

// CAB names are at most 256 bytes (CB_MAX_FILENAME).
constexpr size_t kMaxCabName = 256;
// MSZIP blocks may refer to the previous 32 KB of output.
constexpr size_t kMszipHistory = size_t{32} << 10;
constexpr size_t kFrame = kCabMaxBlockOutput;
// Blocks next to each other are read together, up to this many bytes.
constexpr size_t kReadAhead = size_t{1} << 20;
// The longest block: header, reserve and payload.
constexpr size_t kMaxBlockBytes = kCabDataHeaderSize + 255 + 65535;

Method MethodOf(uint16_t compression) {
  switch (static_cast<CabMethod>(compression & 0x000F)) {
    case CabMethod::kNone:
      return Method::kStored;
    case CabMethod::kMszip:
      return Method::kMszip;
    case CabMethod::kQuantum:
      return Method::kQuantum;
    case CabMethod::kLzx:
      return Method::kLzx;
  }
  return Method::kOther;
}

// A view of [offset, offset + length) of the source, read into `arena`
// when the source has no view.
Result<std::span<const uint8_t>> Bytes(const Source& source, Arena& arena,
                                       uint64_t offset, size_t length) {
  if (length == 0) return std::span<const uint8_t>();
  std::span<const uint8_t> view = source.View(offset, length);
  if (!view.empty()) return view;
  auto* buffer = arena.AllocateArray<uint8_t>(length + kBufferSlack, 64);
  if (buffer == nullptr) return Status(StatusCode::kOutOfMemory);
  const Status s = source.Read(offset, {buffer, length});
  if (!s.ok()) return s;
  return std::span<const uint8_t>(buffer, length);
}

// Walks a folder's block headers from its first block until the decoded
// output reaches `needed_end`. Returns why it stopped early, if it did.
Status WalkBlocks(const Source& source, const CabFolder& folder,
                  uint8_t data_reserve, uint64_t needed_end,
                  std::vector<CabBlockRef>& blocks) {
  uint64_t offset = folder.data_offset;
  uint64_t out = 0;
  for (uint32_t b = 0; b < folder.block_count && out < needed_end; ++b) {
    uint8_t header[kCabDataHeaderSize];
    if (offset > source.size() || source.size() - offset < kCabDataHeaderSize) {
      return Status(StatusCode::kTruncated);
    }
    const Status s = source.Read(offset, header);
    if (!s.ok()) return s;
    const CabDataHeader h = ParseCabDataHeader(header);
    // A block that continues in the next cabinet of a set.
    if (h.uncompressed == 0) return Status(StatusCode::kMissingCabinet);
    if (h.uncompressed > kCabMaxBlockOutput) {
      return Status(StatusCode::kCorruptData);
    }
    const uint64_t end =
        offset + kCabDataHeaderSize + data_reserve + h.compressed;
    if (end > source.size()) return Status(StatusCode::kTruncated);
    blocks.push_back({offset, out, h.compressed, h.uncompressed});
    out += h.uncompressed;
    offset = end;
  }
  return out >= needed_end ? Status::Ok()
                           : Status(StatusCode::kDirectoryMismatch);
}

// Index of the block that holds decoded offset `at` (blocks sorted).
size_t BlockAt(const std::vector<CabBlockRef>& blocks, uint64_t at) {
  const auto it = std::upper_bound(
      blocks.begin(), blocks.end(), at,
      [](uint64_t v, const CabBlockRef& b) { return v < b.out_start; });
  return it == blocks.begin() ? 0
                              : static_cast<size_t>(it - blocks.begin()) - 1;
}

// Location of a file in a stored folder: the pieces of the block payloads
// that hold it.
Status StoredLocation(Arena& arena, const std::vector<CabBlockRef>& blocks,
                      uint8_t reserve, uint64_t start, uint64_t size,
                      Location& loc) {
  const uint64_t end = start + size;
  size_t first = BlockAt(blocks, start);
  size_t count = 0;
  for (size_t k = first; k < blocks.size() && blocks[k].out_start < end; ++k) {
    if (blocks[k].compressed != blocks[k].uncompressed) {
      return Status(StatusCode::kDirectoryMismatch);
    }
    ++count;
  }
  count = std::max<size_t>(count, 1);
  auto* ranges = arena.AllocateArray<ByteRange>(count);
  if (ranges == nullptr) return Status(StatusCode::kOutOfMemory);
  size_t n = 0;
  for (size_t k = first; k < blocks.size() && n < count; ++k) {
    const CabBlockRef& b = blocks[k];
    const uint64_t lo = std::max(start, b.out_start);
    const uint64_t hi = std::min(end, b.out_start + b.uncompressed);
    if (hi < lo || (hi == lo && size != 0)) break;
    ranges[n++] = {b.offset + kCabDataHeaderSize + reserve + (lo - b.out_start),
                   hi - lo};
  }
  if (n == 0) ranges[n++] = {0, 0};  // An empty file in an empty folder.
  loc.kind =
      n == 1 ? LocationKind::kPhysicalRaw : LocationKind::kPhysicalExtents;
  loc.ranges = {ranges, n};
  loc.directly_readable = true;
  return Status::Ok();
}

}  // namespace

void ReadCabDirectory(const Source& source, RequestState& state,
                      const Matcher& matcher, ArchiveResult& result) {
  const Request& request = state.request;
  auto archive_error = [&](Status status) {
    result.records.push_back(ArchiveRecord(
        StoreString(result.arena, source.name()), &CabFormat(), status));
  };
  const uint64_t size = source.size();
  uint8_t first[kCabHeaderSize];
  if (size < kCabHeaderSize) {
    return archive_error(Status(StatusCode::kTruncated));
  }
  if (Status s = source.Read(0, first); !s.ok()) return archive_error(s);
  const uint32_t files_offset = Load32Le(first + 16);
  if (files_offset < kCabHeaderSize || files_offset > size) {
    return archive_error(Status(StatusCode::kBadSignature));
  }
  const uint16_t file_count = Load16Le(first + 28);
  if (file_count > request.limits.max_entries) {
    return archive_error(Status(StatusCode::kLimitExceeded));
  }

  // Header and folder table come before the file table, which runs until
  // the data; each entry is at most 16 + 256 + 1 bytes.
  const size_t table_size = static_cast<size_t>(std::min<uint64_t>(
      size - files_offset,
      uint64_t{file_count} * (kCabFileSize + kMaxCabName + 1)));
  const size_t reserve = std::max<size_t>(
      kMinArchiveReserve, 4 * (size_t{files_offset} + table_size));
  if (reserve > kMinArchiveReserve) {
    Result<Arena> arena = Arena::Create(reserve);
    if (!arena.ok()) return archive_error(arena.status());
    result.arena = std::move(arena).value();
  }
  Result<std::span<const uint8_t>> head =
      Bytes(source, result.arena, 0, files_offset);
  if (!head.ok()) return archive_error(head.status());
  Result<CabHeader> header = ParseCabHeader(*head, size);
  if (!header.ok()) return archive_error(header.status());
  std::vector<CabFolder> folders;
  if (Status s = ParseCabFolders(*head, *header, folders); !s.ok()) {
    return archive_error(s);
  }
  Result<std::span<const uint8_t>> table =
      Bytes(source, result.arena, files_offset, table_size);
  if (!table.ok()) return archive_error(table.status());
  result.processed = true;

  // Walk the file table once and keep only matches.
  struct Matched {
    CabFile file;
    size_t record;
  };
  std::vector<Matched> matched;
  thread_local std::string utf8_name;
  bool first_folder_continued = false;
  const std::string_view source_name = StoreString(result.arena, source.name());
  const Status walk =
      ForEachCabFile(*table, header->file_count, [&](const CabFile& f) {
        if (f.folder == kCabContinuedFromPrev ||
            f.folder == kCabContinuedPrevAndNext) {
          first_folder_continued = true;
        }
        const bool utf8 = (f.attributes & kCabNameIsUtf8) != 0;
        const std::string_view candidate =
            MatchableName(f.name, utf8, LegacyCodePage::kCp1252,
                          matcher.needs_utf8(), utf8_name);
        if (!matcher.Matches(candidate)) return true;
        FileRecord r;
        r.source_file = source_name;
        r.archive_kind = DetectedKind::kCab;
        r.format = CabFormat().name();
        bool has_nul = false;
        r.path = NormalizeEntryName(result.arena, f.name, utf8,
                                    LegacyCodePage::kCp1252, has_nul);
        SplitPath(result.arena, r);
        r.uncompressed_size = f.size;
        r.modified_time = DosToUnixTime(f.dos_date, f.dos_time);
        r.attributes = f.attributes & ~kCabNameIsUtf8;
        if (f.name.size() > request.limits.max_name_length) {
          r.status = Status(StatusCode::kPathRejected);
        }
        matched.push_back({f, result.records.size()});
        result.records.push_back(r);
        return true;
      });
  if (!walk.ok()) {
    result.records.clear();
    return archive_error(walk);
  }

  // Group the matches by folder.
  auto plan = std::make_shared<CabPlan>();
  plan->data_reserve = header->data_reserve;
  std::vector<int> plan_of(folders.size(), -1);
  for (const Matched& m : matched) {
    FileRecord& r = result.records[m.record];
    const uint16_t index = m.file.folder;
    if (index >= kCabContinuedFromPrev ||
        (index == 0 && first_folder_continued &&
         (header->flags & kCabPrevCabinet) != 0)) {
      // Part of the data lives in another cabinet of the set.
      r.status = Status(StatusCode::kMissingCabinet);
    } else if (index >= folders.size()) {
      r.status = Status(StatusCode::kDirectoryMismatch);
    }
    if (index < folders.size()) {
      r.method = MethodOf(folders[index].compression);
      r.raw_method = folders[index].compression;
    }
    if (!r.status.ok()) continue;
    if (plan_of[index] < 0) {
      plan_of[index] = static_cast<int>(plan->folders.size());
      plan->folders.push_back({folders[index].compression, {}, {}, {}});
    }
    CabFolderPlan& fp = plan->folders[static_cast<size_t>(plan_of[index])];
    fp.records.push_back(m.record);
    fp.starts.push_back(m.file.folder_offset);
  }

  // Blocks of each folder, up to the end of its last match; then the
  // locations.
  for (size_t f = 0; f < folders.size(); ++f) {
    if (plan_of[f] < 0) continue;
    CabFolderPlan& fp = plan->folders[static_cast<size_t>(plan_of[f])];
    std::vector<size_t> order(fp.records.size());
    std::iota(order.begin(), order.end(), size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
      return fp.starts[a] < fp.starts[b];
    });
    std::vector<size_t> records;
    std::vector<uint64_t> starts;
    uint64_t needed_end = 0;
    for (size_t i : order) {
      records.push_back(fp.records[i]);
      starts.push_back(fp.starts[i]);
      needed_end = std::max(
          needed_end,
          fp.starts[i] + result.records[fp.records[i]].uncompressed_size);
    }
    fp.records = std::move(records);
    fp.starts = std::move(starts);
    const Status walked = WalkBlocks(source, folders[f], header->data_reserve,
                                     needed_end, fp.blocks);
    uint64_t decoded = 0;
    for (const CabBlockRef& b : fp.blocks) decoded += b.uncompressed;

    // Compressed folders: every file shares one list of block payloads.
    ByteRange* payloads = nullptr;
    const bool stored = (fp.compression & 0x000F) == 0;
    if (!stored && !fp.blocks.empty()) {
      payloads = result.arena.AllocateArray<ByteRange>(fp.blocks.size());
      for (size_t k = 0; payloads != nullptr && k < fp.blocks.size(); ++k) {
        payloads[k] = {
            fp.blocks[k].offset + kCabDataHeaderSize + header->data_reserve,
            fp.blocks[k].compressed};
      }
    }
    for (size_t i = 0; i < fp.records.size(); ++i) {
      FileRecord& r = result.records[fp.records[i]];
      const uint64_t start = fp.starts[i];
      if (start + r.uncompressed_size > decoded) {
        r.status =
            walked.ok() ? Status(StatusCode::kDirectoryMismatch) : walked;
        continue;
      }
      r.location.logical_offset = start;
      if (stored) {
        r.status = StoredLocation(result.arena, fp.blocks, header->data_reserve,
                                  start, r.uncompressed_size, r.location);
        continue;
      }
      if (payloads == nullptr && !fp.blocks.empty()) {
        r.status = Status(StatusCode::kOutOfMemory);
        continue;
      }
      const uint64_t last =
          r.uncompressed_size == 0 ? start : start + r.uncompressed_size - 1;
      const size_t count = fp.blocks.empty() ? 0 : BlockAt(fp.blocks, last) + 1;
      r.location.kind = LocationKind::kLogicalInFolder;
      r.location.ranges = {payloads, count};
    }
  }
  result.plan = std::move(plan);
}

namespace {

void CheckCab(const RequestState& state, ArchiveResult& result,
              bool whole_file) {
  for (FileRecord& r : result.records) {
    if (r.type != RecordType::kFile || !r.status.ok()) continue;
    const unsigned window = (r.raw_method >> 8) & 0x1F;
    const bool known = r.method == Method::kStored ||
                       r.method == Method::kMszip || r.method == Method::kLzx;
    const bool bad_window =
        r.method == Method::kLzx && (window < LzxDecoder::kMinWindowBits ||
                                     window > LzxDecoder::kMaxWindowBits);
    if (!known || bad_window) {
      r.status = Status(StatusCode::kUnsupported, r.raw_method);
    } else if (whole_file && r.uncompressed_size > state.max_whole_file) {
      r.status = Status(StatusCode::kLimitExceeded, 2);
    }
  }
}

}  // namespace

void CheckCabFiles(const RequestState& state, ArchiveResult& result) {
  CheckCab(state, result, state.sink.whole_file);
}

void CheckCabCandidates(const RequestState& state, ArchiveResult& result) {
  CheckCab(state, result, false);
}

void PlanCabJobs(uint32_t archive, const ArchiveResult& result,
                 std::vector<CabJob>& jobs, const std::vector<bool>* only) {
  const CabPlan* cab = CabPlanOf(result);
  if (cab == nullptr) return;
  for (size_t f = 0; f < cab->folders.size(); ++f) {
    const CabFolderPlan& fp = cab->folders[f];
    uint64_t end = 0;
    bool any = false;
    for (size_t i = 0; i < fp.records.size(); ++i) {
      const FileRecord& r = result.records[fp.records[i]];
      if (!r.status.ok()) continue;
      if (only != nullptr && !(*only)[fp.records[i]]) continue;
      any = true;
      end = std::max(end, fp.starts[i] + r.uncompressed_size);
    }
    if (!any) continue;
    uint64_t compressed = 0;
    for (const CabBlockRef& b : fp.blocks) {
      if (b.out_start >= end) break;
      compressed += b.compressed;
    }
    jobs.push_back({archive, static_cast<uint32_t>(f), end + compressed});
  }
}

namespace {

// Collects the pieces of one streamed file (Capture::stream) until its
// reader pulls them.
class QueueConsumer final : public ChunkConsumer {
 public:
  struct Piece {
    ByteView data;
    uint64_t step;  // The FolderJob step that produced it.
  };

  explicit QueueConsumer(const uint64_t& step) : step_(step) {}

  CallbackAction Consume(const FileRecord& /*record*/,
                         const Chunk& chunk) override {
    if (abandoned) return CallbackAction::kSkipRestOfFile;
    if (!chunk.data.empty()) pieces.push_back({chunk.data, step_});
    return CallbackAction::kContinue;
  }

  std::deque<Piece> pieces;
  bool abandoned = false;  // The reader wants no more.

 private:
  const uint64_t& step_;
};

// Decodes one folder for RunCabFolder.
class FolderJob {
 public:
  FolderJob(const Source& source, RequestState& state, ArchiveResult& result,
            const CabFolderPlan& plan, uint8_t reserve,
            std::atomic<bool>& archive_stop, Scratch& scratch, Capture* capture)
      : source_(source),
        state_(state),
        result_(result),
        plan_(plan),
        reserve_(reserve),
        archive_stop_(archive_stop),
        scratch_(scratch),
        capture_(capture),
        options_(capture != nullptr ? capture->sink : state.sink) {}

  void Run();
  // Hands each wanted file to `fn` in folder order (Capture::stream).
  void RunStreams(const StreamFn& fn);

 private:
  class Reader;

  // One matched file while its folder is being decoded.
  struct File {
    size_t record = 0;
    uint64_t start = 0;
    uint64_t end = 0;
    bool started = false;
    bool done = false;
    std::optional<CallbackConsumer> callback;
    std::optional<FolderWriter> writer;
    std::optional<MemoryConsumer> memory;
    std::optional<FileSink> sink;
    // Whole-file delivery of a file that spans several output pieces.
    std::unique_ptr<uint8_t[]> whole;
    uint64_t whole_filled = 0;
  };

  FileRecord& RecordOf(const File& f) { return result_.records[f.record]; }
  bool Stopped() const {
    return state_.Stopped() || archive_stop_.load(std::memory_order_relaxed);
  }

  Status Setup();
  // Decodes the next block and hands out what is complete. False once the
  // job has ended (every file done, stopped, or failed).
  bool Step();
  Result<std::span<const uint8_t>> Fetch(size_t k);
  Status AppendLzxInput(size_t k);
  Status Produce(size_t k, bool wanted);
  void Dispatch();
  void Start(File& f, uint64_t piece_begin, uint64_t piece_end);
  void Feed(File& f, const uint8_t* data, size_t size);
  void Finish(File& f, Status status);
  void FailRest(Status status);
  bool AllDone();

  const Source& source_;
  RequestState& state_;
  ArchiveResult& result_;
  const CabFolderPlan& plan_;
  const uint8_t reserve_;
  std::atomic<bool>& archive_stop_;
  Scratch& scratch_;
  Capture* const capture_;
  const SinkOptions& options_;

  std::vector<File> files_;  // Sorted by start; never resized after Setup.
  std::deque<QueueConsumer> queues_;  // Capture::stream: one per file.
  uint64_t step_ = 0;                 // Steps taken so far.
  size_t next_block_ = 0;
  size_t first_open_ = 0;   // Files before this are done.
  size_t block_count_ = 0;  // Blocks this job decodes.
  CabMethod method_ = CabMethod::kNone;

  // Output: [history | piece | room for one more block]. Only MSZIP needs
  // the history (the previous 32 KB), but keeping it is cheap.
  uint8_t* out_begin_ = nullptr;
  uint8_t* pos_ = nullptr;
  size_t piece_ = 0;
  size_t history_ = 0;       // Valid bytes before out_begin_.
  uint64_t out_offset_ = 0;  // Folder offset of out_begin_.

  // Blocks read ahead (sources without a view).
  uint8_t* ahead_ = nullptr;
  size_t ahead_first_ = 0;
  size_t ahead_count_ = 0;
  std::vector<size_t> ahead_at_;  // Offset of each block in ahead_.

  // LZX: block payloads, back to back, from the current frame on.
  uint8_t* lzx_in_ = nullptr;
  size_t lzx_capacity_ = 0;
  size_t lzx_len_ = 0;
  size_t lzx_pos_ = 0;
  size_t lzx_appended_ = 0;  // Blocks appended so far.
};

void FolderJob::Run() {
  if (Status s = Setup(); !s.ok()) return FailRest(s);
  while (Step()) {
  }
}

bool FolderJob::Step() {
  ++step_;
  if (Stopped()) {
    FailRest(Status(StatusCode::kCancelled));
    return false;
  }
  if (AllDone()) return false;
  if (next_block_ == block_count_) {
    // Every byte any file needs was decoded; anything left is broken.
    FailRest(Status(StatusCode::kDirectoryMismatch));
    return false;
  }
  const size_t k = next_block_;
  const CabBlockRef& b = plan_.blocks[k];
  // A block is wanted if an unfinished file has bytes in it.
  const bool wanted = files_[first_open_].start < b.out_start + b.uncompressed;
  if (!wanted && pos_ != out_begin_) {
    // Hand out what is pending first. That ends the step: decoding the
    // block reuses the buffer that readers of Capture::stream still hold.
    Dispatch();
    return true;
  }
  ++next_block_;
  if (Status s = Produce(k, wanted); !s.ok()) {
    FailRest(s);
    return false;
  }
  if (static_cast<size_t>(pos_ - out_begin_) >= piece_ ||
      k + 1 == block_count_) {
    Dispatch();
  }
  return true;
}

// The bytes of files_[index], decoded on demand.
class FolderJob::Reader final : public PieceSource {
 public:
  Reader(FolderJob& job, size_t index) : job_(job), index_(index) {}

  ByteView Next() override {
    QueueConsumer& q = job_.queues_[index_];
    for (;;) {
      if (!q.pieces.empty()) {
        const QueueConsumer::Piece piece = q.pieces.front();
        q.pieces.pop_front();
        // A piece from an earlier step was overwritten since: this file
        // overlaps the one before it.
        if (piece.step != job_.step_) {
          overlap_ = true;
          return {};
        }
        return piece.data;
      }
      if (job_.files_[index_].done || !job_.Step()) return {};
    }
  }

  Status status() const override {
    if (overlap_) return Status(StatusCode::kLimitExceeded, 1);
    const File& f = job_.files_[index_];
    if (!f.done) return Status(StatusCode::kCancelled);
    return job_.RecordOf(f).status;
  }

 private:
  FolderJob& job_;
  const size_t index_;
  bool overlap_ = false;
};

void FolderJob::RunStreams(const StreamFn& fn) {
  const Status setup = Setup();
  if (!setup.ok()) FailRest(setup);
  for (size_t i = 0; i < files_.size(); ++i) {
    // A file that failed before it started has nothing to read.
    if (files_[i].done && !files_[i].started &&
        !RecordOf(files_[i]).status.ok()) {
      continue;
    }
    Reader reader(*this, i);
    fn(files_[i].record, reader);
    // Whatever the reader left is skipped.
    queues_[i].abandoned = true;
    queues_[i].pieces.clear();
    while (!files_[i].done && Step()) {
    }
  }
}

Status FolderJob::Setup() {
  method_ = static_cast<CabMethod>(plan_.compression & 0x000F);
  uint64_t needed_end = 0;
  for (size_t i = 0; i < plan_.records.size(); ++i) {
    const FileRecord& r = result_.records[plan_.records[i]];
    if (!r.status.ok()) continue;
    if (capture_ != nullptr && !capture_->wanted[plan_.records[i]]) continue;
    File f;
    f.record = plan_.records[i];
    f.start = plan_.starts[i];
    f.end = f.start + r.uncompressed_size;
    needed_end = std::max(needed_end, f.end);
    files_.push_back(std::move(f));
  }
  if (capture_ != nullptr && capture_->stream) {
    for (size_t i = 0; i < files_.size(); ++i) queues_.emplace_back(step_);
  }
  // Empty files need no data.
  for (File& f : files_) {
    if (f.start == f.end) {
      Start(f, f.start, f.end);
      if (!f.done) Feed(f, nullptr, 0);
      if (!f.done) Finish(f, Status::Ok());
    }
  }
  if (AllDone()) return Status::Ok();
  block_count_ =
      needed_end == 0 ? 0 : BlockAt(plan_.blocks, needed_end - 1) + 1;

  Arena& arena = scratch_.arena;
  // Output pieces: whole-file delivery uses 1 MB pieces (bigger files are
  // gathered), chunked delivery about chunk_size, in whole blocks.
  size_t piece = options_.whole_file
                     ? size_t{1} << 20
                     : std::clamp<size_t>(options_.chunk_size, size_t{64} << 10,
                                          size_t{16} << 20);
  piece_ = (piece + kFrame - 1) / kFrame * kFrame;
  auto* out = arena.AllocateArray<uint8_t>(
      kMszipHistory + piece_ + kFrame + kBufferSlack, 64);
  if (out == nullptr) return Status(StatusCode::kOutOfMemory);
  out_begin_ = out + kMszipHistory;
  pos_ = out_begin_;

  if (!source_.has_view()) {
    ahead_ = arena.AllocateArray<uint8_t>(
        std::max(kReadAhead, kMaxBlockBytes) + kBufferSlack, 64);
    if (ahead_ == nullptr) return Status(StatusCode::kOutOfMemory);
  }
  if (method_ == CabMethod::kLzx) {
    const unsigned bits = (plan_.compression >> 8) & 0x1F;
    if (scratch_.lzx == nullptr) {
      scratch_.lzx.reset(new (std::nothrow) LzxDecoder);
    }
    auto* window =
        arena.AllocateArray<uint8_t>(LzxDecoder::WindowBytes(bits), 64);
    lzx_capacity_ = 4 * size_t{65536};
    lzx_in_ = arena.AllocateArray<uint8_t>(lzx_capacity_ + kBufferSlack, 64);
    if (scratch_.lzx == nullptr || window == nullptr || lzx_in_ == nullptr) {
      return Status(StatusCode::kOutOfMemory);
    }
    return scratch_.lzx->Init(bits, {window, LzxDecoder::WindowBytes(bits)});
  }
  return Status::Ok();
}

Result<std::span<const uint8_t>> FolderJob::Fetch(size_t k) {
  const CabBlockRef& b = plan_.blocks[k];
  const size_t length = kCabDataHeaderSize + reserve_ + b.compressed;
  std::span<const uint8_t> block;
  if (source_.has_view()) {
    source_.Prefetch(b.offset, length);
    block = source_.View(b.offset, length);
  } else {
    if (k < ahead_first_ || k >= ahead_first_ + ahead_count_) {
      // Read this block and the ones right after it, up to kReadAhead.
      ahead_first_ = k;
      ahead_at_.clear();
      uint64_t end = b.offset;
      size_t m = k;
      for (; m < block_count_; ++m) {
        const CabBlockRef& n = plan_.blocks[m];
        const uint64_t n_end =
            n.offset + kCabDataHeaderSize + reserve_ + n.compressed;
        if (n.offset != end || (m > k && n_end - b.offset > kReadAhead)) break;
        ahead_at_.push_back(static_cast<size_t>(n.offset - b.offset));
        end = n_end;
      }
      ahead_count_ = m - k;
      const Status s =
          source_.Read(b.offset, {ahead_, static_cast<size_t>(end - b.offset)});
      if (!s.ok()) {
        ahead_count_ = 0;
        return s;
      }
    }
    block = {ahead_ + ahead_at_[k - ahead_first_], length};
  }
  if (block.size() != length) return Status(StatusCode::kTruncated);
  // CAB data have checksums instead of file CRCs; verify_crc covers both.
  if (options_.verify_crc && !CabBlockChecksumOk(block, reserve_)) {
    return Status(StatusCode::kCabChecksumMismatch);
  }
  return block;
}

Status FolderJob::AppendLzxInput(size_t k) {
  Result<std::span<const uint8_t>> block = Fetch(k);
  if (!block.ok()) return block.status();
  const auto payload = block->subspan(kCabDataHeaderSize + reserve_);
  if (lzx_len_ + payload.size() > lzx_capacity_) {
    std::memmove(lzx_in_, lzx_in_ + lzx_pos_, lzx_len_ - lzx_pos_);
    lzx_len_ -= lzx_pos_;
    lzx_pos_ = 0;
    if (lzx_len_ + payload.size() > lzx_capacity_) {
      return Status(StatusCode::kCorruptData);
    }
  }
  std::memcpy(lzx_in_ + lzx_len_, payload.data(), payload.size());
  lzx_len_ += payload.size();
  return Status::Ok();
}

Status FolderJob::Produce(size_t k, bool wanted) {
  const CabBlockRef& b = plan_.blocks[k];
  const size_t size = b.uncompressed;
  if (method_ == CabMethod::kLzx) {
    // A frame's bits normally end in its own block; give the decoder the
    // next block too in case they run over.
    const size_t through = std::min(k + 2, block_count_);
    while (lzx_appended_ < through) {
      if (Status s = AppendLzxInput(lzx_appended_++); !s.ok()) return s;
    }
    const Status s = scratch_.lzx->DecodeFrame({lzx_in_, lzx_len_}, lzx_pos_,
                                               size, wanted ? pos_ : nullptr);
    if (!s.ok()) return s;
    if (wanted) {
      pos_ += size;
    } else {
      out_offset_ += size;
    }
    return Status::Ok();
  }
  Result<std::span<const uint8_t>> block = Fetch(k);
  if (!block.ok()) return block.status();
  const auto payload = block->subspan(kCabDataHeaderSize + reserve_);
  if (method_ == CabMethod::kNone) {
    if (payload.size() != size) return Status(StatusCode::kDirectoryMismatch);
    if (!wanted) {
      out_offset_ += size;
      return Status::Ok();
    }
    std::memcpy(pos_, payload.data(), size);
    pos_ += size;
    return Status::Ok();
  }
  // MSZIP: "CK", then a Deflate stream that may refer to the previous
  // 32 KB of output. Every block is decoded, wanted or not, to keep that
  // history.
  if (payload.size() < 2 || payload[0] != 'C' || payload[1] != 'K') {
    return Status(StatusCode::kCorruptData);
  }
  const size_t history = std::min(
      kMszipHistory, static_cast<size_t>(pos_ - out_begin_) + history_);
  const Status s = scratch_.inflater->DecodeWithHistory(
      InflateFormat::kDeflate, payload.subspan(2), {pos_, size}, history);
  if (!s.ok()) {
    return s.code() == StatusCode::kDirectoryMismatch
               ? Status(StatusCode::kCorruptData)
               : s;
  }
  pos_ += size;
  return Status::Ok();
}

void FolderJob::Dispatch() {
  const auto length = static_cast<uint64_t>(pos_ - out_begin_);
  const uint64_t begin = out_offset_;
  const uint64_t end = begin + length;
  for (size_t i = first_open_; i < files_.size(); ++i) {
    File& f = files_[i];
    if (f.start >= end) break;
    if (f.done) continue;
    if (!f.started) {
      Start(f, begin, end);
      if (f.done) continue;
    }
    const uint64_t lo = std::max(f.start, begin);
    const uint64_t hi = std::min(f.end, end);
    if (hi > lo) {
      Feed(f, out_begin_ + (lo - begin), static_cast<size_t>(hi - lo));
    }
    if (!f.done && f.end <= end) Finish(f, Status::Ok());
  }
  while (first_open_ < files_.size() && files_[first_open_].done) ++first_open_;

  // Keep the last 32 KB as history for MSZIP, then start a new piece.
  const size_t keep =
      std::min(kMszipHistory, static_cast<size_t>(length) + history_);
  std::memmove(out_begin_ - keep, pos_ - keep, keep);
  history_ = keep;
  pos_ = out_begin_;
  out_offset_ = end;
}

void FolderJob::Start(File& f, uint64_t piece_begin, uint64_t piece_end) {
  FileRecord& r = RecordOf(f);
  f.started = true;
  if (Stopped()) {
    r.status = Status(StatusCode::kCancelled);
    r.disk_path = {};
    f.done = true;
    return;
  }
  const uint64_t size = r.uncompressed_size;
  if (capture_ != nullptr) {
    // Into memory or to a reader (an inner archive); counted by the caller.
    if (capture_->stream) {
      f.sink.emplace(state_, archive_stop_, r, options_,
                     queues_[static_cast<size_t>(&f - files_.data())]);
      return;
    }
    f.memory.emplace(capture_->slots[f.record]);
    f.sink.emplace(state_, archive_stop_, r, options_, *f.memory);
    return;
  }
  const uint64_t before =
      state_.output_total.fetch_add(size, std::memory_order_relaxed);
  const uint64_t max_total = state_.request.limits.max_total_output;
  if (before > max_total || size > max_total - before) {
    state_.output_total.fetch_sub(size, std::memory_order_relaxed);
    r.status = Status(StatusCode::kLimitExceeded, 4);
    r.disk_path = {};
    f.done = true;
    return;
  }
  ChunkConsumer* consumer = nullptr;
  if (state_.folder != nullptr) {
    f.writer.emplace(*state_.folder, state_, r, result_);
    const Status opened = f.writer->Open();
    if (!opened.ok()) {
      state_.output_total.fetch_sub(size, std::memory_order_relaxed);
      r.status = opened;
      f.writer.reset();
      f.done = true;
      return;
    }
    consumer = &*f.writer;
  } else {
    f.callback.emplace(state_.request.output.callback());
    consumer = &*f.callback;
  }
  f.sink.emplace(state_, archive_stop_, r, options_, *consumer);
  if (options_.whole_file && (f.start < piece_begin || f.end > piece_end)) {
    f.whole.reset(new (std::nothrow) uint8_t[size]);
    if (f.whole == nullptr) Finish(f, Status(StatusCode::kOutOfMemory));
  }
}

void FolderJob::Feed(File& f, const uint8_t* data, size_t size) {
  if (f.whole != nullptr) {
    std::memcpy(f.whole.get() + f.whole_filled, data, size);
    f.whole_filled += size;
    if (f.whole_filled < f.end - f.start) return;
    data = f.whole.get();
    size = static_cast<size_t>(f.whole_filled);
  }
  if (!f.sink.has_value()) return;
  if (!f.sink->Push({data, size}) && !f.sink->done()) {
    // The consumer wants no more (skip, stop or an error).
    Finish(f, Status::Ok());
  }
}

void FolderJob::Finish(File& f, Status status) {
  FileRecord& r = RecordOf(f);
  r.status = f.sink.has_value() ? f.sink->Finish(status) : status;
  if (!r.status.ok() && r.status.code() != StatusCode::kAlreadyExists) {
    r.disk_path = {};
  }
  f.sink.reset();
  f.writer.reset();
  f.callback.reset();
  f.memory.reset();
  f.whole.reset();
  f.done = true;
}

void FolderJob::FailRest(Status status) {
  for (size_t i = first_open_; i < files_.size(); ++i) {
    File& f = files_[i];
    if (f.done) continue;
    if (f.started) {
      Finish(f, status.code() == StatusCode::kCancelled
                    ? Status(StatusCode::kCancelled, 1)
                    : status);
    } else {
      RecordOf(f).status = status;
      RecordOf(f).disk_path = {};
      f.done = true;
    }
  }
  first_open_ = files_.size();
}

bool FolderJob::AllDone() {
  while (first_open_ < files_.size() && files_[first_open_].done) ++first_open_;
  return first_open_ == files_.size();
}

}  // namespace

void RunCabFolder(const Source& source, RequestState& state,
                  ArchiveResult& result, uint32_t folder,
                  std::atomic<bool>& archive_stop, Capture* capture) {
  const CabPlan& cab = *CabPlanOf(result);
  const CabFolderPlan& plan = cab.folders[folder];
  ScratchLease lease(state.context.scratch);
  if (!lease) {
    for (size_t r : plan.records) {
      if (capture != nullptr && !capture->wanted[r]) continue;
      if (result.records[r].status.ok()) {
        result.records[r].status = Status(StatusCode::kOutOfMemory);
        result.records[r].disk_path = {};
      }
    }
    return;
  }
  const Arena::Mark mark = lease->arena.GetMark();
  {
    FolderJob job(source, state, result, plan, cab.data_reserve, archive_stop,
                  *lease.get(), capture);
    if (capture != nullptr && capture->stream) {
      job.RunStreams(capture->stream);
    } else {
      job.Run();
    }
  }
  lease->arena.Rewind(mark);
}

}  // namespace fbme::internal
