// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/engine/folder_output.h"

#include <string_view>
#include <unordered_set>

#include "src/engine/out_path.h"

namespace fbme::internal {

namespace {

using Claim = FolderState::Claim;

// kRename gives up after this many numbered names.
constexpr int kMaxRenames = 9999;

// Files of at least this size get their disk space reserved up front.
constexpr uint64_t kPreallocateMin = uint64_t{8} << 20;

// The path of the folder that holds `rel` ("" for the root), with '/'.
std::string_view ParentOf(std::string_view rel) {
  const size_t slash = rel.rfind('/');
  return slash == std::string_view::npos ? std::string_view()
                                         : rel.substr(0, slash + 1);
}

std::string_view LeafOf(std::string_view rel) {
  return rel.substr(ParentOf(rel).size());
}

void SetDiskPath(FolderState& folder, ArchiveResult& archive, FileRecord& r,
                 std::string_view rel) {
  std::string full = folder.tree.root();
  full.push_back('/');
  full.append(rel);
  r.disk_path = StoreString(archive.arena, full);
  if (r.disk_path.empty()) r.status = Status(StatusCode::kOutOfMemory);
}

// The path below the root, as a view into disk_path (so NUL-terminated).
std::string_view RelOf(const FolderState& folder, const FileRecord& r) {
  return r.disk_path.substr(folder.tree.root().size() + 1);
}

// True if a folder on the way to `key` (a folded path) is claimed by a
// file.
bool ParentBlocked(const FolderState& folder, std::string_view key) {
  for (size_t p = key.find('/'); p != std::string_view::npos;
       p = key.find('/', p + 1)) {
    const auto it = folder.claims.find(std::string(key.substr(0, p)));
    if (it != folder.claims.end() && it->second == Claim::kFile) return true;
  }
  return false;
}

}  // namespace

void NameArchiveDirs(FolderState& folder,
                     std::span<const ArchiveInput> inputs) {
  std::unordered_set<std::string> taken;
  folder.archive_dirs.clear();
  folder.archive_dirs.reserve(inputs.size());
  for (const ArchiveInput& input : inputs) {
    const std::string base = ArchiveFolderName(input.path, kWindowsPathRules);
    std::string name = base;
    for (int n = 1; !taken.insert(PathKey(name)).second; ++n) {
      name = NumberedName(base, n);
    }
    folder.archive_dirs.push_back(std::move(name));
  }
}

namespace {

// Gives `r` its output path below `prefix` (kPerArchive) and claims it and
// its folders. Folders claimed for the first time are added to `new_dirs`,
// parents first. Needs folder.mutex.
void ClaimOutputPath(FolderState& folder, const Matcher& matcher,
                     ArchiveResult& archive, FileRecord& r,
                     std::string_view prefix,
                     std::vector<std::string>& new_dirs) {
  const FolderOptions& options = folder.options;
  const bool rename_duplicates = options.layout == FolderLayout::kFlat ||
                                 options.overwrite == Overwrite::kRename;
  thread_local std::string clean;
  const std::string_view source =
      options.layout == FolderLayout::kFlat
          ? r.name
          : PathBelowFolder(r.path, matcher.folder());
  if (!CleanOutputPath(source, kWindowsPathRules, clean)) {
    r.status = Status(StatusCode::kPathRejected);
    return;
  }
  std::string rel;
  if (options.layout == FolderLayout::kPerArchive) {
    rel = prefix;
    rel.push_back('/');
  }
  rel += clean;

  std::string key = PathKey(rel);
  if (ParentBlocked(folder, key)) {
    r.status = Status(StatusCode::kAlreadyExists, 2);
    return;
  }
  if (folder.claims.contains(key)) {
    if (!rename_duplicates) {
      r.status = Status(StatusCode::kAlreadyExists, 1);
      return;
    }
    const std::string parent(ParentOf(rel));
    const std::string leaf(LeafOf(rel));
    int n = 1;
    for (; n <= kMaxRenames; ++n) {
      rel = parent + NumberedName(leaf, n);
      key = PathKey(rel);
      if (!folder.claims.contains(key)) break;
    }
    if (n > kMaxRenames) {
      r.status = Status(StatusCode::kAlreadyExists, 1);
      return;
    }
  }

  // Claim the folders on the way (new ones are created by the caller),
  // then the file.
  for (size_t p = key.find('/'); p != std::string::npos;
       p = key.find('/', p + 1)) {
    if (folder.claims.emplace(key.substr(0, p), Claim::kDir).second) {
      new_dirs.push_back(rel.substr(0, p));
    }
  }
  folder.claims.emplace(std::move(key), Claim::kFile);
  SetDiskPath(folder, archive, r, rel);
}

// Creates `new_dirs` (parents come first, so one mkdir each is enough),
// remembering the ones that failed. Needs folder.mutex.
void MakeDirs(FolderState& folder, const std::vector<std::string>& new_dirs) {
  for (const std::string& dir : new_dirs) {
    Status s = folder.tree.MakeDir(dir);
    // Something that is not a folder is in the way on disk.
    if (s.code() == StatusCode::kAlreadyExists) {
      s = Status(StatusCode::kAlreadyExists, 2);
    }
    if (!s.ok()) folder.failed_dirs.emplace(PathKey(dir), s);
  }
}

// A planned file whose folder could not be created fails. Needs
// folder.mutex.
void CheckFailedDirs(const FolderState& folder, FileRecord& r) {
  if (r.disk_path.empty() || !r.status.ok()) return;
  const std::string key = PathKey(RelOf(folder, r));
  for (size_t p = key.find('/'); p != std::string::npos;
       p = key.find('/', p + 1)) {
    const auto it = folder.failed_dirs.find(key.substr(0, p));
    if (it != folder.failed_dirs.end()) {
      r.status = it->second;
      r.disk_path = {};
      return;
    }
  }
}

}  // namespace

void PlanOutputPaths(FolderState& folder, const Matcher& matcher,
                     std::span<ArchiveResult> results,
                     std::span<const std::string> prefixes) {
  std::vector<std::string> new_dirs;
  std::lock_guard<std::mutex> lock(folder.mutex);
  for (size_t k = 0; k < results.size(); ++k) {
    for (FileRecord& r : results[k].records) {
      if (r.type != RecordType::kFile || !r.status.ok()) continue;
      ClaimOutputPath(folder, matcher, results[k], r, prefixes[k], new_dirs);
    }
  }
  MakeDirs(folder, new_dirs);
  if (folder.failed_dirs.empty()) return;
  for (ArchiveResult& archive : results) {
    for (FileRecord& r : archive.records) CheckFailedDirs(folder, r);
  }
}

void PlanOutputPath(FolderState& folder, const Matcher& matcher,
                    ArchiveResult& archive, FileRecord& r,
                    std::string_view prefix) {
  std::vector<std::string> new_dirs;
  std::lock_guard<std::mutex> lock(folder.mutex);
  ClaimOutputPath(folder, matcher, archive, r, prefix, new_dirs);
  MakeDirs(folder, new_dirs);
  if (!folder.failed_dirs.empty()) CheckFailedDirs(folder, r);
}

void RemoveOutput(FolderState& folder, FileRecord& r) {
  if (r.disk_path.empty()) return;
  folder.tree.Remove(RelOf(folder, r));
  r.disk_path = {};
}

Status FolderWriter::Open() {
  const Overwrite policy = folder_.options.overwrite;
  const OutFile::Mode mode = policy == Overwrite::kOverwrite
                                 ? OutFile::Mode::kReplace
                                 : OutFile::Mode::kCreateNew;
  Result<OutFile> file =
      OutFile::Create(folder_.tree, RelOf(folder_, record_), mode);
  std::string leaf;
  int next = 1;
  while (!file.ok() && file.status() == Status(StatusCode::kAlreadyExists, 0) &&
         policy == Overwrite::kRename) {
    // Taken on disk (not by this request: that was settled when planning).
    if (!ClaimRenamed(leaf, next)) break;
    file = OutFile::Create(folder_.tree, RelOf(folder_, record_), mode);
  }
  if (!file.ok()) {
    const Status s = file.status();
    if (s == Status(StatusCode::kAlreadyExists, 0)) {
      if (policy == Overwrite::kError) {
        state_.stop_all.store(true, std::memory_order_relaxed);
      }
    } else {
      record_.disk_path = {};
    }
    return s;
  }
  file_ = std::move(file).value();
  if (record_.uncompressed_size >= kPreallocateMin) {
    file_.Preallocate(record_.uncompressed_size);
  }
  return Status::Ok();
}

bool FolderWriter::ClaimRenamed(std::string& leaf, int& next) {
  std::lock_guard<std::mutex> lock(folder_.mutex);
  const std::string_view rel = RelOf(folder_, record_);
  const std::string parent(ParentOf(rel));
  // Number the planned name, not the previous attempt ("a (1) (2).sys").
  if (leaf.empty()) leaf = LeafOf(rel);
  for (; next <= kMaxRenames; ++next) {
    const std::string candidate = parent + NumberedName(leaf, next);
    std::string key = PathKey(candidate);
    if (folder_.claims.contains(key)) continue;
    folder_.claims.emplace(std::move(key), Claim::kFile);
    SetDiskPath(folder_, archive_, record_, candidate);
    ++next;
    return record_.status.ok();
  }
  return false;
}

CallbackAction FolderWriter::Consume(const FileRecord& /*record*/,
                                     const Chunk& chunk) {
  const Status s = file_.Write(chunk.data);
  if (!s.ok()) {
    error = s;
    return CallbackAction::kSkipRestOfFile;
  }
  return CallbackAction::kContinue;
}

Status FolderWriter::End(Status status) {
  if (!file_.is_open()) return status;
  if (!status.ok()) {
    file_.Abort();
    record_.disk_path = {};
    return status;
  }
  const FolderOptions& o = folder_.options;
  OutFile::Finish finish;
  finish.set_time = o.keep_timestamps && record_.modified_time != 0;
  finish.modified_time = record_.modified_time_is_utc
                             ? record_.modified_time
                             : LocalAsUtcToUtc(record_.modified_time);
  finish.set_unix_mode = o.keep_attributes && (record_.unix_mode & 0777) != 0;
  finish.unix_mode = record_.unix_mode;
  finish.set_attributes = o.keep_attributes;
  finish.attributes = record_.attributes;
  finish.durable = o.durable;
  const Status closed = file_.Close(finish);
  if (!closed.ok()) record_.disk_path = {};
  return closed;
}

}  // namespace fbme::internal
