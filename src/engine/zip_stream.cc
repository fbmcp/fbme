// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/engine/zip_stream.h"

#include <algorithm>
#include <cstring>
#include <optional>
#include <unordered_map>
#include <unordered_set>

#include "src/codecs/deflate.h"
#include "src/codecs/inflate.h"
#include "src/core/compiler.h"
#include "src/engine/entry_name.h"
#include "src/engine/folder_output.h"
#include "src/engine/scratch.h"
#include "src/engine/zip_archive.h"
#include "src/formats/zip.h"

namespace fbme::internal {

namespace {

// Pieces handed to the inflater, and the size it emits.
constexpr size_t kPiece = size_t{1} << 20;
constexpr uint32_t kDescriptorSignature = 0x08074B50;  // PK\7\8
constexpr uint32_t kSpanMarker = 0x30304B50;           // PK00
constexpr uint16_t kZip64ExtraId = 0x0001;
constexpr uint64_t kMax32 = 0xFFFFFFFF;
// The directory and end records are held in memory to be checked; they
// may use at least this much, or max_whole_file if that is more.
constexpr uint64_t kMinTailLimit = uint64_t{64} << 20;
constexpr size_t kDescriptorRead = 24;

// Reads a stream of pieces front to back. Bytes are handed out without a
// copy where possible. A few bytes can be given back (Unread) when a
// decoder read past the end of its data.
class PieceReader {
 public:
  explicit PieceReader(PieceSource& in) : in_(in) {}

  uint64_t position() const { return position_; }
  // True once the source had no more bytes.
  bool ended() const { return ended_; }

  // Up to `max` bytes, valid until the next call; empty only at the end.
  ByteView Take(uint64_t max) {
    if (max == 0) return {};
    ByteView v;
    bool from_back = false;
    if (back_begin_ < back_end_) {
      v = {back_ + back_begin_, static_cast<size_t>(std::min<uint64_t>(
                                    back_end_ - back_begin_, max))};
      back_begin_ += v.size();
      from_back = true;
    } else {
      while (at_ == piece_.size()) {
        if (ended_) return {};
        piece_ = in_.Next();
        at_ = 0;
        if (piece_.empty()) {
          ended_ = true;
          return {};
        }
      }
      v = piece_.subspan(at_, static_cast<size_t>(std::min<uint64_t>(
                                  piece_.size() - at_, max)));
      at_ += v.size();
    }
    std::memcpy(before_, recent_, kKeep);
    before_len_ = recent_len_;
    Remember(v);
    last_len_ = v.size();
    last_from_back_ = from_back;
    position_ += v.size();
    return v;
  }

  bool ReadExact(uint8_t* dst, size_t n) {
    for (size_t done = 0; done < n;) {
      const ByteView v = Take(n - done);
      if (v.empty()) return false;
      std::memcpy(dst + done, v.data(), v.size());
      done += v.size();
    }
    return true;
  }

  bool Skip(uint64_t n) {
    while (n > 0) {
      const ByteView v = Take(std::min<uint64_t>(n, kPiece));
      if (v.empty()) return false;
      n -= v.size();
    }
    return true;
  }

  // Exactly `n` bytes: a view into the stream if they sit in one piece,
  // else a copy in `arena`. Valid until the next call.
  Status Gather(uint64_t n, Arena& arena, ByteView& out) {
    out = {};
    if (n == 0) return Status::Ok();
    const ByteView first = Take(n);
    if (first.size() == n) {
      out = first;
      return Status::Ok();
    }
    if (first.empty()) return Status(StatusCode::kTruncated);
    auto* buffer =
        arena.AllocateArray<uint8_t>(static_cast<size_t>(n) + kBufferSlack, 64);
    if (buffer == nullptr) return Status(StatusCode::kOutOfMemory);
    std::memcpy(buffer, first.data(), first.size());
    if (!ReadExact(buffer + first.size(),
                   static_cast<size_t>(n - first.size()))) {
      return Status(StatusCode::kTruncated);
    }
    out = {buffer, static_cast<size_t>(n)};
    return Status::Ok();
  }

