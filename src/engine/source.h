// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// The bytes of one input archive: a file on disk (read with positioned
// reads or memory-mapped) or a client memory span
// (docs/performance/io.md).

#ifndef FBME_SRC_ENGINE_SOURCE_H_
#define FBME_SRC_ENGINE_SOURCE_H_

#include <cstdint>
#include <span>
#include <string>

#include "fbme/fbme.h"
#include "fbme/status.h"
#include "src/platform/file.h"

namespace fbme::internal {

class Source {
 public:
  // Opens `input`. Files are memory-mapped when `io` asks for it and the
  // file is on a local volume; otherwise they are read with pread/ReadFile.
  static Result<Source> Open(const ArchiveInput& input,
                             const IoOptions& io = {});

  // Bytes [offset, offset + length) of `parent`, read through it with no
  // copy (an inner archive stored in one piece). `parent` must outlive the
  // slice and must contain the range. The name is the parent's.
  static Source Slice(const Source& parent, uint64_t offset, uint64_t length);

  // A source of `size` bytes of which only [start, start + bytes.size())
  // are held, in `bytes`; reading anything else is kTruncated. A streamed
  // inner ZIP uses it to parse its tail with the ZIP's own offsets.
  static Source Window(std::string name, std::span<const uint8_t> bytes,
                       uint64_t start, uint64_t size);

  uint64_t size() const { return size_; }

  // The record's source_file: the absolute path, or the memory input name.
  const std::string& name() const { return name_; }

  // Reads exactly buffer.size() bytes at `offset`; kTruncated if the input
  // is too short, kIo if the OS (or a mapped page) fails.
  Status Read(uint64_t offset, std::span<uint8_t> buffer) const;

  // A direct view of the bytes, no copy, or an empty span when there is no
  // safe view: files read with pread, and on Windows mapped files too, as
  // their pages may only be touched through guarded copies.
  std::span<const uint8_t> View(uint64_t offset, uint64_t length) const;
  bool has_view() const {
    return parent_ != nullptr ? parent_->has_view() : (has_view_ || size_ == 0);
  }

  bool is_mapped() const { return map_.data() != nullptr; }

  // Hints that [offset, offset + length) will be read soon.
  void Prefetch(uint64_t offset, uint64_t length) const;

 private:
  File file_;
  MappedFile map_;
  std::span<const uint8_t> memory_;  // Client memory or the mapping.
  const Source* parent_ = nullptr;   // Set for slices.
  uint64_t base_ = 0;                // Offset of a slice in its parent.
  uint64_t window_ = 0;              // Offset of memory_ (windows only).
  bool is_window_ = false;
  bool has_view_ = false;
  uint64_t size_ = 0;
  std::string name_;
};

}  // namespace fbme::internal

#endif  // FBME_SRC_ENGINE_SOURCE_H_
