// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// fbme: fast bare metal extractor for ZIP and CAB archives.
//
// Public C++ API. A client creates one Context and sends Requests to it. A
// request names the archives, which kind of archive to process, a folder
// inside the archives and a pattern for the files in that folder. fbme
// reads only the archive directories, keeps only matching files, and
// returns a Manifest with one record per file.
//
//   fbme::Context ctx;
//   fbme::Request req{
//       .archives = {"a.zip", "b.zip"},
//       .kind = fbme::ArchiveKind::kZip,
//       .folder = "drivers/x64/",
//       .match = fbme::Match::Ext({".sys", ".inf"}),
//       .output = fbme::Output::Locations(),
//   };
//   fbme::Manifest manifest = fbme::Extract(ctx, req);
//
// Instead of locations, Output::Callback() hands each file's bytes to a
// function, which can stop the request early, and Output::ToFolder()
// writes the files to disk.

#ifndef FBME_INCLUDE_FBME_FBME_H_
#define FBME_INCLUDE_FBME_FBME_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "fbme/export.h"
#include "fbme/status.h"

namespace fbme {

inline constexpr int kVersionMajor = 4;
inline constexpr int kVersionMinor = 0;
inline constexpr int kVersionPatch = 0;

// The library version as "major.minor.patch".
FBME_API std::string_view Version();

// ---------------------------------------------------------------------------
// Request
// ---------------------------------------------------------------------------

// Which archives a request processes, and where matching happens.
enum class ArchiveKind : uint8_t {
  kZip,         // ZIP inputs; match files directly in each ZIP.
  kCab,         // CAB inputs; match files directly in each CAB.
  kZipWithCab,  // ZIP inputs; match files inside the CABs found in the ZIP.
  kCabWithZip,  // CAB inputs; match files inside the ZIPs found in the CAB.
  kCabWithCab,  // CAB inputs; match files inside the CABs found in the CAB.
};

// What an input turned out to be, from its magic bytes. kOther: a format
// added to the Context; FileRecord::format names it.
enum class DetectedKind : uint8_t { kUnknown, kZip, kCab, kOther };

// How inner archives are found for the nested kinds (kZipWithCab,
// kCabWithZip, kCabWithCab).
enum class InnerDetect : uint8_t {
  kExtensionThenMagic,  // Only "*.cab" / "*.zip" names, confirmed by magic.
  kMagicAll,            // Peek at every entry's first bytes.
};

// kCabWithZip: how an inner ZIP that is compressed in its CAB is read.
enum class InnerZipMode : uint8_t {
  // Read it front to back while its CAB folder is decoded, entry by entry
  // (local headers), and check the result against its central directory
  // at the end. The inner ZIP is never held in memory whole. Falls back to
  // kMaterialize when the local headers cannot be trusted.
  kStream,
  // Decode the whole inner ZIP into memory first, then read it like any
  // ZIP (strict: the central directory decides everything).
  kMaterialize,
};

// One input archive: a file path, or bytes the client already holds.
struct FBME_API ArchiveInput {
  ArchiveInput(const char* utf8_path) : path(utf8_path) {}             // NOLINT
  ArchiveInput(std::string_view utf8_path) : path(utf8_path) {}        // NOLINT
  ArchiveInput(std::string utf8_path) : path(std::move(utf8_path)) {}  // NOLINT

  // `data` must stay valid until Extract() returns. `name` is reported as
  // the record's source_file.
  static ArchiveInput FromMemory(std::string_view name,
                                 std::span<const uint8_t> data);

  std::string path;
  std::span<const uint8_t> data;  // Non-empty for memory inputs.
  bool is_memory = false;
};

// Which files inside the folder are wanted. A file must match every part
// that is set. An empty Match accepts every file.
class FBME_API Match {
 public:
  Match() = default;

  // Files whose name ends in one of `extensions` (".sys" or "sys").
  static Match Ext(std::initializer_list<std::string_view> extensions);
  static Match Ext(const std::vector<std::string>& extensions);

  // Every file (same as Match()).
  static Match Any() { return Match(); }

