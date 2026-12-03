// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Takes one file's decoded bytes and hands them on
// (docs/features/output-modes.md).
//
// A decoder pushes the file's bytes in order, in pieces of any size. The
// sink re-cuts them into chunks (one chunk in whole-file mode), keeps a
// running CRC, checks the size, and passes each chunk to a ChunkConsumer:
// the client's callback, or the writer of folder mode. The chunk that
// completes the file is passed on only after the CRC matched, so
// `Chunk::last` always means "complete and good".

#ifndef FBME_SRC_ENGINE_FILE_SINK_H_
#define FBME_SRC_ENGINE_FILE_SINK_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "fbme/fbme.h"
#include "src/engine/request_state.h"

namespace fbme::internal {

// Where a sink's chunks go.
class ChunkConsumer {
 public:
  // Takes one chunk. To fail the file, set `error` and return
  // kSkipRestOfFile.
  virtual CallbackAction Consume(const FileRecord& record,
                                 const Chunk& chunk) = 0;
  // Called once with the file's final status; may turn Ok into an error.
  virtual Status End(Status status) { return status; }

  Status error;

 protected:
  ~ChunkConsumer() = default;
};

// Hands chunks to the request's callback.
class CallbackConsumer final : public ChunkConsumer {
 public:
  explicit CallbackConsumer(const ChunkCallback& fn) : fn_(fn) {}
  CallbackAction Consume(const FileRecord& record,
                         const Chunk& chunk) override {
    return fn_(record, chunk);
  }

 private:
  const ChunkCallback& fn_;
};

// Nested kinds: a file decoded into memory instead of to the client (an
// inner archive, or its first bytes to check its kind).
struct CaptureSlot {
  uint8_t* data = nullptr;
  uint64_t limit = 0;  // Bytes wanted; fewer than the file means "peek".
  uint64_t filled = 0;
};

// The bytes of one file, pulled in order by a reader that drives the
// decoding (a streamed inner ZIP inside a CAB folder).
class PieceSource {
 public:
  // The next bytes of the file, valid until the next call. Empty at the
  // end of the file, or when decoding failed (see status()).
  virtual ByteView Next() = 0;
  // Ok once every byte was handed out; otherwise why they stopped.
  virtual Status status() const = 0;

 protected:
  ~PieceSource() = default;
};

// Called once per wanted record, in folder order, with its bytes.
using StreamFn = std::function<void(size_t record, PieceSource& bytes)>;

// Where a decoding job sends its files when it captures them.
struct Capture {
  SinkOptions sink;
  std::vector<CaptureSlot> slots;  // One per record of the archive.
  std::vector<bool> wanted;        // Only these records are decoded.
  // CAB folders only: if set, the wanted records are handed to `stream`
  // piece by piece instead of being copied into `slots`.
  StreamFn stream;
};

class MemoryConsumer final : public ChunkConsumer {
 public:
  explicit MemoryConsumer(CaptureSlot& slot) : slot_(slot) {}
  CallbackAction Consume(const FileRecord& record, const Chunk& chunk) override;

 private:
  CaptureSlot& slot_;
};

class FileSink {
 public:
  // `archive_stop` is shared by the files of one archive (kStopArchive).
  FileSink(RequestState& state, std::atomic<bool>& archive_stop,
           const FileRecord& record, const SinkOptions& options,
           ChunkConsumer& consumer);

  // Takes the next bytes. Returns false when no more are wanted: the file
  // is complete, failed, or the consumer (or a cancel) said stop.
  bool Push(ByteView data);

  // The record's final status, given how decoding ended.
  Status Finish(Status decode_status);

  bool done() const { return done_; }

 private:
  bool Deliver(ByteView piece, bool last);
  Status Settle(Status decode_status);

  RequestState& state_;
  std::atomic<bool>& archive_stop_;
  const FileRecord& record_;
  const SinkOptions& options_;
  ChunkConsumer& consumer_;
  // CAB files have no CRC; their block checksums are checked instead.
  const bool check_crc_;
  uint64_t total_ = 0;  // Bytes pushed so far.
  uint32_t crc_ = 0;
  bool started_ = false;
  bool done_ = false;
  Status status_;
};

}  // namespace fbme::internal

#endif  // FBME_SRC_ENGINE_FILE_SINK_H_
