// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// One archive format, as the engine sees it.
//
// The engine depends only on this interface: it detects an input's format,
// reads its directory, and runs its decoding jobs through it. Matching,
// limits, CRCs, chunking, folder output, scheduling and the Manifest stay
// in the engine. ZIP and CAB implement it (src/engine/zip_format.cc,
// src/engine/cab_format.cc).

#ifndef FBME_SRC_ENGINE_ARCHIVE_FORMAT_H_
#define FBME_SRC_ENGINE_ARCHIVE_FORMAT_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "fbme/fbme.h"

namespace fbme {
struct ArchiveResult;
}  // namespace fbme

namespace fbme::internal {

// Declared here, not included: RequestState reaches this header through
// the Context.
struct Capture;
class Matcher;
struct RequestState;
class Source;

// The decoding jobs of one archive for one run of the scheduler. A unit is
// format-private: a ZIP read group, a CAB folder.
class JobSet {
 public:
  virtual ~JobSet() = default;

  virtual size_t size() const = 0;
  // Bytes to read and produce; bigger units start first.
  virtual uint64_t work(size_t unit) const = 0;
  // Decodes one unit and hands its files to the callback or the output
  // folder, or into memory when `capture` is given. Units of one set may
  // run on several threads at once.
  virtual void Run(size_t unit, const Source& source, RequestState& state,
                   ArchiveResult& result, std::atomic<bool>& archive_stop,
                   Capture* capture) = 0;
};

// The most leading bytes a format's ProbeHead may ask for.
inline constexpr size_t kMaxProbeBytes = 4096;

class ArchiveFormat {
 public:
  virtual ~ArchiveFormat() = default;

  // The format's name: "zip", "cab", ... Unique in a Context. Records keep
  // the view, so it must be NUL-terminated and valid for the life of the
  // process (a literal, or an interned copy), not just of the Context.
  virtual std::string_view name() const = 0;
  // What records of this format report as their archive_kind.
  virtual DetectedKind kind() const = 0;
  // Names that mark an inner archive of this format (".zip").
  virtual std::span<const std::string> extensions() const = 0;

  // How many leading bytes ProbeHead looks at (at most kMaxProbeBytes).
  virtual size_t probe_bytes() const = 0;
  // True if `head` (at most probe_bytes(), fewer for short inputs) starts
  // like this format. Cheap.
  virtual bool ProbeHead(std::span<const uint8_t> head) const = 0;
  // A slower check, tried only when no format's ProbeHead matched (a ZIP
  // with data in front of it).
  virtual bool ProbeDeep(const Source& /*source*/) const { return false; }

  // Reads the directory and fills `result` with one record per match,
  // each with its location, and result.plan with what decoding needs.
  // `matcher` is the request's, or (nested kinds) the one that finds
  // inner archives. Sets result.processed when the directory was read.
  virtual void ReadDirectory(const Source& source, RequestState& state,
                             const Matcher& matcher,
                             ArchiveResult& result) const = 0;

  // Marks the records that cannot be decoded with their status. Inner
  // archive `candidates` are never delivered whole.
  virtual void CheckFiles(const RequestState& state, ArchiveResult& result,
                          bool candidates) const = 0;

  // The jobs for the Ok records of `result` (only those set in `only`, if
  // given). May be empty.
  virtual std::unique_ptr<JobSet> PlanJobs(
      const RequestState& state, const ArchiveResult& result,
      const std::vector<bool>* only) const = 0;

  // Optional ability: its jobs can hand a captured file to Capture::stream
  // piece by piece (CAB folders).
  virtual bool can_stream_capture() const { return false; }
  // Optional ability: an inner archive of this format can be read front to
  // back from such a stream (ZIP, src/engine/zip_stream.h).
  virtual bool can_stream_inner() const { return false; }
};

// The built-in formats.
const ArchiveFormat& ZipFormat();
const ArchiveFormat& CabFormat();

}  // namespace fbme::internal

#endif  // FBME_SRC_ENGINE_ARCHIVE_FORMAT_H_