  // Adds glob patterns on the file name: '*', '?', '[abc]', '[a-z]', '[!a]'.
  // The name must match one of them.
  Match& Glob(std::initializer_list<std::string_view> patterns);
  Match& Glob(const std::vector<std::string>& patterns);

  // Adds glob patterns on the path relative to the request folder, where
  // '*' stops at '/' and '**' crosses folders ("x64/**/net*.sys").
  Match& PathGlob(std::initializer_list<std::string_view> patterns);
  Match& PathGlob(const std::vector<std::string>& patterns);

  // Folder, extensions and globs ignore ASCII case unless this is set.
  Match& CaseSensitive(bool value = true);

  const std::vector<std::string>& extensions() const { return extensions_; }
  const std::vector<std::string>& globs() const { return globs_; }
  const std::vector<std::string>& path_globs() const { return path_globs_; }
  bool case_sensitive() const { return case_sensitive_; }

 private:
  std::vector<std::string> extensions_;
  std::vector<std::string> globs_;
  std::vector<std::string> path_globs_;
  bool case_sensitive_ = false;
};

struct FileRecord;

// Bytes handed to a callback. Valid only during the call.
using ByteView = std::span<const uint8_t>;

// What a callback wants next.
enum class CallbackAction : uint8_t {
  kContinue,
  kSkipRestOfFile,  // Chunked delivery: stop decoding this file.
  kStopArchive,     // No more files from this archive.
  kStopAll,         // End the whole request.
};

// One piece of a file. With whole-file delivery there is exactly one.
struct Chunk {
  ByteView data;
  uint64_t offset = 0;  // Position of data[0] in the file.
  // The file is complete. Its CRC was checked (unless verify_crc is off)
  // before this chunk was handed over, so a file is good only once a chunk
  // with `last` arrives. CAB files have no CRC; their data blocks'
  // checksums (when the CAB has them) were checked instead.
  bool last = false;
};

struct CallbackOptions {
  // Several threads call back at once (different files). False: one
  // thread, in archive order, then entry order.
  bool parallel = true;
  // False (default): pieces of about `chunk_size` bytes, so a file of any
  // size needs little memory. True: one call per file with all of its
  // bytes, for files up to `Limits::max_whole_file` only.
  bool whole_file = false;
  size_t chunk_size = size_t{1} << 20;
  bool verify_crc = true;
};

// The callback every Output::Callback() is turned into.
using ChunkCallback =
    std::function<CallbackAction(const FileRecord&, const Chunk&)>;

// Where Output::ToFolder() puts each file, below the output folder.
enum class FolderLayout : uint8_t {
  // <archive name>/<path below the request folder>. The archive name is the
  // input's file name without its extension; inputs with the same name get
  // "name (1)", "name (2)"... so different archives never collide.
  kPerArchive,
  // <path below the request folder>, for all archives together.
  kRelativeToFolder,
  // <file name> only. Files with the same name become "name (1).ext"...
  kFlat,
};

// What happens when an output path is already taken. Paths are compared
// ignoring ASCII case, as on the default macOS and Windows file systems.
//
// A file that is not written gets status kAlreadyExists with detail:
//   0  a file or folder with that name is already on disk;
//   1  an earlier file of the same request has the same output path;
//   2  a file (on disk, or earlier in the request) is in the way of a
//      folder this file needs.
// Within one request the first file (input order, then entry order) wins,
// so the result does not depend on thread timing.
enum class Overwrite : uint8_t {
  kOverwrite,  // Replace files on disk (never folders).
  kSkip,       // Keep what is on disk; the new file is not written.
  kError,      // Like kSkip, and the request stops (other files: kCancelled).
  kRename,     // Write the new file as "name (1).ext", "name (2).ext"...
};

struct FolderOptions {
  FolderLayout layout = FolderLayout::kPerArchive;
  Overwrite overwrite = Overwrite::kOverwrite;
  // Set each file's modification time from the archive.
  bool keep_timestamps = true;
  // Set permission bits (Unix creators) or the read-only, hidden and system
  // attributes (Windows). Setuid, setgid and sticky bits are never set.
  bool keep_attributes = true;
  // Flush each file to the disk before it is reported done. Slow.
  bool durable = false;
  bool verify_crc = true;
};

// What to produce for each matched file.
class FBME_API Output {
 public:
  enum class Kind : uint8_t { kLocations, kCallback, kFolder };

