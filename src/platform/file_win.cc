// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include <windows.h>

#include <algorithm>
#include <string>
#include <utility>

#include "src/platform/file.h"
#include "src/platform/win_path.h"

namespace fbme::internal {

bool Utf8ToWidePath(std::string_view utf8, std::wstring& wide) {
  if (utf8.empty()) return false;
  const int length =
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                          static_cast<int>(utf8.size()), nullptr, 0);
  if (length <= 0) return false;
  std::wstring converted(static_cast<size_t>(length), L'\0');
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                      static_cast<int>(utf8.size()), converted.data(), length);
  std::replace(converted.begin(), converted.end(), L'/', L'\\');

  const bool has_prefix = converted.rfind(L"\\\\?\\", 0) == 0;
  const bool is_drive_absolute =
      converted.size() >= 3 && converted[1] == L':' && converted[2] == L'\\';
  const bool is_unc = converted.rfind(L"\\\\", 0) == 0 && !has_prefix;
  if (has_prefix) {
    wide = std::move(converted);
  } else if (is_drive_absolute) {
    wide = L"\\\\?\\" + converted;
  } else if (is_unc) {
    wide = L"\\\\?\\UNC\\" + converted.substr(2);
  } else {
    wide = std::move(converted);  // Relative: let Windows resolve it.
  }
  return true;
}

namespace {

bool IsLocalVolume(HANDLE handle, const std::wstring& path) {
  // Succeeds only for files opened over a network redirector (SMB, NFS...).
  FILE_REMOTE_PROTOCOL_INFO remote;
  if (GetFileInformationByHandleEx(handle, FileRemoteProtocolInfo, &remote,
                                   sizeof(remote))) {
    return false;
  }
  wchar_t volume[MAX_PATH + 1];
  if (!GetVolumePathNameW(path.c_str(), volume, MAX_PATH + 1)) return false;
  const UINT type = GetDriveTypeW(volume);
  return type == DRIVE_FIXED || type == DRIVE_RAMDISK;
}

}  // namespace

Result<File> File::Open(std::string_view utf8_path) {
  std::wstring path;
  if (!Utf8ToWidePath(utf8_path, path)) {
    return Status(StatusCode::kInvalidArgument);
  }
  HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return Status(StatusCode::kIo, static_cast<int64_t>(GetLastError()));
  }
  LARGE_INTEGER size;
  if (!GetFileSizeEx(handle, &size)) {
    const DWORD error = GetLastError();
    CloseHandle(handle);
    return Status(StatusCode::kIo, static_cast<int64_t>(error));
  }
  File file;
  file.handle_ = handle;
  file.size_ = static_cast<uint64_t>(size.QuadPart);
  file.is_local_ = IsLocalVolume(handle, path);
  return file;
}

File::File(File&& other) noexcept { *this = std::move(other); }

File& File::operator=(File&& other) noexcept {
  if (this != &other) {
    if (handle_ != nullptr) CloseHandle(handle_);
    handle_ = std::exchange(other.handle_, nullptr);
    size_ = std::exchange(other.size_, 0);
    is_local_ = other.is_local_;
  }
  return *this;
}

File::~File() {
  if (handle_ != nullptr) CloseHandle(handle_);
}

bool File::is_open() const { return handle_ != nullptr; }

Result<size_t> File::ReadAt(uint64_t offset, std::span<uint8_t> buffer) const {
  size_t done = 0;
  while (done < buffer.size()) {
    // ReadFile takes a 32-bit length; read big buffers in 1 GB pieces.
    const DWORD want =
        static_cast<DWORD>(std::min<size_t>(buffer.size() - done, 1u << 30));
    const uint64_t at = offset + done;
    OVERLAPPED overlapped = {};
    overlapped.Offset = static_cast<DWORD>(at);
    overlapped.OffsetHigh = static_cast<DWORD>(at >> 32);
    DWORD got = 0;
    if (!ReadFile(handle_, buffer.data() + done, want, &got, &overlapped)) {
      const DWORD error = GetLastError();
      if (error == ERROR_HANDLE_EOF) break;
      return Status(StatusCode::kIo, static_cast<int64_t>(error));
    }
    if (got == 0) break;  // End of file.
    done += got;
  }
  return done;
}

Status File::ReadExactAt(uint64_t offset, std::span<uint8_t> buffer) const {
  Result<size_t> n = ReadAt(offset, buffer);
  if (!n.ok()) return n.status();
  return *n == buffer.size() ? Status::Ok() : Status(StatusCode::kTruncated);
}

Status WriteWholeFile(std::string_view utf8_path, std::string_view data) {
  std::wstring path;
  if (!Utf8ToWidePath(utf8_path, path)) {
    return Status(StatusCode::kInvalidArgument);
  }
  HANDLE handle = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return Status(StatusCode::kIo, static_cast<int64_t>(GetLastError()));
  }
  size_t done = 0;
  while (done < data.size()) {
    const DWORD want =
        static_cast<DWORD>(std::min<size_t>(data.size() - done, 1u << 30));
    DWORD wrote = 0;
    if (!WriteFile(handle, data.data() + done, want, &wrote, nullptr)) {
      const DWORD error = GetLastError();
      CloseHandle(handle);
      return Status(StatusCode::kIo, static_cast<int64_t>(error));
    }
    done += wrote;
  }
  CloseHandle(handle);
  return Status::Ok();
}

Result<MappedFile> MappedFile::Map(const File& file) {
  MappedFile mapped;
  if (file.size() == 0) return mapped;
  HANDLE mapping = CreateFileMappingW(file.native_handle(), nullptr,
                                      PAGE_READONLY, 0, 0, nullptr);
  if (mapping == nullptr) {
    return Status(StatusCode::kIo, static_cast<int64_t>(GetLastError()));
  }
  void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
  if (view == nullptr) {
    const DWORD error = GetLastError();
    CloseHandle(mapping);
    return Status(StatusCode::kIo, static_cast<int64_t>(error));
  }
  mapped.mapping_ = mapping;
  mapped.data_ = static_cast<const uint8_t*>(view);
  mapped.size_ = static_cast<size_t>(file.size());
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
    mapping_ = std::exchange(other.mapping_, nullptr);
  }
  return *this;
}

MappedFile::~MappedFile() { Unmap(); }

void MappedFile::Unmap() {
  if (data_ != nullptr) UnmapViewOfFile(data_);
  if (mapping_ != nullptr) CloseHandle(mapping_);
  data_ = nullptr;
  size_ = 0;
  mapping_ = nullptr;
}

void MappedFile::Advise(Access /*access*/) const {
  // Windows has no madvise equivalent for file views; Prefetch() is the
  // useful hint there.
}

void MappedFile::Prefetch(uint64_t offset, size_t length) const {
  if (data_ == nullptr || offset >= size_) return;
  WIN32_MEMORY_RANGE_ENTRY range;
  range.VirtualAddress = const_cast<uint8_t*>(data_) + offset;
  range.NumberOfBytes = std::min(length, size_ - static_cast<size_t>(offset));
  PrefetchVirtualMemory(GetCurrentProcess(), 1, &range, 0);
}

}  // namespace fbme::internal
