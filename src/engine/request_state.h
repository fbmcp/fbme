// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// What every part of one running request shares.

#ifndef FBME_SRC_ENGINE_REQUEST_STATE_H_
#define FBME_SRC_ENGINE_REQUEST_STATE_H_

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "fbme/fbme.h"
#include "src/engine/context_impl.h"
#include "src/engine/matcher.h"

namespace fbme::internal {

class ArchiveFormat;
struct FolderState;

// How decoded bytes are cut and checked before they are handed on.
struct SinkOptions {
  bool whole_file = true;
  size_t chunk_size = size_t{1} << 20;
  bool verify_crc = true;
};

struct RequestState {
  RequestState(const Request& r, const Matcher& m, Context::Impl& c,
               uint64_t whole_file_limit, const SinkOptions& sink_options,
               bool run_parallel)
      : request(r),
        matcher(m),
        context(c),
        decode(r.output.kind() != Output::Kind::kLocations),
        max_whole_file(whole_file_limit),
        sink(sink_options),
        parallel(run_parallel) {}

  // True once the request should end: a callback said kStopAll, kError
  // met an existing file, or the client cancelled.
  bool Stopped() const {
    return stop_all.load(std::memory_order_relaxed) ||
           request.cancel.cancelled();
  }

  const Request& request;
  const Matcher& matcher;
  Context::Impl& context;
  const bool decode;  // False in locations mode.
  const uint64_t max_whole_file;
  const SinkOptions sink;
  // Several threads decode at once. False: one thread, input order.
  const bool parallel;
  FolderState* folder = nullptr;  // Set in folder mode.
  // The format of the inputs, and (nested kinds) of the inner archives
  // (else null).
  const ArchiveFormat* outer = nullptr;
  const ArchiveFormat* inner = nullptr;
  std::atomic<bool> stop_all{false};
  // Uncompressed bytes of the files started so far (Limits::max_total_output).
  std::atomic<uint64_t> output_total{0};
};

}  // namespace fbme::internal

#endif  // FBME_SRC_ENGINE_REQUEST_STATE_H_