  // Decode nothing: report where each file's bytes are.
  static Output Locations() { return Output(Kind::kLocations); }

  // Decode each file and write it below `utf8_dir`, which is created if
  // needed. FileRecord::disk_path tells where each file landed. A file is
  // complete and verified when its status is Ok; a file that fails while
  // being written is deleted again.
  static Output ToFolder(std::string utf8_dir, FolderOptions options = {}) {
    Output out(Kind::kFolder);
    out.dir_ = std::move(utf8_dir);
    out.folder_options_ = options;
    return out;
  }

  // Decode each file and call `fn` with its bytes. `fn` takes
  // (const FileRecord&, ByteView) or (const FileRecord&, const Chunk&); it
  // gets pieces unless `options.whole_file` is set. It returns a
  // CallbackAction or void (void means always continue). With `parallel` it
  // must be thread-safe. It must not throw.
  template <typename Fn>
  static Output Callback(Fn fn, CallbackOptions options = {});

  Kind kind() const { return kind_; }
  const ChunkCallback& callback() const { return callback_; }
  const CallbackOptions& callback_options() const { return options_; }
  const std::string& dir() const { return dir_; }
  const FolderOptions& folder_options() const { return folder_options_; }

 private:
  explicit Output(Kind kind) : kind_(kind) {}
  Kind kind_;
  ChunkCallback callback_;
  CallbackOptions options_;
  std::string dir_;
  FolderOptions folder_options_;
};

// Stops a running request from another thread. Copies share one flag:
// keep a copy, put one in Request::cancel, and call Cancel() at any time.
// Files not yet delivered get status kCancelled.
class CancelToken {
 public:
  CancelToken() : flag_(std::make_shared<std::atomic<bool>>(false)) {}
  void Cancel() const { flag_->store(true, std::memory_order_relaxed); }
  bool cancelled() const { return flag_->load(std::memory_order_relaxed); }

