// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Writing extracted files to disk (docs/performance/folder-writes.md).
//
// With many small files, creating files costs more than decoding them, so
// this layer keeps every file to a few system calls: one create, one
// write per piece, and one call each for the time stamp and the
// attributes. Files are created relative to an open handle of the output
// folder (openat on POSIX), so the kernel does not walk the whole absolute
// path for each one.
//
// On Windows, closing a written file can block while antivirus software
// scans it. Handles are therefore closed by a background thread, and
// OutputTree::Drain() waits for them before a request returns, so a client
// can open its files right away.

#ifndef FBME_SRC_PLATFORM_OUT_FILE_H_
#define FBME_SRC_PLATFORM_OUT_FILE_H_

#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "fbme/status.h"

namespace fbme::internal {

// The output folder of one request.
class OutputTree {
 public:
  // Creates `utf8_root` and its parents if needed, and opens it.
  static Result<OutputTree> Open(std::string_view utf8_root);

  OutputTree() = default;
  OutputTree(const OutputTree&) = delete;
  OutputTree& operator=(const OutputTree&) = delete;
  OutputTree(OutputTree&& other) noexcept;
  OutputTree& operator=(OutputTree&& other) noexcept;
  ~OutputTree();

  // The absolute path of the folder, with '/' separators, no trailing '/'.
  const std::string& root() const { return root_; }

  // Creates the folder `rel` ('/'-separated, below the root). Its parent
  // must exist. An existing folder is fine.
  Status MakeDir(std::string_view rel) const;

  // Deletes the finished file `rel`. A streamed inner ZIP uses it when its
  // central directory shows that a written file was not what it claimed.
  void Remove(std::string_view rel) const;

  // Waits until every file written through this tree is closed.
  void Drain() const;

#if defined(_WIN32)
  // Files whose handle is still being closed in the background.
  std::atomic<int64_t>& pending_closes() const { return *pending_closes_; }
#else
  int native_handle() const { return fd_; }
#endif

 private:
  std::string root_;
#if defined(_WIN32)
  std::unique_ptr<std::atomic<int64_t>> pending_closes_;
#else
  int fd_ = -1;
#endif
};

class OutFile {
 public:
  enum class Mode : uint8_t {
    kCreateNew,  // Fails with kAlreadyExists (detail 0) if the name exists.
    kReplace,    // Replaces a file (or symbolic link), never a folder.
  };

  struct Finish {
    bool set_time = false;
    int64_t modified_time = 0;  // Seconds since 1970-01-01 UTC.
    bool set_unix_mode = false;
    uint32_t unix_mode = 0;  // Permission bits; masked to 0777.
    bool set_attributes = false;
    uint32_t attributes = 0;  // DOS bits: 1 read-only, 2 hidden, 4 system.
    bool durable = false;
  };

  // Creates `rel` below `tree`. `rel` must stay valid and NUL-terminated
  // until the file is finished or aborted. kPathRejected if the OS calls
  // the name too long or invalid.
  static Result<OutFile> Create(const OutputTree& tree, std::string_view rel,
                                Mode mode);

  OutFile() = default;
  OutFile(const OutFile&) = delete;
  OutFile& operator=(const OutFile&) = delete;
  OutFile(OutFile&& other) noexcept;
  OutFile& operator=(OutFile&& other) noexcept;
  // An open file that was neither finished nor aborted is aborted.
  ~OutFile();

  // Reserves disk space for a file of `size` bytes. Only a hint.
  void Preallocate(uint64_t size);

  // Appends `data`.
  Status Write(std::span<const uint8_t> data);

  // Applies `finish` and closes the file.
  Status Close(const Finish& finish);

  // Closes and deletes the file.
  void Abort();

  bool is_open() const;

 private:
  const OutputTree* tree_ = nullptr;
  const char* rel_ = nullptr;  // NUL-terminated (see Create).
#if defined(_WIN32)
  void* handle_ = nullptr;  // HANDLE; nullptr when closed.
#else
  int fd_ = -1;
#endif
};

// Local time read as UTC (what MS-DOS time stamps hold) to real UTC, using
// the time zone rules of this machine for that date.
int64_t LocalAsUtcToUtc(int64_t local_seconds);

}  // namespace fbme::internal

#endif  // FBME_SRC_PLATFORM_OUT_FILE_H_