  // Gives back the last `n` bytes taken, so they are read again. Works
  // for the whole last Take plus up to kKeep bytes before it; once per
  // Take.
  bool Unread(size_t n) {
    if (n == 0) return true;
    if (n > position_) return false;
    if (n <= last_len_) {
      if (last_from_back_) {
        back_begin_ -= n;
      } else {
        at_ -= n;
      }
    } else {
      const size_t extra = n - last_len_;
      if (extra > before_len_) return false;
      if (last_from_back_) {
        back_begin_ -= last_len_;
      } else {
        at_ -= last_len_;
      }
      const size_t rest = back_end_ - back_begin_;
      if (extra + rest > sizeof(back_)) return false;
      uint8_t joined[sizeof(back_)];
      std::memcpy(joined, before_ + kKeep - extra, extra);
      std::memcpy(joined + extra, back_ + back_begin_, rest);
      std::memcpy(back_, joined, extra + rest);
      back_begin_ = 0;
      back_end_ = extra + rest;
    }
    position_ -= n;
    last_len_ = 0;
    before_len_ = 0;
    recent_len_ = 0;
    return true;
  }

 private:
  static constexpr size_t kKeep = 16;

  // Keeps the last kKeep bytes taken, right-aligned in recent_.
  void Remember(ByteView v) {
    const size_t n = v.size();
    if (n >= kKeep) {
      std::memcpy(recent_, v.data() + n - kKeep, kKeep);
      recent_len_ = kKeep;
      return;
    }
    std::memmove(recent_, recent_ + n, kKeep - n);
    std::memcpy(recent_ + kKeep - n, v.data(), n);
    recent_len_ = std::min(kKeep, recent_len_ + n);
  }