 private:
  std::shared_ptr<std::atomic<bool>> flag_;
};

// How archive files are read (docs/performance/io.md).
enum class IoMode : uint8_t {
  kAuto,  // Plain reads; memory-map big archives on local disks.
  kRead,  // Always plain reads.
  kMap,   // Memory-map every archive on a local disk.
};

struct IoOptions {
  IoMode mode = IoMode::kAuto;
  // kAuto maps archives of at least this size.
  uint64_t map_threshold = uint64_t{16} << 20;
  // Reads of nearby ranges are merged when the gap is at most this.
  uint64_t coalesce_gap = uint64_t{64} << 10;
};

// What the client knows about the workload. Used to size memory once; a
// wrong hint never affects correctness.
struct WorkloadHint {
  uint64_t archive_count = 0;
  uint64_t total_bytes = 0;
  uint64_t largest_archive = 0;
  uint64_t expected_entries = 0;
  int concurrency = 0;
};

// Safety limits, checked against real data.
struct Limits {
  uint64_t max_entries = 10'000'000;  // Per archive.
  uint32_t max_name_length = 4096;    // Bytes.
  // Sum of the uncompressed sizes of the files decoded by one request.
  uint64_t max_total_output = uint64_t{1} << 40;
  // Largest uncompressed/compressed ratio for files of 1 MB or more;
  // 0 turns the check off.
  uint32_t max_ratio = 1000;
  // Largest file delivered whole (CallbackOptions::whole_file). 0 means the
  // memory budget divided by the thread count.
  uint64_t max_whole_file = 0;
  // Nested kinds: largest inner archive that is decoded into memory (one
  // stored in one piece is read in place, whatever its size). 0 means the
  // memory budget divided by max_inner_archives, and at least 64 MB.
  uint64_t max_inner_archive = 0;
};

struct Request {
  std::vector<ArchiveInput> archives;
  WorkloadHint hint;
  // Used when `format` is empty.
  ArchiveKind kind = ArchiveKind::kZip;
  // Instead of `kind`: the name of the inputs' format ("zip", "cab", or one
  // added to the Context). With `inner_format` also set, files are matched
  // inside the inner archives of that format found in each input, as with
  // the nested kinds; any pair of formats works. An unknown name makes the
  // Manifest carry kInvalidArgument.
  std::string format;
  std::string inner_format;
  // Folder inside the (inner) archive. "" is the root. '/' and '\' are
  // the same; a trailing separator is optional.
  std::string folder;
  Match match;
  // Include files in sub-folders of `folder`.
  bool recursive = true;
  Output output = Output::Locations();
  // Nested kinds: how inner archives are found, and the folder of the
  // outer archive they must be in ("" means anywhere, sub-folders too).
  InnerDetect inner_detect = InnerDetect::kExtensionThenMagic;
  std::string inner_folder;
  InnerZipMode inner_zip_mode = InnerZipMode::kStream;
  Limits limits;
  IoOptions io;
  CancelToken cancel;
};

// ---------------------------------------------------------------------------
// Manifest
// ---------------------------------------------------------------------------

enum class Method : uint8_t {
  kStored,
  kDeflate,
  kDeflate64,
  kBzip2,
  kLzma,
  kZstd,
  kXz,
  kPpmd,
  kAes,  // WinZip AES; the real method is hidden by encryption.
  kMszip,
  kLzx,
  kQuantum,
  kOther,
};

FBME_API std::string_view MethodName(Method method);

// How directly a file's bytes can be reached.
enum class LocationKind : uint8_t {
  kNone,                // No location (archive records, errors).
  kPhysicalRaw,         // One range in source_file holds the file as is.
  kPhysicalCompressed,  // One range holds the file compressed with `method`.
  kPhysicalExtents,     // Several ranges, concatenated, hold the file as is.
  kLogicalInFolder,     // At an offset inside a decoded CAB folder.
  kNested,              // Inside an inner archive.
};

FBME_API std::string_view LocationKindName(LocationKind kind);

struct ByteRange {
  uint64_t offset = 0;
  uint64_t length = 0;
};

struct Location {
  LocationKind kind = LocationKind::kNone;
  // Ranges in the record's source_file (the outermost archive).
  //   kPhysicalRaw / kPhysicalCompressed: one range, the file's data.
  //   kPhysicalExtents: the file's bytes in pieces; concatenate them.
  //   kLogicalInFolder: the payloads of a CAB folder's data blocks, one
  //     range per block (32 KB of output each, the last one less), from
  //     the folder's first block to the block where the file ends. Decode
  //     them in order with the record's method; the file is the
  //     uncompressed_size bytes at logical_offset of the result.
  //   kNested: the file inside an inner archive that is compressed in
  //     source_file. `ranges` and `logical_offset` then count from the
  //     start of the decoded inner archive (FileRecord::inner), and
  //     `inner_kind` says which of the kinds above they are.
  // An inner archive stored in one piece needs no kNested: its offsets are
  // folded into source_file, and the record has a plain kind.
  std::span<const ByteRange> ranges;
  // kLogicalInFolder: where the file starts in the decoded folder.
  uint64_t logical_offset = 0;
  LocationKind inner_kind = LocationKind::kNone;  // kNested only.
  // True if the client can read the bytes without decoding anything.
  bool directly_readable = false;
};

// Nested kinds: the inner archive a record comes from.
struct InnerArchive {
  std::string_view path;  // Inside source_file.
  DetectedKind kind = DetectedKind::kUnknown;
  std::string_view format;  // Its format's name: "zip", "cab", ...
  // How the inner archive is stored in source_file.
  Method method = Method::kStored;
  uint16_t raw_method = 0;
  uint64_t size = 0;   // Decoded size.
  uint32_t crc32 = 0;  // 0 inside a CAB.
  Location location;   // Where its bytes are in source_file.
};

enum class RecordType : uint8_t {
  kFile,     // A matched file.
  kArchive,  // An input that was skipped or failed as a whole.
};

// One file (or one skipped/failed archive). All strings are UTF-8, use '/'
// as separator, are NUL-terminated, and live as long as the Manifest.
struct FileRecord {
  RecordType type = RecordType::kFile;
  std::string_view path;       // Full path inside the archive.
  std::string_view folder;     // Folder part, with a trailing '/'.
  std::string_view name;       // File name.
  std::string_view extension;  // From the last '.', e.g. ".sys"; may be "".
  std::string_view source_file;
  // The kind of the archive that holds the file: for the nested kinds, the
  // inner archive.
  DetectedKind archive_kind = DetectedKind::kUnknown;
  // The name of that archive's format: "zip", "cab", or one added to the
  // Context. Empty when it is unknown.
  std::string_view format;
  uint64_t uncompressed_size = 0;
  uint64_t compressed_size = 0;  // 0 for CAB: files share a folder stream.
  uint32_t crc32 = 0;            // 0 for CAB, which has no file CRCs.
  Method method = Method::kStored;
  // The format's own method number: ZIP's method, or CAB's typeCompress
  // (for LZX, bits 8-12 hold the window size as a power of two).
  uint16_t raw_method = 0;
  int64_t modified_time = 0;          // Seconds since 1970-01-01.
  bool modified_time_is_utc = false;  // DOS times have no time zone.
  uint32_t attributes = 0;            // DOS/Windows attribute bits.
  uint32_t unix_mode = 0;             // st_mode bits when the creator was Unix.
  bool is_encrypted = false;
  Location location;
  Status status;
  // Folder output: the absolute path of the written file, with '/'
  // separators. Empty when the file was not written, except for
  // kAlreadyExists with detail 0, where it names what is already on disk.
  std::string_view disk_path;
  // Nested kinds: the inner archive this record is about (also set on
  // archive records of inner archives that failed). Null otherwise.
  const InnerArchive* inner = nullptr;
};

struct ManifestSummary {
  size_t files_ok = 0;
  size_t files_failed = 0;
  size_t archives_processed = 0;
  size_t archives_skipped = 0;
  size_t archives_failed = 0;
  uint64_t bytes = 0;  // Uncompressed bytes of the ok files.
};

class FBME_API Manifest {
 public:
  Manifest();
  Manifest(Manifest&&) noexcept;
  Manifest& operator=(Manifest&&) noexcept;
  Manifest(const Manifest&) = delete;
  Manifest& operator=(const Manifest&) = delete;
  ~Manifest();

