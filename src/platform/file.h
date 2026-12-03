// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Read-only access to archive files: positioned reads and memory maps.
//
// Plain positioned reads (pread / ReadFile) are the default because they
// return clean errors when a drive disappears. Memory maps are offered for
// large archives on local volumes, where zero-copy pays off
// (docs/performance/io.md).

#ifndef FBME_SRC_PLATFORM_FILE_H_
#define FBME_SRC_PLATFORM_FILE_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "fbme/status.h"

namespace fbme::internal {

class File {
 public:
  // Opens an existing file for reading. `utf8_path` may be relative.
  static Result<File> Open(std::string_view utf8_path);

  File() = default;
  File(const File&) = delete;
  File& operator=(const File&) = delete;
  File(File&& other) noexcept;
  File& operator=(File&& other) noexcept;
  ~File();

  // Reads up to buffer.size() bytes at `offset`. Returns fewer bytes only at
  // the end of the file. Safe to call from several threads at once.
  Result<size_t> ReadAt(uint64_t offset, std::span<uint8_t> buffer) const;

  // Like ReadAt, but reaching the end early is a kTruncated error.
  Status ReadExactAt(uint64_t offset, std::span<uint8_t> buffer) const;

  uint64_t size() const { return size_; }

  // False for network shares and removable drives. Memory maps are only
  // used on local volumes, since a vanishing drive would crash the process.
  bool is_local() const { return is_local_; }

  bool is_open() const;

#if defined(_WIN32)
  void* native_handle() const { return handle_; }
#else
  int native_handle() const { return fd_; }
#endif

 private:
#if defined(_WIN32)
  void* handle_ = nullptr;  // HANDLE; nullptr when closed.
#else
  int fd_ = -1;
#endif
  uint64_t size_ = 0;
  bool is_local_ = true;
};

// A read-only view of a whole file.
class MappedFile {
 public:
  enum class Access : uint8_t { kNormal, kSequential, kRandom };

  // Maps all of `file`. An empty file gives an empty, valid mapping.
  static Result<MappedFile> Map(const File& file);

  MappedFile() = default;
  MappedFile(const MappedFile&) = delete;
  MappedFile& operator=(const MappedFile&) = delete;
  MappedFile(MappedFile&& other) noexcept;
  MappedFile& operator=(MappedFile&& other) noexcept;
  ~MappedFile();

  const uint8_t* data() const { return data_; }
  size_t size() const { return size_; }

  // Tells the OS how the mapping will be read.
  void Advise(Access access) const;

  // Asks the OS to start reading [offset, offset + length) into memory.
  void Prefetch(uint64_t offset, size_t length) const;

 private:
  void Unmap();

  const uint8_t* data_ = nullptr;
  size_t size_ = 0;
#if defined(_WIN32)
  void* mapping_ = nullptr;  // HANDLE of the file mapping object.
#endif
};

// Creates or replaces the file at `utf8_path` with `data`.
Status WriteWholeFile(std::string_view utf8_path, std::string_view data);

}  // namespace fbme::internal

#endif  // FBME_SRC_PLATFORM_FILE_H_