  PieceSource& in_;
  uint64_t position_ = 0;
  ByteView piece_;
  size_t at_ = 0;
  bool ended_ = false;
  // Bytes given back, read before the piece.
  uint8_t back_[96];
  size_t back_begin_ = 0;
  size_t back_end_ = 0;
  // The last kKeep bytes taken, and those before the last Take.
  uint8_t recent_[kKeep] = {};
  size_t recent_len_ = 0;
  uint8_t before_[kKeep] = {};
  size_t before_len_ = 0;
  size_t last_len_ = 0;
  bool last_from_back_ = false;
};

// Calls fn(id, data) for each well-formed extra field.
template <typename Fn>
void ForEachLocalExtra(std::span<const uint8_t> extra, Fn&& fn) {
  size_t i = 0;
  while (i + 4 <= extra.size()) {
    const uint16_t id = Load16Le(extra.data() + i);
    const size_t size = Load16Le(extra.data() + i + 2);
    if (i + 4 + size > extra.size()) return;
    fn(id, extra.subspan(i + 4, size));
    i += 4 + size;
  }
}

bool SameName(const StreamedEntry& s, std::span<const uint8_t> name,
              bool utf8) {
  return s.utf8 == utf8 && s.name.size() == name.size() &&
         std::memcmp(s.name.data(), name.data(), name.size()) == 0;
}

// The streamed record of `s` is not what the directory says.
void Mismatch(RequestState& state, ArchiveResult& result,
              const StreamedEntry& s) {
  FileRecord& r = result.records[s.record];
  // Its file was written: take it away again.
  if (r.status.ok() && state.folder != nullptr) {
    RemoveOutput(*state.folder, r);
  }
  r.status = Status(StatusCode::kDirectoryMismatch);
}

// Checks `entries` against the central directory of `zip`, which must
// start at `cd_start` (if not UINT64_MAX). Records that disagree get
// kDirectoryMismatch. With a `missing` target, matching files of the
// directory that the stream did not show are added to its result.
// Returns false if the directory cannot be read (or is elsewhere).
bool VerifyDirectory(RequestState& state, const Source& zip, uint64_t cd_start,
                     std::vector<StreamedEntry>& entries, ArchiveResult& result,
                     const ZipStreamTarget* missing) {
  const Limits& limits = state.request.limits;
  const uint64_t size = zip.size();
  const uint64_t from = cd_start == UINT64_MAX ? 0 : cd_start;
  const uint64_t tail_start =
      std::max(from, size > kZipMaxTail ? size - kZipMaxTail : 0);
  const std::span<const uint8_t> tail = zip.View(tail_start, size - tail_start);
  if (tail.empty()) return false;
  const Result<ZipLayout> layout = ParseZipEnd(zip, tail, size);
  if (!layout.ok() || layout->entry_count > limits.max_entries) return false;
  if (cd_start != UINT64_MAX &&
      (layout->delta != 0 || layout->cd_offset != cd_start)) {
    return false;
  }
  const std::span<const uint8_t> cd =
      zip.View(layout->cd_offset, layout->cd_size);
  if (cd.empty() && layout->cd_size != 0) return false;

  std::unordered_map<uint64_t, size_t> by_local;
  for (size_t i = 0; i < entries.size(); ++i) {
    by_local.emplace(entries[i].local_offset, i);
  }
  std::vector<bool> claimed(entries.size(), false);
  const Matcher& matcher = state.matcher;
  std::string utf8_name;
  uint64_t seen = 0;
  bool too_many = false;
  const Status walk =
      ForEachZipCentralEntry(cd, [&](const ZipCentralEntry& central) {
        if (++seen > limits.max_entries) {
          too_many = true;
          return false;
        }
        ZipCentralEntry e = central;
        const bool sizes_ok = ApplyZip64Extra(e).ok();
        bool utf8 = false;
        const std::span<const uint8_t> name = ZipEntryName(e, utf8);
        const bool matches =
            matcher.Matches(MatchableName(name, utf8, LegacyCodePage::kCp437,
                                          matcher.needs_utf8(), utf8_name));
        bool same_name = false;
        const auto it =
            sizes_ok ? by_local.find(e.local_offset +
                                     static_cast<uint64_t>(layout->delta))
                     : by_local.end();
        if (it != by_local.end() && !claimed[it->second]) {
          claimed[it->second] = true;
          const StreamedEntry& s = entries[it->second];
          same_name = SameName(s, name, utf8);
          const bool same = matches && same_name && e.method == s.method &&
                            ZipDetails(e).is_encrypted == s.encrypted &&
                            e.crc32 == s.crc32 &&
                            e.compressed_size == s.compressed_size &&
                            e.uncompressed_size == s.uncompressed_size;
          if (!same) {
            Mismatch(state, result, s);
          } else {
            // The directory has the full metadata: local headers hold no
            // attributes, and may lack the extended time stamp.
            const ZipEntryDetails d = ZipDetails(e);
            FileRecord& r = result.records[s.record];
            r.attributes = d.attributes;
            r.unix_mode = d.unix_mode;
            r.modified_time = d.modified_time;
            r.modified_time_is_utc = d.modified_time_is_utc;
          }
        }
        if (matches && !same_name && missing != nullptr) {
          // The directory lists a wanted file the stream did not show.
          FileRecord r = MakeZipRecord(result.arena, e, name, utf8,
                                       missing->source_name, limits);
          r.inner = missing->inner;
          r.status = Status(StatusCode::kDirectoryMismatch);
          result.records.push_back(r);
        }
        return true;
      });
  if (too_many || !walk.ok()) return false;
  // Streamed files the directory does not list.
  for (size_t i = 0; i < entries.size(); ++i) {
    if (!claimed[i]) Mismatch(state, result, entries[i]);
  }
  return true;
}

class Streamer {
 public:
  Streamer(RequestState& state, const ZipStreamTarget& target,
           PieceSource& bytes)
      : state_(state),
        target_(target),
        result_(*target.result),
        bytes_(bytes),
        reader_(bytes),
        lease_(state.context.scratch) {}

  StreamedZip Run();

 private:
  bool Entry();
  void Tail(uint64_t cd_start, uint32_t signature);

  // Sets how streaming ended; returns false so callers can stop.
  bool End(StreamedZip::End end, Status status = Status::Ok()) {
    out_.end = end;
    out_.status = status;
    return false;
  }
  // The stream ended or broke where it should not: a decoding error of
  // the CAB folder fails the inner archive, anything else means the local
  // headers cannot be followed.
  bool Broken() {
    if (reader_.ended() && !bytes_.status().ok()) {
      return End(StreamedZip::End::kFailed, bytes_.status());
    }
    return End(StreamedZip::End::kFallback);
  }
  // Broken() while reading the data of the last matched entry. A fallback
  // decodes the entry again, so it is dropped here; otherwise it keeps
  // the error.
  bool BrokenDuringEntry() {
    Broken();
    FileRecord& r = result_.records.back();
    if (out_.end == StreamedZip::End::kFallback) {
      result_.records.pop_back();
      out_.entries.pop_back();
    } else if (r.status.ok()) {
      r.status = out_.status;
      r.disk_path = {};
    }
    return false;
  }
  // Why decoding stopped short: the CAB folder's error if it had one.
  Status ShortStatus(Status decoded) const {
    if (!decoded.ok() && reader_.ended() && !bytes_.status().ok()) {
      return bytes_.status();
    }
    return decoded;
  }

