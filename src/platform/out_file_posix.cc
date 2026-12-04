// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>
#include <utility>

#include "src/platform/out_file.h"

namespace fbme::internal {

namespace {

// Refuse symbolic links in the final component, and on macOS in every
// component, so an archive's files never land outside the output folder
// through a link that was already there. (macOS rejects the two flags
// together with EINVAL; O_NOFOLLOW_ANY covers the last component too.)
#if defined(O_NOFOLLOW_ANY)
constexpr int kNoFollow = O_NOFOLLOW_ANY;
#else
constexpr int kNoFollow = O_NOFOLLOW;
#endif

// One write() call is limited to INT_MAX bytes on macOS.
constexpr size_t kMaxWrite = size_t{1} << 30;

Status OpenError(int error) {
  if (error == ENAMETOOLONG || error == EILSEQ) {
    return Status(StatusCode::kPathRejected, error);
  }
  if (error == EEXIST || error == EISDIR) {
    return Status(StatusCode::kAlreadyExists, 0);
  }
  return Status(StatusCode::kIo, error);
}

int OpenAt(int dir, const char* rel, int flags) {
  int fd;
  do {
    fd = openat(dir, rel, flags | O_WRONLY | O_CREAT | O_CLOEXEC | kNoFollow,
                0666);
  } while (fd < 0 && errno == EINTR);
  return fd;
}

}  // namespace

Result<OutputTree> OutputTree::Open(std::string_view utf8_root) {
  if (utf8_root.empty()) return Status(StatusCode::kInvalidArgument);
  std::error_code error;
  const std::filesystem::path given(
      std::u8string(utf8_root.begin(), utf8_root.end()));
  std::filesystem::path p = std::filesystem::absolute(given, error);
  if (error) return Status(StatusCode::kIo, error.value());
  p = p.lexically_normal();
  std::filesystem::create_directories(p, error);
  if (error) return Status(StatusCode::kIo, error.value());

  OutputTree tree;
  tree.fd_ = open(p.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (tree.fd_ < 0) return Status(StatusCode::kIo, errno);
  const std::u8string u8 = p.generic_u8string();
  tree.root_.assign(u8.begin(), u8.end());
  // "/out/" -> "/out"; the file system root becomes "", so joining with
  // "/" + rel gives "/rel".
  while (!tree.root_.empty() && tree.root_.back() == '/') tree.root_.pop_back();
  return tree;
}

OutputTree::OutputTree(OutputTree&& other) noexcept {
  *this = std::move(other);
}

OutputTree& OutputTree::operator=(OutputTree&& other) noexcept {
  if (this != &other) {
    if (fd_ >= 0) close(fd_);
    fd_ = std::exchange(other.fd_, -1);
    root_ = std::move(other.root_);
  }
  return *this;
}

OutputTree::~OutputTree() {
  if (fd_ >= 0) close(fd_);
}

Status OutputTree::MakeDir(std::string_view rel) const {
  const std::string path(rel);
  if (mkdirat(fd_, path.c_str(), 0777) == 0) return Status::Ok();
  const int error = errno;
  if (error != EEXIST) return OpenError(error);
  // Something is there: fine only if it is a real folder, not a file and
  // not a link that could point anywhere.
  struct stat st;
  if (fstatat(fd_, path.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
    return Status(StatusCode::kIo, errno);
  }
  return S_ISDIR(st.st_mode) ? Status::Ok()
                             : Status(StatusCode::kAlreadyExists, 0);
}

void OutputTree::Remove(std::string_view rel) const {
  const std::string path(rel);
  unlinkat(fd_, path.c_str(), 0);
}

void OutputTree::Drain() const {}

Result<OutFile> OutFile::Create(const OutputTree& tree, std::string_view rel,
                                Mode mode) {
  const int dir = tree.native_handle();
  const char* path = rel.data();  // NUL-terminated by contract.
  int fd = OpenAt(dir, path, mode == Mode::kCreateNew ? O_EXCL : O_TRUNC);
  if (fd < 0 && mode == Mode::kReplace &&
      (errno == ELOOP || errno == EACCES || errno == EPERM)) {
    // A symbolic link, or a read-only file from an earlier run: replace the
    // name itself rather than what it points to.
    if (unlinkat(dir, path, 0) == 0) fd = OpenAt(dir, path, O_EXCL);
  }
  if (fd < 0) return OpenError(errno);
  OutFile file;
  file.tree_ = &tree;
  file.rel_ = path;
  file.fd_ = fd;
  return file;
}

OutFile::OutFile(OutFile&& other) noexcept { *this = std::move(other); }

OutFile& OutFile::operator=(OutFile&& other) noexcept {
  if (this != &other) {
    Abort();
    tree_ = std::exchange(other.tree_, nullptr);
    rel_ = std::exchange(other.rel_, nullptr);
    fd_ = std::exchange(other.fd_, -1);
  }
  return *this;
}

OutFile::~OutFile() { Abort(); }

bool OutFile::is_open() const { return fd_ >= 0; }

void OutFile::Preallocate(uint64_t size) {
#if defined(__APPLE__)
  fstore_t store = {F_ALLOCATECONTIG | F_ALLOCATEALL, F_PEOFPOSMODE, 0,
                    static_cast<off_t>(size), 0};
  if (fcntl(fd_, F_PREALLOCATE, &store) != 0) {
    store.fst_flags = F_ALLOCATEALL;
    fcntl(fd_, F_PREALLOCATE, &store);
  }
#else
  (void)size;
#endif
}

Status OutFile::Write(std::span<const uint8_t> data) {
  while (!data.empty()) {
    const ssize_t n = write(fd_, data.data(), std::min(data.size(), kMaxWrite));
    if (n < 0) {
      if (errno == EINTR) continue;
      return Status(StatusCode::kIo, errno);
    }
    data = data.subspan(static_cast<size_t>(n));
  }
  return Status::Ok();
}

Status OutFile::Close(const Finish& finish) {
  // Time stamps and attributes are best effort: some file systems (FAT,
  // network shares) refuse them, and the file is still good.
  if (finish.set_time) {
    const timespec t{static_cast<time_t>(finish.modified_time), 0};
    const timespec times[2] = {t, t};
    futimens(fd_, times);
  }
  if (finish.set_unix_mode) {
    fchmod(fd_, static_cast<mode_t>(finish.unix_mode & 0777));
  } else if (finish.set_attributes && (finish.attributes & 1) != 0) {
    fchmod(fd_, 0444);
  }
  Status status;
  if (finish.durable) {
#if defined(F_FULLFSYNC)
    // fsync() on macOS does not flush the drive's own cache.
    if (fcntl(fd_, F_FULLFSYNC) != 0 && fsync(fd_) != 0) {
      status = Status(StatusCode::kIo, errno);
    }
#else
    if (fsync(fd_) != 0) status = Status(StatusCode::kIo, errno);
#endif
  }
  if (close(std::exchange(fd_, -1)) != 0 && status.ok()) {
    status = Status(StatusCode::kIo, errno);
  }
  if (!status.ok()) unlinkat(tree_->native_handle(), rel_, 0);
  return status;
}

void OutFile::Abort() {
  if (fd_ < 0) return;
  close(std::exchange(fd_, -1));
  unlinkat(tree_->native_handle(), rel_, 0);
}

int64_t LocalAsUtcToUtc(int64_t local_seconds) {
  const auto t = static_cast<time_t>(local_seconds);
  std::tm tm;
  if (gmtime_r(&t, &tm) == nullptr) return local_seconds;
  tm.tm_isdst = -1;  // Let mktime decide whether summer time applies.
  // mktime reads the time zone and may set it up again on any call. glibc
  // guards that with a lock that ThreadSanitizer cannot see, so callers take
  // turns here. It runs once per file written, after the data.
  static std::mutex mktime_mutex;
  time_t utc;
  {
    std::lock_guard<std::mutex> lock(mktime_mutex);
    utc = mktime(&tm);
  }
  return utc == static_cast<time_t>(-1) ? local_seconds
                                        : static_cast<int64_t>(utc);
}

}  // namespace fbme::internal
