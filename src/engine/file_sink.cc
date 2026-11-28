// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/engine/file_sink.h"

#include <algorithm>
#include <cstring>

#include "src/codecs/crc32.h"

namespace fbme::internal {

CallbackAction MemoryConsumer::Consume(const FileRecord& /*record*/,
                                       const Chunk& chunk) {
  const uint64_t room = slot_.limit - slot_.filled;
  const size_t n =
      static_cast<size_t>(std::min<uint64_t>(room, chunk.data.size()));
  std::memcpy(slot_.data + slot_.filled, chunk.data.data(), n);
  slot_.filled += n;
  // A peek has what it wanted; stop decoding the file.
  if (slot_.filled == slot_.limit && !chunk.last) {
    return CallbackAction::kSkipRestOfFile;
  }
  return CallbackAction::kContinue;
}

FileSink::FileSink(RequestState& state, std::atomic<bool>& archive_stop,
                   const FileRecord& record, const SinkOptions& options,
                   ChunkConsumer& consumer)
    : state_(state),
      archive_stop_(archive_stop),
      record_(record),
      options_(options),
      consumer_(consumer),
      check_crc_(options.verify_crc &&
                 record.archive_kind != DetectedKind::kCab) {}

bool FileSink::Push(ByteView data) {
  if (done_ || !status_.ok()) return false;
  const uint64_t size = record_.uncompressed_size;
  if (data.size() > size - total_) {
    status_ = Status(StatusCode::kDirectoryMismatch);
    return false;
  }
  if (check_crc_) crc_ = Crc32(crc_, data);
  const size_t chunk = options_.whole_file
                           ? data.size()
                           : std::max<size_t>(options_.chunk_size, 1);
  while (!data.empty()) {
    const size_t n = std::min(data.size(), chunk);
    total_ += n;
    if (!Deliver(data.first(n), total_ == size)) return false;
    data = data.subspan(n);
  }
  return true;
}

bool FileSink::Deliver(ByteView piece, bool last) {
  // Another thread may have stopped the request or the archive.
  if (state_.Stopped() || archive_stop_.load(std::memory_order_relaxed)) {
    status_ = Status(StatusCode::kCancelled, started_ ? 1 : 0);
    return false;
  }
  if (last && check_crc_ && crc_ != record_.crc32) {
    status_ = Status(StatusCode::kCrcMismatch);
    return false;
  }
  const Chunk c{piece, total_ - piece.size(), last};
  started_ = true;
  const CallbackAction action = consumer_.Consume(record_, c);
  if (!consumer_.error.ok()) {
    status_ = consumer_.error;
    return false;
  }
  switch (action) {
    case CallbackAction::kContinue:
      break;
    case CallbackAction::kSkipRestOfFile:
      if (!last) status_ = Status(StatusCode::kCancelled, 1);
      done_ = last;
      return false;
    case CallbackAction::kStopArchive:
      archive_stop_.store(true, std::memory_order_relaxed);
      if (!last) status_ = Status(StatusCode::kCancelled, 1);
      done_ = last;
      return false;
    case CallbackAction::kStopAll:
      state_.stop_all.store(true, std::memory_order_relaxed);
      if (!last) status_ = Status(StatusCode::kCancelled, 1);
      done_ = last;
      return false;
  }
  done_ = last;
  return !last;
}

Status FileSink::Finish(Status decode_status) {
  return consumer_.End(Settle(decode_status));
}

Status FileSink::Settle(Status decode_status) {
  if (done_) return Status::Ok();
  if (!status_.ok()) return status_;
  if (!decode_status.ok()) return decode_status;
  if (total_ != record_.uncompressed_size) {
    return Status(StatusCode::kDirectoryMismatch);
  }
  // Only an empty file gets here: it still gets its one `last` chunk.
  Deliver({}, true);
  return done_ ? Status::Ok() : status_;
}

}  // namespace fbme::internal
