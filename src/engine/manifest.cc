// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>

#include "fbme/fbme.h"
#include "src/engine/archive_format.h"
#include "src/engine/manifest_builder.h"
#include "src/platform/file.h"

namespace fbme {

struct Manifest::Impl {
  std::vector<FileRecord> records;
  std::vector<internal::Arena> arenas;  // Own the strings and ranges.
  std::unordered_map<std::string_view, size_t> by_path;
  // [begin, end) of each input's records, keyed by source_file.
  std::unordered_map<std::string_view, std::pair<size_t, size_t>> by_archive;
  size_t archives_processed = 0;
  Status status;
};

Manifest::Manifest() : impl_(std::make_unique<Impl>()) {}
Manifest::Manifest(Manifest&&) noexcept = default;
Manifest& Manifest::operator=(Manifest&&) noexcept = default;
Manifest::~Manifest() = default;

std::span<const FileRecord> Manifest::records() const { return impl_->records; }

const Status& Manifest::status() const { return impl_->status; }

const FileRecord* Manifest::Find(std::string_view path) const {
  const auto it = impl_->by_path.find(path);
  return it == impl_->by_path.end() ? nullptr : &impl_->records[it->second];
}

std::span<const FileRecord> Manifest::ForArchive(
    std::string_view source_file) const {
  const auto it = impl_->by_archive.find(source_file);
  if (it == impl_->by_archive.end()) return {};
  return std::span<const FileRecord>(impl_->records)
      .subspan(it->second.first, it->second.second - it->second.first);
}

ManifestSummary Manifest::Summary() const {
  ManifestSummary s;
  s.archives_processed = impl_->archives_processed;
  for (const FileRecord& r : impl_->records) {
    if (r.type == RecordType::kArchive) {
      if (r.status.code() == StatusCode::kSkippedKindMismatch) {
        ++s.archives_skipped;
      } else {
        ++s.archives_failed;
      }
    } else if (r.status.ok()) {
      ++s.files_ok;
      s.bytes += r.uncompressed_size;
    } else {
      ++s.files_failed;
    }
  }
  return s;
}

Manifest ManifestBuilder::Build(std::vector<ArchiveResult>&& results) {
  Manifest m;
  Manifest::Impl& impl = *m.impl_;
  size_t total = 0;
  for (const ArchiveResult& r : results) {
    total += r.records.size();
    for (const ArchiveResult& i : r.inner) total += i.records.size();
  }
  impl.records.reserve(total);
  impl.arenas.reserve(results.size());
  auto take = [&](ArchiveResult& r) {
    impl.records.insert(impl.records.end(), r.records.begin(), r.records.end());
    if (r.arena.is_valid()) impl.arenas.push_back(std::move(r.arena));
  };
  for (ArchiveResult& r : results) {
    const size_t begin = impl.records.size();
    take(r);
    for (ArchiveResult& i : r.inner) take(i);
    if (r.processed) ++impl.archives_processed;
    if (impl.records.size() > begin) {
      // The same file may be listed twice; the first one wins.
      impl.by_archive.emplace(impl.records[begin].source_file,
                              std::make_pair(begin, impl.records.size()));
    }
  }
  impl.by_path.reserve(total);
  for (size_t i = 0; i < impl.records.size(); ++i) {
    if (impl.records[i].type == RecordType::kFile) {
      impl.by_path.emplace(impl.records[i].path, i);
    }
  }
  return m;
}

Manifest ManifestBuilder::Error(Status status) {
  Manifest m;
  m.impl_->status = status;
  return m;
}

namespace internal {

FileRecord ArchiveRecord(std::string_view source_file,
                         const ArchiveFormat* format, Status status) {
  FileRecord r;
  r.type = RecordType::kArchive;
  r.source_file = source_file;
  if (format != nullptr) {
    r.archive_kind = format->kind();
    r.format = format->name();
  }
  r.status = status;
  return r;
}

std::string_view StoreString(Arena& arena, std::string_view s) {
  auto* p = static_cast<char*>(arena.Allocate(s.size() + 1, 1));
  if (p == nullptr) return {};
  std::memcpy(p, s.data(), s.size());
  p[s.size()] = '\0';
  return {p, s.size()};
}

}  // namespace internal

// ---------------------------------------------------------------------------
// JSON and CSV.
// ---------------------------------------------------------------------------

namespace {

std::string_view DetectedKindName(DetectedKind kind) {
  switch (kind) {
    case DetectedKind::kZip:
      return "zip";
    case DetectedKind::kCab:
      return "cab";
    case DetectedKind::kOther:
      return "other";
    case DetectedKind::kUnknown:
      break;
  }
  return "unknown";
}

void AppendJsonString(std::string& out, std::string_view s) {
  out.push_back('"');
  for (char ch : s) {
    const auto c = static_cast<unsigned char>(ch);
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out.push_back(ch);
        }
    }
  }
  out.push_back('"');
}