  ChunkConsumer* Open(FileRecord& r, std::optional<FolderWriter>& writer,
                      std::optional<CallbackConsumer>& callback);
  bool DeliverKnown(size_t index);
  Status DecodeKnown(const FileRecord& r, FileSink& sink);
  void DeliverBuffer(size_t index, ByteView data);
  Status Inflate(InflateFormat format, std::vector<uint8_t>* collect,
                 uint64_t& produced, bool& overflow);
  bool ReadDescriptor(bool zip64, uint64_t consumed, uint32_t& crc,
                      uint64_t& compressed, uint64_t& uncompressed);

  RequestState& state_;
  const ZipStreamTarget& target_;
  ArchiveResult& result_;
  PieceSource& bytes_;
  PieceReader reader_;
  ScratchLease lease_;
  std::atomic<bool> archive_stop_{false};
  StreamedZip out_;
  uint64_t entries_seen_ = 0;
  std::vector<uint8_t> header_;
  std::vector<uint8_t> collected_;
  std::string utf8_name_;
};

StreamedZip Streamer::Run() {
  if (!lease_) {
    End(StreamedZip::End::kFailed, Status(StatusCode::kOutOfMemory));
    return std::move(out_);
  }
  uint8_t sig[4];
  if (!reader_.ReadExact(sig, 4)) {
    Broken();
    // Too short to be a ZIP.
    if (out_.end == StreamedZip::End::kFallback) {
      out_.end = StreamedZip::End::kNotZip;
    }
    return std::move(out_);
  }
  uint32_t signature = Load32Le(sig);
  if (signature == kDescriptorSignature || signature == kSpanMarker) {
    // A marker some tools write before the first local header.
    if (!reader_.ReadExact(sig, 4)) {
      Broken();
      return std::move(out_);
    }
    signature = Load32Le(sig);
  } else if (signature != kZipLocalSignature && signature != kZipEndSignature) {
    End(StreamedZip::End::kNotZip);
    return std::move(out_);
  }
  for (;;) {
    if (state_.Stopped() || archive_stop_.load(std::memory_order_relaxed)) {
      End(StreamedZip::End::kFailed, Status(StatusCode::kCancelled));
      return std::move(out_);
    }
    if (signature == kZipLocalSignature) {
      if (!Entry()) return std::move(out_);
    } else if (signature == kZipCentralSignature ||
               signature == kZip64EndSignature ||
               signature == kZipEndSignature) {
      Tail(reader_.position() - 4, signature);
      return std::move(out_);
    } else {
      End(StreamedZip::End::kFallback);
      return std::move(out_);
    }
    if (!reader_.ReadExact(sig, 4)) {
      Broken();
      return std::move(out_);
    }
    signature = Load32Le(sig);
  }
}

bool Streamer::Entry() {
  const Limits& limits = state_.request.limits;
  const uint64_t local = reader_.position() - 4;
  uint8_t h[kZipLocalHeaderSize - 4];
  if (!reader_.ReadExact(h, sizeof(h))) return Broken();
  ZipCentralEntry e;
  e.flags = Load16Le(h + 2);
  e.method = Load16Le(h + 4);
  e.dos_time = Load16Le(h + 6);
  e.dos_date = Load16Le(h + 8);
  e.crc32 = Load32Le(h + 10);
  e.compressed_size = Load32Le(h + 14);
  e.uncompressed_size = Load32Le(h + 18);
  const size_t name_size = Load16Le(h + 22);
  const size_t extra_size = Load16Le(h + 24);
  header_.resize(name_size + extra_size);
  if (!reader_.ReadExact(header_.data(), header_.size())) return Broken();
  e.name = {header_.data(), name_size};
  e.extra = {header_.data() + name_size, extra_size};
  if (++entries_seen_ > limits.max_entries) {
    return End(StreamedZip::End::kFailed, Status(StatusCode::kLimitExceeded));
  }

  // ZIP64: a local header's extra holds both sizes, uncompressed first.
  bool zip64 = false;
  bool zip64_ok = true;
  const bool maxed =
      e.compressed_size == kMax32 || e.uncompressed_size == kMax32;
  ForEachLocalExtra(e.extra, [&](uint16_t id, std::span<const uint8_t> d) {
    if (id != kZip64ExtraId || zip64) return;
    zip64 = true;
    if (!maxed) return;
    if (d.size() < 16) {
      zip64_ok = false;
      return;
    }
    e.uncompressed_size = Load64Le(d.data());
    e.compressed_size = Load64Le(d.data() + 8);
  });
  if (!zip64_ok || (maxed && !zip64)) return End(StreamedZip::End::kFallback);

  const bool bit3 = (e.flags & 0x0008) != 0;
  const ZipEntryDetails d = ZipDetails(e);
  const bool deflate =
      d.method == Method::kDeflate || d.method == Method::kDeflate64;
  // Without sizes, only a Deflate stream shows where it ends.
  if (bit3 && (!deflate || d.is_encrypted)) {
    return End(StreamedZip::End::kFallback);
  }
  const InflateFormat format = d.method == Method::kDeflate64
                                   ? InflateFormat::kDeflate64
                                   : InflateFormat::kDeflate;
  bool utf8 = false;
  const std::span<const uint8_t> name = ZipEntryName(e, utf8);
  const Matcher& matcher = state_.matcher;
  const bool matched = matcher.Matches(MatchableName(
      name, utf8, LegacyCodePage::kCp437, matcher.needs_utf8(), utf8_name_));
  const uint64_t data_offset = reader_.position();

  if (!matched) {
    if (!bit3) return reader_.Skip(e.compressed_size) || Broken();
    uint64_t produced = 0;
    bool overflow = false;
    const Status s = Inflate(format, nullptr, produced, overflow);
    if (!s.ok()) return Broken();
    uint32_t crc = 0;
    uint64_t compressed = 0;
    uint64_t uncompressed = 0;
    return ReadDescriptor(zip64, reader_.position() - data_offset, crc,
                          compressed, uncompressed) ||
           Broken();
  }

  // A match: its record, with the location inside the inner ZIP.
  ZipCentralEntry for_record = e;
  for_record.local_offset = 0;  // Nothing for ApplyZip64Extra to look up.
  for_record.disk_start = 0;
  FileRecord r = MakeZipRecord(result_.arena, for_record, name, utf8,
                               target_.source_name, limits);
  r.inner = target_.inner;
  auto* range = result_.arena.AllocateArray<ByteRange>(1);
  if (range != nullptr) {
    range->offset = data_offset;
    range->length = e.compressed_size;
    r.location.ranges = {range, 1};
    const bool raw = d.method == Method::kStored && !d.is_encrypted;
    r.location.kind =
        raw ? LocationKind::kPhysicalRaw : LocationKind::kPhysicalCompressed;
    r.location.directly_readable = raw;
  } else if (r.status.ok()) {
    r.status = Status(StatusCode::kOutOfMemory);
  }
  const size_t index = result_.records.size();
  result_.records.push_back(r);
  StreamedEntry s;
  s.record = index;
  s.local_offset = local;
  s.data_offset = data_offset;
  s.name.assign(name.begin(), name.end());
  s.utf8 = utf8;
  s.encrypted = d.is_encrypted;
  s.method = e.method;
  s.crc32 = e.crc32;
  s.compressed_size = e.compressed_size;
  s.uncompressed_size = e.uncompressed_size;
  out_.entries.push_back(std::move(s));
  FileRecord& rec = result_.records[index];

  if (!bit3) {
    if (rec.status.ok() && d.method == Method::kStored && !d.is_encrypted &&
        e.compressed_size != e.uncompressed_size) {
      rec.status = Status(StatusCode::kDirectoryMismatch);
    }
    if (rec.status.ok() && state_.decode) {
      rec.status = CheckZipRecord(rec, state_, state_.sink.whole_file);
    }
    if (!rec.status.ok() || !state_.decode) {
      return reader_.Skip(e.compressed_size) || BrokenDuringEntry();
    }
    return DeliverKnown(index) || BrokenDuringEntry();
  }

  // Bit 3: decode to find the end (into memory if it is to be delivered),
  // then take the sizes and CRC from the data descriptor.
  const bool collect = state_.decode && rec.status.ok();
  collected_.clear();
  uint64_t produced = 0;
  bool overflow = false;
  if (!Inflate(format, collect ? &collected_ : nullptr, produced, overflow)
           .ok()) {
    return BrokenDuringEntry();
  }
  uint32_t crc = 0;
  uint64_t compressed = 0;
  uint64_t uncompressed = 0;
  if (!ReadDescriptor(zip64, reader_.position() - data_offset, crc, compressed,
                      uncompressed)) {
    return BrokenDuringEntry();
  }
  FileRecord& done = result_.records[index];
  StreamedEntry& entry = out_.entries.back();
  done.crc32 = entry.crc32 = crc;
  done.compressed_size = entry.compressed_size = compressed;
  done.uncompressed_size = entry.uncompressed_size = uncompressed;
  if (range != nullptr) range->length = compressed;
  if (done.status.ok() && produced != uncompressed) {
    done.status = Status(StatusCode::kDirectoryMismatch);
  }
  if (collect && done.status.ok()) {
    // Held in memory whole, so it must fit like a whole file.
    done.status = overflow ? Status(StatusCode::kLimitExceeded, 2)
                           : CheckZipRecord(done, state_, false);
  }
  if (collect && done.status.ok()) DeliverBuffer(index, collected_);
  return true;
}

void Streamer::Tail(uint64_t cd_start, uint32_t signature) {
  const uint64_t n = target_.size - cd_start;
  const uint64_t limit = std::max(state_.max_whole_file, kMinTailLimit);
  if (target_.size < cd_start + 4 || n > limit) {
    End(StreamedZip::End::kFallback);
    return;
  }
  std::vector<uint8_t> tail(static_cast<size_t>(n));
  for (int i = 0; i < 4; ++i) {
    tail[i] = static_cast<uint8_t>(signature >> (8 * i));
  }
  if (!reader_.ReadExact(tail.data() + 4, tail.size() - 4)) {
    Broken();
    return;
  }
  const Source window = Source::Window(std::string(target_.source_name), tail,
                                       cd_start, target_.size);
  if (!VerifyDirectory(state_, window, cd_start, out_.entries, result_,
                       &target_)) {
    End(StreamedZip::End::kFallback);
    return;
  }
  End(StreamedZip::End::kDone);
}

// Plans the output and counts the file against the request's output limit.
// Null (with the record's status set) if it is not to be delivered.
ChunkConsumer* Streamer::Open(FileRecord& r,
                              std::optional<FolderWriter>& writer,
                              std::optional<CallbackConsumer>& callback) {
  if (state_.folder != nullptr) {
    PlanOutputPath(*state_.folder, state_.matcher, result_, r, target_.prefix);
    if (!r.status.ok()) return nullptr;
  }
  const uint64_t size = r.uncompressed_size;
  const uint64_t max_total = state_.request.limits.max_total_output;
  const uint64_t before =
      state_.output_total.fetch_add(size, std::memory_order_relaxed);
  if (before > max_total || size > max_total - before) {
    state_.output_total.fetch_sub(size, std::memory_order_relaxed);
    r.status = Status(StatusCode::kLimitExceeded, 4);
    r.disk_path = {};
    return nullptr;
  }
  if (state_.folder != nullptr) {
    writer.emplace(*state_.folder, state_, r, result_);
    const Status opened = writer->Open();
    if (!opened.ok()) {
      // Nothing will be written, so the file does not count.
      state_.output_total.fetch_sub(size, std::memory_order_relaxed);
      r.status = opened;
      return nullptr;
    }
    return &*writer;
  }
  callback.emplace(state_.request.output.callback());
  return &*callback;
}

bool Streamer::DeliverKnown(size_t index) {
  FileRecord& r = result_.records[index];
  const uint64_t compressed = r.compressed_size;
  std::optional<FolderWriter> writer;
  std::optional<CallbackConsumer> callback;
  ChunkConsumer* consumer = Open(r, writer, callback);
  if (consumer == nullptr) return reader_.Skip(compressed);
  const uint64_t start = reader_.position();
  bool in_step = true;
  {
    FileSink sink(state_, archive_stop_, r, state_.sink, *consumer);
    const Status decoded = ShortStatus(DecodeKnown(r, sink));
    // Whatever the decoder (or a stopping consumer) left is skipped.
    const uint64_t used = reader_.position() - start;
    in_step = used <= compressed && reader_.Skip(compressed - used);
    r.status = sink.Finish(decoded);
  }
  if (!r.status.ok() && r.status.code() != StatusCode::kAlreadyExists) {
    r.disk_path = {};
  }
  return in_step;
}

// Input and output of a streaming decode.
struct InflateIo {
  PieceReader* reader = nullptr;
  uint64_t left = UINT64_MAX;  // Compressed bytes still to hand out.
  uint64_t handed = 0;
  FileSink* sink = nullptr;                 // Known sizes: deliver.
  std::vector<uint8_t>* collect = nullptr;  // Bit 3: keep.
  uint64_t cap = 0;
  uint64_t produced = 0;
  bool overflow = false;
};

std::span<const uint8_t> PullPiece(void* context) {
  auto& io = *static_cast<InflateIo*>(context);
  const ByteView v = io.reader->Take(std::min<uint64_t>(io.left, kPiece));
  io.left -= v.size();
  io.handed += v.size();
  return v;
}

bool PushPiece(void* context, std::span<const uint8_t> data) {
  auto& io = *static_cast<InflateIo*>(context);
  io.produced += data.size();
  if (io.sink != nullptr) return io.sink->Push(data);
  if (io.collect != nullptr && !io.overflow) {
    if (io.collect->size() + data.size() > io.cap) {
      // Too big to hold; keep decoding only to find the end.
      io.overflow = true;
      io.collect->clear();
      io.collect->shrink_to_fit();
    } else {
      io.collect->insert(io.collect->end(), data.begin(), data.end());
    }
  }
  return true;
}

Status Streamer::DecodeKnown(const FileRecord& r, FileSink& sink) {
  Arena& arena = lease_->arena;
  const Arena::Mark mark = arena.GetMark();
  struct Rewind {
    Arena& arena;
    Arena::Mark mark;
    ~Rewind() { arena.Rewind(mark); }
  } rewind{arena, mark};

  const SinkOptions& options = state_.sink;
  const uint64_t compressed = r.compressed_size;
  const uint64_t size = r.uncompressed_size;
  if (r.method == Method::kStored) {
    if (options.whole_file) {
      ByteView in;
      const Status s = reader_.Gather(compressed, arena, in);
      if (!s.ok()) return s;
      sink.Push(in);
      return Status::Ok();
    }
    for (uint64_t left = compressed; left > 0;) {
      const ByteView v = reader_.Take(std::min<uint64_t>(left, kPiece));
      if (v.empty()) return Status(StatusCode::kTruncated);
      left -= v.size();
      if (!sink.Push(v)) break;
    }
    return Status::Ok();
  }

  const InflateFormat format = r.method == Method::kDeflate64
                                   ? InflateFormat::kDeflate64
                                   : InflateFormat::kDeflate;
  if (options.whole_file || size <= options.chunk_size) {
    // Decode straight into one buffer of the exact size.
    ByteView in;
    const Status got = reader_.Gather(compressed, arena, in);
    if (!got.ok()) return got;
    auto* out = arena.AllocateArray<uint8_t>(
        static_cast<size_t>(size) + kBufferSlack, 64);
    if (out == nullptr) return Status(StatusCode::kOutOfMemory);
    const std::span<uint8_t> dst(out, static_cast<size_t>(size));
    const Status s = format == InflateFormat::kDeflate
                         ? InflateWithLibdeflate(lease_->deflate, in, dst)
                         : lease_->inflater->DecodeWhole(format, in, dst);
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
  InflateIo io;
  io.reader = &reader_;
  io.left = compressed;
  io.sink = &sink;
  return lease_->inflater->DecodeStream(
      format, PullPiece, PushPiece, &io,
      {work, Inflater::StreamBufferSize(chunk)}, chunk);
}

void Streamer::DeliverBuffer(size_t index, ByteView data) {
  FileRecord& r = result_.records[index];
  std::optional<FolderWriter> writer;
  std::optional<CallbackConsumer> callback;
  ChunkConsumer* consumer = Open(r, writer, callback);
  if (consumer == nullptr) return;
  {
    FileSink sink(state_, archive_stop_, r, state_.sink, *consumer);
    sink.Push(data);
    r.status = sink.Finish(Status::Ok());
  }
  if (!r.status.ok() && r.status.code() != StatusCode::kAlreadyExists) {
    r.disk_path = {};
  }
}

// Decodes a Deflate stream of unknown size (bit 3) and leaves the reader
// right after it. `collect` (if set) receives the bytes, up to
// max_whole_file; beyond that `overflow` is set.
Status Streamer::Inflate(InflateFormat format, std::vector<uint8_t>* collect,
                         uint64_t& produced, bool& overflow) {
  Arena& arena = lease_->arena;
  const Arena::Mark mark = arena.GetMark();
  auto* work =
      arena.AllocateArray<uint8_t>(Inflater::StreamBufferSize(kPiece), 64);
  if (work == nullptr) return Status(StatusCode::kOutOfMemory);
  InflateIo io;
  io.reader = &reader_;
  io.collect = collect;
  io.cap = state_.max_whole_file;
  Inflater& inflater = *lease_->inflater;
  const Status s =
      inflater.DecodeStream(format, PullPiece, PushPiece, &io,
                            {work, Inflater::StreamBufferSize(kPiece)}, kPiece);
  arena.Rewind(mark);
  if (!s.ok()) return s;
  produced = io.produced;
  overflow = io.overflow;
  // The inflater may have taken bytes past the end of its stream.
  const uint64_t consumed = inflater.input_consumed();
  if (consumed > io.handed || !reader_.Unread(io.handed - consumed)) {
    return Status(StatusCode::kCorruptData);
  }
  return Status::Ok();
}

// Reads the data descriptor after an entry with bit 3. Its signature is
// optional and its sizes are 4 or 8 bytes; the form whose compressed size
// equals `consumed` (what the decoder used) is the right one.
bool Streamer::ReadDescriptor(bool zip64, uint64_t consumed, uint32_t& crc,
                              uint64_t& compressed, uint64_t& uncompressed) {
  // A valid ZIP always has at least an end record (22 bytes) after the
  // smallest descriptor (12), so these bytes exist.
  uint8_t b[kDescriptorRead];
  if (!reader_.ReadExact(b, sizeof(b))) return false;
  struct Form {
    bool signature;
    bool wide;
  };
  const Form zip64_forms[4] = {
      {true, true}, {false, true}, {true, false}, {false, false}};
  const Form plain_forms[4] = {
      {true, false}, {false, false}, {true, true}, {false, true}};
  for (const Form& f : zip64 ? zip64_forms : plain_forms) {
    if (f.signature && Load32Le(b) != kDescriptorSignature) continue;
    const uint8_t* p = b + (f.signature ? 4 : 0);
    const uint64_t c = f.wide ? Load64Le(p + 4) : Load32Le(p + 4);
    if (c != consumed) continue;
    crc = Load32Le(p);
    compressed = c;
    uncompressed = f.wide ? Load64Le(p + 12) : Load32Le(p + 8);
    const size_t used = (f.signature ? 4 : 0) + 4 + (f.wide ? 16 : 8);
    return reader_.Unread(sizeof(b) - used);
  }
  return false;
}

}  // namespace

StreamedZip StreamInnerZip(RequestState& state, const ZipStreamTarget& target,
                           PieceSource& bytes) {
  Streamer streamer(state, target, bytes);
  return streamer.Run();
}

void MergeMaterialized(RequestState& state, const Source* zip,
                       StreamedZip& streamed, ArchiveResult& delivered,
                       ArchiveResult& materialized) {
  if (zip == nullptr ||
      !VerifyDirectory(state, *zip, UINT64_MAX, streamed.entries, delivered,
                       nullptr)) {
    // No directory to vouch for them.
    for (const StreamedEntry& s : streamed.entries) {
      Mismatch(state, delivered, s);
    }
  }
  std::unordered_set<uint64_t> offsets;
  std::unordered_set<std::string_view> paths;
  for (const StreamedEntry& s : streamed.entries) {
    offsets.insert(s.data_offset);
    paths.insert(delivered.records[s.record].path);
  }
  std::erase_if(materialized.records, [&](const FileRecord& r) {
    if (r.type != RecordType::kFile) return false;
    if (!r.location.ranges.empty()) {
      return offsets.contains(r.location.ranges[0].offset);
    }
    return paths.contains(r.path);
  });
}

}  // namespace fbme::internal
