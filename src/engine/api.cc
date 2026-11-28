// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Small public API pieces: inputs, Match builders and enum names.

#include "fbme/fbme.h"

namespace fbme {

ArchiveInput ArchiveInput::FromMemory(std::string_view name,
                                      std::span<const uint8_t> data) {
  ArchiveInput input(name);
  input.data = data;
  input.is_memory = true;
  return input;
}

Match Match::Ext(std::initializer_list<std::string_view> extensions) {
  Match m;
  for (std::string_view e : extensions) m.extensions_.emplace_back(e);
  return m;
}

Match Match::Ext(const std::vector<std::string>& extensions) {
  Match m;
  m.extensions_ = extensions;
  return m;
}

Match& Match::Glob(std::initializer_list<std::string_view> patterns) {
  for (std::string_view p : patterns) globs_.emplace_back(p);
  return *this;
}

Match& Match::Glob(const std::vector<std::string>& patterns) {
  globs_.insert(globs_.end(), patterns.begin(), patterns.end());
  return *this;
}

Match& Match::PathGlob(std::initializer_list<std::string_view> patterns) {
  for (std::string_view p : patterns) path_globs_.emplace_back(p);
  return *this;
}

Match& Match::PathGlob(const std::vector<std::string>& patterns) {
  path_globs_.insert(path_globs_.end(), patterns.begin(), patterns.end());
  return *this;
}

Match& Match::CaseSensitive(bool value) {
  case_sensitive_ = value;
  return *this;
}

std::string_view MethodName(Method method) {
  switch (method) {
    case Method::kStored:
      return "stored";
    case Method::kDeflate:
      return "deflate";
    case Method::kDeflate64:
      return "deflate64";
    case Method::kBzip2:
      return "bzip2";
    case Method::kLzma:
      return "lzma";
    case Method::kZstd:
      return "zstd";
    case Method::kXz:
      return "xz";
    case Method::kPpmd:
      return "ppmd";
    case Method::kAes:
      return "aes";
    case Method::kMszip:
      return "mszip";
    case Method::kLzx:
      return "lzx";
    case Method::kQuantum:
      return "quantum";
    case Method::kOther:
      break;
  }
  return "other";
}

std::string_view LocationKindName(LocationKind kind) {
  switch (kind) {
    case LocationKind::kNone:
      return "none";
    case LocationKind::kPhysicalRaw:
      return "physical_raw";
    case LocationKind::kPhysicalCompressed:
      return "physical_compressed";
    case LocationKind::kPhysicalExtents:
      return "physical_extents";
    case LocationKind::kLogicalInFolder:
      return "logical_in_folder";
    case LocationKind::kNested:
      return "nested";
  }
  return "none";
}

}  // namespace fbme
