// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include <windows.h>

#include <algorithm>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

#include "src/platform/out_file.h"
#include "src/platform/win_path.h"

namespace fbme::internal {

namespace {

// One WriteFile call takes at most a DWORD of bytes.
constexpr size_t kMaxWrite = size_t{1} << 30;

Status Win32Error(DWORD error) {
  switch (error) {
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS:
      return Status(StatusCode::kAlreadyExists, 0);
    case ERROR_FILENAME_EXCED_RANGE:
    case ERROR_INVALID_NAME:
    case ERROR_BAD_PATHNAME:
    case ERROR_DIRECTORY:
      return Status(StatusCode::kPathRejected, static_cast<int64_t>(error));
    default:
      return Status(StatusCode::kIo, static_cast<int64_t>(error));
  }
}

bool FullPath(const OutputTree& tree, std::string_view rel,
              std::wstring& wide) {
  std::string path = tree.root();
  path.push_back('/');
  path.append(rel);
  return Utf8ToWidePath(path, wide);
}

// Closes handles on one background thread: CloseHandle can block while
// antivirus software scans a new file (the trick rustup uses). The thread
// lives as long as the process, so it is never joined at unload time.
class Closer {
 public:
  static Closer& Get() {
    static Closer* closer = new Closer();  // Never destroyed on purpose.
    return *closer;
  }

  void Close(HANDLE handle, std::atomic<int64_t>& pending) {
    pending.fetch_add(1, std::memory_order_relaxed);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      queue_.push_back({handle, &pending});
    }
    cv_.notify_one();
  }

 private:
  struct Item {
    HANDLE handle;
    std::atomic<int64_t>* pending;
  };

  Closer() {
    std::thread([this] { Loop(); }).detach();
  }

  void Loop() {
    for (;;) {
      Item item;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [&] { return !queue_.empty(); });
        item = queue_.front();
        queue_.pop_front();
      }
      CloseHandle(item.handle);
      if (item.pending->fetch_sub(1, std::memory_order_release) == 1) {
        item.pending->notify_all();
      }
    }
  }

  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<Item> queue_;
};

FILETIME ToFileTime(int64_t unix_seconds) {
  constexpr int64_t kSecondsFrom1601To1970 = 11644473600;
  const uint64_t t =
      static_cast<uint64_t>(unix_seconds + kSecondsFrom1601To1970) * 10000000;
  FILETIME ft;
  ft.dwLowDateTime = static_cast<DWORD>(t);
  ft.dwHighDateTime = static_cast<DWORD>(t >> 32);
  return ft;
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
  if (!std::filesystem::is_directory(p, error)) {
    return Status(StatusCode::kIo, error.value());
  }
  OutputTree tree;
  const std::u8string u8 = p.generic_u8string();
  tree.root_.assign(u8.begin(), u8.end());
  while (!tree.root_.empty() && tree.root_.back() == '/') tree.root_.pop_back();
  tree.pending_closes_ = std::make_unique<std::atomic<int64_t>>(0);
  return tree;
}

OutputTree::OutputTree(OutputTree&& other) noexcept {
  *this = std::move(other);
}

OutputTree& OutputTree::operator=(OutputTree&& other) noexcept {
  if (this != &other) {
    Drain();
    root_ = std::move(other.root_);
    pending_closes_ = std::move(other.pending_closes_);
  }
  return *this;
}

OutputTree::~OutputTree() { Drain(); }

Status OutputTree::MakeDir(std::string_view rel) const {
  std::wstring path;
  if (!FullPath(*this, rel, path)) return Status(StatusCode::kPathRejected);
  if (CreateDirectoryW(path.c_str(), nullptr)) return Status::Ok();
  const DWORD error = GetLastError();
  if (error != ERROR_ALREADY_EXISTS) return Win32Error(error);
  // Fine only if it is a real folder, not a file or a link.
  const DWORD attributes = GetFileAttributesW(path.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES) return Win32Error(GetLastError());
  const bool real_dir = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
                        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
  return real_dir ? Status::Ok() : Status(StatusCode::kAlreadyExists, 0);
}

void OutputTree::Remove(std::string_view rel) const {
  // The handle may still be closing in the background.
  Drain();
  std::wstring path;
  if (!FullPath(*this, rel, path)) return;
  SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
  DeleteFileW(path.c_str());
}

void OutputTree::Drain() const {
  if (pending_closes_ == nullptr) return;
  for (;;) {
    const int64_t n = pending_closes_->load(std::memory_order_acquire);
    if (n == 0) return;
    pending_closes_->wait(n, std::memory_order_acquire);
  }
}

