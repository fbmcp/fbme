// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <string>
#include <utility>

#if defined(__APPLE__)
#include <sys/mount.h>
#include <sys/param.h>
#elif defined(__linux__)
#include <sys/vfs.h>
#endif

#include "src/platform/file.h"

namespace fbme::internal {

namespace {

bool IsLocalVolume(int fd) {
#if defined(__APPLE__)
  struct statfs fs;
  if (fstatfs(fd, &fs) != 0) return false;
  if ((fs.f_flags & MNT_LOCAL) == 0) return false;
#if defined(MNT_REMOVABLE)
  if ((fs.f_flags & MNT_REMOVABLE) != 0) return false;
#endif
  return true;
#elif defined(__linux__)
  struct statfs fs;
  if (fstatfs(fd, &fs) != 0) return false;
  switch (static_cast<unsigned long>(fs.f_type)) {
    case 0x6969:      // NFS
    case 0x517B:      // SMB
    case 0xFF534D42:  // CIFS
    case 0xFE534D42:  // SMB2
    case 0x65735546:  // FUSE
      return false;
    default:
      return true;
  }
#else
  (void)fd;
  return false;
#endif
}

}  // namespace

Result<File> File::Open(std::string_view utf8_path) {
  const std::string path(utf8_path);
  const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return Status(StatusCode::kIo, errno);
  struct stat st;
  if (fstat(fd, &st) != 0) {
    const int error = errno;
    close(fd);
    return Status(StatusCode::kIo, error);
  }
  if (!S_ISREG(st.st_mode)) {
    close(fd);
    return Status(StatusCode::kInvalidArgument);
  }
  File file;
  file.fd_ = fd;
  file.size_ = static_cast<uint64_t>(st.st_size);
  file.is_local_ = IsLocalVolume(fd);
  return file;
}

File::File(File&& other) noexcept { *this = std::move(other); }

File& File::operator=(File&& other) noexcept {
  if (this != &other) {
    if (fd_ >= 0) close(fd_);
    fd_ = std::exchange(other.fd_, -1);
    size_ = std::exchange(other.size_, 0);
    is_local_ = other.is_local_;
  }
  return *this;
}

File::~File() {
  if (fd_ >= 0) close(fd_);
}

bool File::is_open() const { return fd_ >= 0; }

Result<size_t> File::ReadAt(uint64_t offset, std::span<uint8_t> buffer) const {
  size_t done = 0;
  while (done < buffer.size()) {
    const ssize_t n = pread(fd_, buffer.data() + done, buffer.size() - done,
                            static_cast<off_t>(offset + done));
    if (n < 0) {
      if (errno == EINTR) continue;
      return Status(StatusCode::kIo, errno);
    }
    if (n == 0) break;  // End of file.
    done += static_cast<size_t>(n);
  }
  return done;
}

Status File::ReadExactAt(uint64_t offset, std::span<uint8_t> buffer) const {
  Result<size_t> n = ReadAt(offset, buffer);
  if (!n.ok()) return n.status();
  return *n == buffer.size() ? Status::Ok() : Status(StatusCode::kTruncated);
}

Status WriteWholeFile(std::string_view utf8_path, std::string_view data) {
  const std::string path(utf8_path);
  const int fd =
      open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) return Status(StatusCode::kIo, errno);
  size_t done = 0;
  while (done < data.size()) {
    const ssize_t n = write(fd, data.data() + done, data.size() - done);
    if (n < 0) {
      if (errno == EINTR) continue;
      const int error = errno;
      close(fd);
      return Status(StatusCode::kIo, error);
    }
    done += static_cast<size_t>(n);
  }
  if (close(fd) != 0) return Status(StatusCode::kIo, errno);
  return Status::Ok();
}

Result<MappedFile> MappedFile::Map(const File& file) {
  MappedFile mapped;
  if (file.size() == 0) return mapped;
  if (file.size() > SIZE_MAX) return Status(StatusCode::kOutOfMemory);
  const size_t size = static_cast<size_t>(file.size());
  void* p =
      mmap(nullptr, size, PROT_READ, MAP_PRIVATE, file.native_handle(), 0);
  if (p == MAP_FAILED) return Status(StatusCode::kIo, errno);
  mapped.data_ = static_cast<const uint8_t*>(p);
  mapped.size_ = size;
  return mapped;
}

MappedFile::MappedFile(MappedFile&& other) noexcept {
  *this = std::move(other);
}

MappedFile& MappedFile::operator=(MappedFile&& other) noexcept {
  if (this != &other) {
    Unmap();
    data_ = std::exchange(other.data_, nullptr);
    size_ = std::exchange(other.size_, 0);
  }
  return *this;
}

MappedFile::~MappedFile() { Unmap(); }

void MappedFile::Unmap() {
  if (data_ != nullptr) munmap(const_cast<uint8_t*>(data_), size_);
  data_ = nullptr;
  size_ = 0;
}

void MappedFile::Advise(Access access) const {
  if (data_ == nullptr) return;
  int advice = MADV_NORMAL;
  if (access == Access::kSequential) advice = MADV_SEQUENTIAL;
  if (access == Access::kRandom) advice = MADV_RANDOM;
  madvise(const_cast<uint8_t*>(data_), size_, advice);
}

void MappedFile::Prefetch(uint64_t offset, size_t length) const {
  if (data_ == nullptr || offset >= size_) return;
  const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  const size_t begin = static_cast<size_t>(offset) & ~(page - 1);
  const size_t end = std::min(size_, static_cast<size_t>(offset) + length);
  madvise(const_cast<uint8_t*>(data_) + begin, end - begin, MADV_WILLNEED);
}

}  // namespace fbme::internal