  // Records in archive order, then entry order.
  std::span<const FileRecord> records() const;
  size_t size() const { return records().size(); }
  const FileRecord& operator[](size_t i) const { return records()[i]; }
  auto begin() const { return records().begin(); }
  auto end() const { return records().end(); }

  // The first file record with this path, or nullptr.
  const FileRecord* Find(std::string_view path) const;

  // The records (files and archive records) of one input.
  std::span<const FileRecord> ForArchive(std::string_view source_file) const;

  ManifestSummary Summary() const;

  // A request-level error (for example an invalid request). Per-file and
  // per-archive problems are reported in the records instead.
  const Status& status() const;

  Status WriteJson(std::string_view utf8_path) const;
  Status WriteCsv(std::string_view utf8_path) const;
  std::string ToJson() const;
  std::string ToCsv() const;

  struct Impl;

 private:
  friend class ManifestBuilder;
  std::unique_ptr<Impl> impl_;
};

// ---------------------------------------------------------------------------
// Licensing
// ---------------------------------------------------------------------------

enum class LicenseState : uint8_t {
  kValid = 0,
  kExpiringSoon = 1,
  kGracePeriod = 2,
  kMissing = 3,
  kInvalidFormat = 4,
  kUnknownKey = 5,
  kInvalidSignature = 6,
  kWrongProduct = 7,
  kUnsupportedVersion = 8,
  kRevoked = 9,
  kClockSkew = 10,
  kNotYetValid = 11,
  kExpired = 12,
};

struct LicenseInfo {
  LicenseState state = LicenseState::kMissing;
  bool usable = false;
  bool in_grace = false;
  bool expiring_soon = false;
  int64_t expires_at = 0;     // UTC epoch seconds; 0 = perpetual.
  int64_t grace_ends_at = 0;  // UTC epoch seconds; 0 = none/perpetual.
  int max_major = 0;
  std::string customer;
  std::string license_id;
  Status status;
};

FBME_API LicenseInfo VerifyLicense(std::string_view token);

// ---------------------------------------------------------------------------
// Context
// ---------------------------------------------------------------------------

struct ContextOptions {
  // 0 means "default". Values above the hard maximums are clamped.
  int threads = 0;              // Default: performance cores, at most 8.
  int max_open_archives = 0;    // Default 8, at most 16.
  int max_active_archives = 0;  // Default 4, at most 8.
  int max_inner_archives = 0;   // Default 4, at most 8.
  uint64_t memory_budget = 0;   // Default: see the two below.
  // When memory_budget is 0: the share of RAM to use, 1-100 (larger values
  // are clamped), and its upper bound. 0 means 75 and 16 GB.
  int memory_budget_percent = 0;
  uint64_t max_memory_budget = 0;
  // Share of all logical cores this Context may keep busy, 1-100. 0 means
  // 100; larger values are clamped to 100. It caps fbme's own threads only,
  // not other programs. Below 100 it lowers the thread count and paces the
  // threads.
  int max_cpu_percent = 100;
  WorkloadHint hint;
  // Optional explicit license file path or raw FBM1 token text. When both are
  // empty, fbme checks FBME_LICENSE, FBME_LICENSE_FILE, and standard paths.
  std::string license_path;
  std::string license_text;
};

// The shared engine: thread pool, caps and scratch memory. Create one and
// reuse it for every request. Thread-safe.
class FBME_API Context {
 public:
  struct Effective {
    int threads = 0;
    int max_open_archives = 0;
    int max_active_archives = 0;
    int max_inner_archives = 0;
    uint64_t memory_budget = 0;
    int max_cpu_percent = 100;
    double busy_cores = 0;  // Average busy threads allowed; 0: no limit.
    bool clamped = false;   // A requested value was lowered.
  };