void AppendJsonRanges(std::string& out, std::span<const ByteRange> ranges) {
  out.push_back('[');
  for (size_t i = 0; i < ranges.size(); ++i) {
    if (i != 0) out.push_back(',');
    out += "[" + std::to_string(ranges[i].offset) + "," +
           std::to_string(ranges[i].length) + "]";
  }
  out.push_back(']');
}

void AppendCsvField(std::string& out, std::string_view s) {
  if (s.find_first_of(",\"\r\n") == std::string_view::npos) {
    out.append(s);
    return;
  }
  out.push_back('"');
  for (char c : s) {
    if (c == '"') out.push_back('"');
    out.push_back(c);
  }
  out.push_back('"');
}

}  // namespace

std::string Manifest::ToJson() const {
  std::string out = "{\"manifest_version\":1,\"records\":[";
  bool first = true;
  for (const FileRecord& r : impl_->records) {
    if (!first) out.push_back(',');
    first = false;
    out += "\n{\"type\":";
    out += r.type == RecordType::kFile ? "\"file\"" : "\"archive\"";
    out += ",\"path\":";
    AppendJsonString(out, r.path);
    out += ",\"folder\":";
    AppendJsonString(out, r.folder);
    out += ",\"name\":";
    AppendJsonString(out, r.name);
    out += ",\"extension\":";
    AppendJsonString(out, r.extension);
    out += ",\"source_file\":";
    AppendJsonString(out, r.source_file);
    out += ",\"archive_kind\":";
    AppendJsonString(out, DetectedKindName(r.archive_kind));
    out += ",\"format\":";
    AppendJsonString(out, r.format);
    out += ",\"uncompressed_size\":" + std::to_string(r.uncompressed_size);
    out += ",\"compressed_size\":" + std::to_string(r.compressed_size);
    out += ",\"crc32\":" + std::to_string(r.crc32);
    out += ",\"method\":";
    AppendJsonString(out, MethodName(r.method));
    out += ",\"raw_method\":" + std::to_string(r.raw_method);
    out += ",\"modified_time\":" + std::to_string(r.modified_time);
    out += ",\"modified_time_is_utc\":";
    out += r.modified_time_is_utc ? "true" : "false";
    out += ",\"attributes\":" + std::to_string(r.attributes);
    out += ",\"unix_mode\":" + std::to_string(r.unix_mode);
    out += ",\"is_encrypted\":";
    out += r.is_encrypted ? "true" : "false";
    out += ",\"status\":";
    AppendJsonString(out, StatusCodeName(r.status.code()));
    out += ",\"status_detail\":" + std::to_string(r.status.detail());
    out += ",\"disk_path\":";
    AppendJsonString(out, r.disk_path);
    out += ",\"location\":{\"kind\":";
    AppendJsonString(out, LocationKindName(r.location.kind));
    out += ",\"directly_readable\":";
    out += r.location.directly_readable ? "true" : "false";
    out += ",\"logical_offset\":" + std::to_string(r.location.logical_offset);
    out += ",\"inner_kind\":";
    AppendJsonString(out, LocationKindName(r.location.inner_kind));
    out += ",\"ranges\":";
    AppendJsonRanges(out, r.location.ranges);
    out += "},\"inner_archive\":";
    if (r.inner == nullptr) {
      out += "null";
    } else {
      const InnerArchive& in = *r.inner;
      out += "{\"path\":";
      AppendJsonString(out, in.path);
      out += ",\"kind\":";
      AppendJsonString(out, DetectedKindName(in.kind));
      out += ",\"format\":";
      AppendJsonString(out, in.format);
      out += ",\"method\":";
      AppendJsonString(out, MethodName(in.method));
      out += ",\"raw_method\":" + std::to_string(in.raw_method);
      out += ",\"size\":" + std::to_string(in.size);
      out += ",\"crc32\":" + std::to_string(in.crc32);
      out += ",\"location\":{\"kind\":";
      AppendJsonString(out, LocationKindName(in.location.kind));
      out +=
          ",\"logical_offset\":" + std::to_string(in.location.logical_offset);
      out += ",\"ranges\":";
      AppendJsonRanges(out, in.location.ranges);
      out += "}}";
    }
    out += "}";
  }
  out += "\n]}\n";
  return out;
}

