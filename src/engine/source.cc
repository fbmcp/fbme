// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/engine/source.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <system_error>

#include "src/platform/guarded.h"

namespace fbme::internal {

namespace {

std::string AbsolutePath(const std::string& path) {
  std::error_code error;
  const std::filesystem::path p = std::filesystem::absolute(
      std::filesystem::path(std::u8string(path.begin(), path.end())), error);
  if (error) return path;
  const std::u8string u8 = p.lexically_normal().generic_u8string();
  return std::string(u8.begin(), u8.end());
}

bool ShouldMap(const File& file, const IoOptions& io) {
  if (file.size() == 0 || !file.is_local()) return false;
  switch (io.mode) {
    case IoMode::kRead:
      return false;
    case IoMode::kMap:
      return true;
    case IoMode::kAuto:
      break;
  }
  return file.size() >= io.map_threshold;
}

}  // namespace

Result<Source> Source::Open(const ArchiveInput& input, const IoOptions& io) {
  Source source;
  if (input.is_memory) {
    source.memory_ = input.data;
    source.has_view_ = true;
    source.size_ = input.data.size();
    source.name_ = input.path;
    return source;
  }
  Result<File> file = File::Open(input.path);
  if (!file.ok()) return file.status();
  source.size_ = file->size();
  source.file_ = std::move(file).value();
  source.name_ = AbsolutePath(input.path);
  if (ShouldMap(source.file_, io)) {
    // A failed mapping is not an error: plain reads still work.
    Result<MappedFile> map = MappedFile::Map(source.file_);
    if (map.ok() && map->size() == source.size_) {
      source.map_ = std::move(map).value();
      source.map_.Advise(MappedFile::Access::kRandom);
      source.memory_ = {source.map_.data(), source.map_.size()};
#if !defined(_WIN32)
      source.has_view_ = true;
#endif
    }
  }
  return source;
}

Source Source::Slice(const Source& parent, uint64_t offset, uint64_t length) {
  Source s;
  s.parent_ = &parent;
  s.base_ = offset;
  s.size_ = length;
  s.name_ = parent.name_;
  return s;
}

Source Source::Window(std::string name, std::span<const uint8_t> bytes,
                      uint64_t start, uint64_t size) {
  Source s;
  s.memory_ = bytes;
  s.window_ = start;
  s.is_window_ = true;
  s.has_view_ = true;
  s.size_ = size;
  s.name_ = std::move(name);
  return s;
}

Status Source::Read(uint64_t offset, std::span<uint8_t> buffer) const {
  if (offset > size_ || buffer.size() > size_ - offset) {
    return Status(StatusCode::kTruncated);
  }
  if (parent_ != nullptr) return parent_->Read(base_ + offset, buffer);
  if (buffer.empty()) return Status::Ok();
  if (is_window_) {
    if (offset < window_ || offset - window_ > memory_.size() ||
        buffer.size() > memory_.size() - (offset - window_)) {
      return Status(StatusCode::kTruncated);
    }
    std::memcpy(buffer.data(), memory_.data() + (offset - window_),
                buffer.size());
    return Status::Ok();
  }
  if (!memory_.empty()) {
    if (is_mapped()) {
      if (!GuardedCopy(buffer.data(), memory_.data() + offset, buffer.size())) {
        return Status(StatusCode::kIo);
      }
    } else {
      std::memcpy(buffer.data(), memory_.data() + offset, buffer.size());
    }
    return Status::Ok();
  }
  return file_.ReadExactAt(offset, buffer);
}

std::span<const uint8_t> Source::View(uint64_t offset, uint64_t length) const {
  if (parent_ != nullptr) {
    if (offset > size_ || length > size_ - offset) return {};
    return parent_->View(base_ + offset, length);
  }
  if (!has_view_ || offset > size_ || length > size_ - offset) return {};
  if (offset < window_ || offset - window_ > memory_.size() ||
      length > memory_.size() - (offset - window_)) {
    return {};
  }
  return memory_.subspan(static_cast<size_t>(offset - window_),
                         static_cast<size_t>(length));
}

void Source::Prefetch(uint64_t offset, uint64_t length) const {
  if (parent_ != nullptr) {
    if (offset < size_) {
      parent_->Prefetch(base_ + offset, std::min(length, size_ - offset));
    }
    return;
  }
  if (is_mapped() && offset < size_) {
    map_.Prefetch(offset,
                  static_cast<size_t>(std::min(length, size_ - offset)));
  }
}

}  // namespace fbme::internal