  explicit Context(const ContextOptions& options = {});
  Context(const Context&) = delete;
  Context& operator=(const Context&) = delete;
  ~Context();

  // The limits actually in use.
  const Effective& effective() const;
  LicenseInfo license_info() const;
  Status license_status() const;

  struct Impl;
  Impl& impl() { return *impl_; }

 private:
  std::unique_ptr<Impl> impl_;
};

// Runs one request and returns its Manifest. Never throws.
FBME_API Manifest Extract(Context& context, const Request& request);

// ---------------------------------------------------------------------------
// Implementation details.
// ---------------------------------------------------------------------------

namespace internal {

template <typename Fn, typename... Args>
CallbackAction InvokeCallback(Fn& fn, const Args&... args) {
  using R = std::invoke_result_t<Fn&, const Args&...>;
  if constexpr (std::is_void_v<R>) {
    fn(args...);
    return CallbackAction::kContinue;
  } else {
    static_assert(std::is_convertible_v<R, CallbackAction>,
                  "The callback must return CallbackAction or void");
    return fn(args...);
  }
}

}  // namespace internal

template <typename Fn>
Output Output::Callback(Fn fn, CallbackOptions options) {
  Output out(Kind::kCallback);
  out.options_ = options;
  out.callback_ = [fn = std::move(fn)](const FileRecord& record,
                                       const Chunk& chunk) mutable {
    if constexpr (std::is_invocable_v<Fn&, const FileRecord&, const Chunk&>) {
      return internal::InvokeCallback(fn, record, chunk);
    } else {
      static_assert(std::is_invocable_v<Fn&, const FileRecord&, ByteView>,
                    "The callback takes (const FileRecord&, ByteView) or "
                    "(const FileRecord&, const Chunk&)");
      return internal::InvokeCallback(fn, record, chunk.data);
    }
  };
  return out;
}

}  // namespace fbme

#endif  // FBME_INCLUDE_FBME_FBME_H_