std::string Manifest::ToCsv() const {
  std::string out =
      "type,path,folder,name,extension,source_file,archive_kind,"
      "uncompressed_size,compressed_size,crc32,method,modified_time,"
      "is_encrypted,status,location_kind,directly_readable,offset,length,"
      "disk_path,logical_offset,inner_kind,inner_archive,format,"
      "inner_archive_format\n";
  for (const FileRecord& r : impl_->records) {
    out += r.type == RecordType::kFile ? "file," : "archive,";
    AppendCsvField(out, r.path);
    out.push_back(',');
    AppendCsvField(out, r.folder);
    out.push_back(',');
    AppendCsvField(out, r.name);
    out.push_back(',');
    AppendCsvField(out, r.extension);
    out.push_back(',');
    AppendCsvField(out, r.source_file);
    out.push_back(',');
    out += DetectedKindName(r.archive_kind);
    out += "," + std::to_string(r.uncompressed_size) + "," +
           std::to_string(r.compressed_size) + "," + std::to_string(r.crc32) +
           ",";
    out += MethodName(r.method);
    out += "," + std::to_string(r.modified_time) + ",";
    out += r.is_encrypted ? "true," : "false,";
    out += StatusCodeName(r.status.code());
    out.push_back(',');
    out += LocationKindName(r.location.kind);
    out += r.location.directly_readable ? ",true," : ",false,";
    // A single range fits in the columns; several ranges are joined by
    // ';' so the row stays one line.
    std::string offsets;
    std::string lengths;
    for (size_t i = 0; i < r.location.ranges.size(); ++i) {
      if (i != 0) offsets += ';', lengths += ';';
      offsets += std::to_string(r.location.ranges[i].offset);
      lengths += std::to_string(r.location.ranges[i].length);
    }
    out += offsets;
    out.push_back(',');
    out += lengths;
    out.push_back(',');
    AppendCsvField(out, r.disk_path);
    out += "," + std::to_string(r.location.logical_offset) + ",";
    out += LocationKindName(r.location.inner_kind);
    out.push_back(',');
    if (r.inner != nullptr) AppendCsvField(out, r.inner->path);
    out.push_back(',');
    AppendCsvField(out, r.format);
    out.push_back(',');
    if (r.inner != nullptr) AppendCsvField(out, r.inner->format);
    out.push_back('\n');
  }
  return out;
}

Status Manifest::WriteJson(std::string_view utf8_path) const {
  return internal::WriteWholeFile(utf8_path, ToJson());
}

Status Manifest::WriteCsv(std::string_view utf8_path) const {
  return internal::WriteWholeFile(utf8_path, ToCsv());
}

}  // namespace fbme