Result<OutFile> OutFile::Create(const OutputTree& tree, std::string_view rel,
                                Mode mode) {
  std::wstring path;
  if (!FullPath(tree, rel, path)) return Status(StatusCode::kPathRejected);
  if (mode == Mode::kReplace) {
    // Replace a link or a read-only, hidden or system file by deleting the
    // name first: CREATE_ALWAYS would follow the link, or fail.
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES) {
      if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return Status(StatusCode::kAlreadyExists, 0);
      }
      if ((attributes &
           (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_READONLY |
            FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) != 0) {
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(path.c_str());
      }
    }
  }
  const DWORD disposition =
      mode == Mode::kCreateNew ? CREATE_NEW : CREATE_ALWAYS;
  HANDLE handle =
      CreateFileW(path.c_str(), GENERIC_WRITE | DELETE,
                  FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, disposition,
                  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return Win32Error(GetLastError());
  OutFile file;
  file.tree_ = &tree;
  file.rel_ = rel.data();
  file.handle_ = handle;
  return file;
}

OutFile::OutFile(OutFile&& other) noexcept { *this = std::move(other); }

OutFile& OutFile::operator=(OutFile&& other) noexcept {
  if (this != &other) {
    Abort();
    tree_ = std::exchange(other.tree_, nullptr);
    rel_ = std::exchange(other.rel_, nullptr);
    handle_ = std::exchange(other.handle_, nullptr);
  }
  return *this;
}

OutFile::~OutFile() { Abort(); }

bool OutFile::is_open() const { return handle_ != nullptr; }

void OutFile::Preallocate(uint64_t size) {
  FILE_ALLOCATION_INFO info;
  info.AllocationSize.QuadPart = static_cast<LONGLONG>(size);
  SetFileInformationByHandle(handle_, FileAllocationInfo, &info, sizeof(info));
}

Status OutFile::Write(std::span<const uint8_t> data) {
  while (!data.empty()) {
    DWORD written = 0;
    const auto n = static_cast<DWORD>(std::min(data.size(), kMaxWrite));
    if (!WriteFile(handle_, data.data(), n, &written, nullptr)) {
      return Status(StatusCode::kIo, static_cast<int64_t>(GetLastError()));
    }
    data = data.subspan(written);
  }
  return Status::Ok();
}

Status OutFile::Close(const Finish& finish) {
  // Time stamps and attributes are best effort, as on POSIX.
  FILE_BASIC_INFO basic = {};
  bool set_basic = false;
  if (finish.set_time) {
    const FILETIME ft = ToFileTime(finish.modified_time);
    basic.LastWriteTime.LowPart = ft.dwLowDateTime;
    basic.LastWriteTime.HighPart = static_cast<LONG>(ft.dwHighDateTime);
    basic.LastAccessTime = basic.LastWriteTime;
    set_basic = true;
  }
  const DWORD kept =
      FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM;
  DWORD attributes = finish.set_attributes ? (finish.attributes & kept) : 0;
  if (attributes == 0 && finish.set_unix_mode &&
      (finish.unix_mode & 0222) == 0) {
    attributes = FILE_ATTRIBUTE_READONLY;
  }
  if (attributes != 0) {
    basic.FileAttributes = attributes;  // 0 would mean "leave unchanged".
    set_basic = true;
  }
  if (set_basic) {
    SetFileInformationByHandle(handle_, FileBasicInfo, &basic, sizeof(basic));
  }
  Status status;
  if (finish.durable && !FlushFileBuffers(handle_)) {
    status = Status(StatusCode::kIo, static_cast<int64_t>(GetLastError()));
    FILE_DISPOSITION_INFO dispose = {TRUE};
    SetFileInformationByHandle(handle_, FileDispositionInfo, &dispose,
                               sizeof(dispose));
  }
  Closer::Get().Close(std::exchange(handle_, nullptr), tree_->pending_closes());
  return status;
}

void OutFile::Abort() {
  if (handle_ == nullptr) return;
  // Delete when the handle closes, so the name never shows a partial file
  // once the request has returned.
  FILE_DISPOSITION_INFO dispose = {TRUE};
  SetFileInformationByHandle(handle_, FileDispositionInfo, &dispose,
                             sizeof(dispose));
  Closer::Get().Close(std::exchange(handle_, nullptr), tree_->pending_closes());
}

int64_t LocalAsUtcToUtc(int64_t local_seconds) {
  const auto t = static_cast<__time64_t>(local_seconds);
  std::tm tm;
  if (_gmtime64_s(&tm, &t) != 0) return local_seconds;
  tm.tm_isdst = -1;
  const __time64_t utc = _mktime64(&tm);
  return utc == -1 ? local_seconds : static_cast<int64_t>(utc);
}

}  // namespace fbme::internal
