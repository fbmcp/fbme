// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "fbme/fbme_c.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <new>
#include <string>

#include "src/license/license.h"
#include <vector>

#include "fbme/fbme.h"

struct fbme_context {
  explicit fbme_context(const fbme::ContextOptions& options) : ctx(options) {}
  fbme::Context ctx;
};

struct fbme_manifest {
  fbme::Manifest manifest;
};

struct fbme_cancel_token {
  fbme::CancelToken token;
};

// Ranges are handed to C as they are, so both layouts must match.
static_assert(sizeof(fbme_byte_range) == sizeof(fbme::ByteRange));
static_assert(offsetof(fbme_byte_range, offset) ==
              offsetof(fbme::ByteRange, offset));
static_assert(offsetof(fbme_byte_range, length) ==
              offsetof(fbme::ByteRange, length));

// Enum values are passed through by casting, so they must agree.
static_assert(FBME_LICENSE_EXPIRED ==
              static_cast<int>(fbme::StatusCode::kLicenseExpired));
static_assert(FBME_LICENSE_STATE_EXPIRED ==
              static_cast<int>(fbme::LicenseState::kExpired));
static_assert(FBME_LAYOUT_FLAT == static_cast<int>(fbme::FolderLayout::kFlat));
static_assert(FBME_LAYOUT_RELATIVE_TO_FOLDER ==
              static_cast<int>(fbme::FolderLayout::kRelativeToFolder));
static_assert(FBME_OVERWRITE == static_cast<int>(fbme::Overwrite::kOverwrite));
static_assert(FBME_OVERWRITE_SKIP == static_cast<int>(fbme::Overwrite::kSkip));
static_assert(FBME_OVERWRITE_ERROR ==
              static_cast<int>(fbme::Overwrite::kError));
static_assert(FBME_OVERWRITE_RENAME ==
              static_cast<int>(fbme::Overwrite::kRename));
static_assert(FBME_INNER_BY_MAGIC ==
              static_cast<int>(fbme::InnerDetect::kMagicAll));
static_assert(FBME_LOCATION_NESTED ==
              static_cast<int>(fbme::LocationKind::kNested));

namespace {

// Number of bytes of a caller struct we may read or write: the smaller of
// the caller's and our view of the struct.
template <typename T>
size_t UsableSize(const T* s) {
  return std::min<size_t>(s->size, sizeof(T));
}

std::vector<std::string> Strings(const char* const* items, size_t count) {
  std::vector<std::string> out;
  if (items == nullptr) return out;
  out.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    if (items[i] != nullptr) out.emplace_back(items[i]);
  }
  return out;
}

int Code(const fbme::Status& s) { return static_cast<int>(s.code()); }

void CopyCString(char* dst, size_t dst_size, std::string_view src) {
  if (dst_size == 0) return;
  const size_t n = std::min(src.size(), dst_size - 1);
  if (n > 0) std::memcpy(dst, src.data(), n);
  dst[n] = '\0';
}

void ToCLicenseInfo(const fbme::LicenseInfo& info, fbme_license_info& c) {
  c.state = static_cast<int32_t>(info.state);
  c.usable = info.usable ? 1 : 0;
  c.in_grace = info.in_grace ? 1 : 0;
  c.expiring_soon = info.expiring_soon ? 1 : 0;
  c.status = Code(info.status);
  c.max_major = info.max_major;
  c.expires_at = info.expires_at;
  c.grace_ends_at = info.grace_ends_at;
  CopyCString(c.customer, sizeof(c.customer), info.customer);
  CopyCString(c.license_id, sizeof(c.license_id), info.license_id);
}

// Fills a full-size C record from a C++ record.
void ToC(const fbme::FileRecord& r, fbme_file_record& c) {
  // Views from the manifest are NUL-terminated; empty ones may not point
  // anywhere, so give C callers a real empty string.
  auto cstr = [](std::string_view s) { return s.empty() ? "" : s.data(); };
  c.type = r.type == fbme::RecordType::kFile ? FBME_RECORD_FILE
                                             : FBME_RECORD_ARCHIVE;
  c.path = cstr(r.path);
  c.folder = cstr(r.folder);
  c.name = cstr(r.name);
  c.extension = cstr(r.extension);
  c.source_file = cstr(r.source_file);
  c.archive_kind = static_cast<int32_t>(r.archive_kind);
  c.uncompressed_size = r.uncompressed_size;
  c.compressed_size = r.compressed_size;
  c.crc32 = r.crc32;
  c.method = static_cast<int32_t>(r.method);
  c.raw_method = r.raw_method;
  c.modified_time = r.modified_time;
  c.modified_time_is_utc = r.modified_time_is_utc ? 1 : 0;
  c.attributes = r.attributes;
  c.unix_mode = r.unix_mode;
  c.is_encrypted = r.is_encrypted ? 1 : 0;
  c.status = Code(r.status);
  c.status_detail = r.status.detail();
  c.location_kind = static_cast<int32_t>(r.location.kind);
  c.directly_readable = r.location.directly_readable ? 1 : 0;
  c.ranges =
      r.location.ranges.empty()
          ? nullptr
          : reinterpret_cast<const fbme_byte_range*>(r.location.ranges.data());
  c.range_count = r.location.ranges.size();
  c.disk_path = cstr(r.disk_path);
  c.logical_offset = r.location.logical_offset;
  c.inner_kind = static_cast<int32_t>(r.location.inner_kind);
  c.format = cstr(r.format);
  c.inner_archive = "";
  c.inner_archive_format = "";
  if (r.inner != nullptr) {
    const fbme::InnerArchive& in = *r.inner;
    c.inner_archive = cstr(in.path);
    c.inner_archive_format = cstr(in.format);
    c.inner_archive_kind = static_cast<int32_t>(in.kind);
    c.inner_archive_method = static_cast<int32_t>(in.method);
    c.inner_archive_size = in.size;
    c.inner_archive_location_kind = static_cast<int32_t>(in.location.kind);
    c.inner_archive_ranges = in.location.ranges.empty()
                                 ? nullptr
                                 : reinterpret_cast<const fbme_byte_range*>(
                                       in.location.ranges.data());
    c.inner_archive_range_count = in.location.ranges.size();
    c.inner_archive_logical_offset = in.location.logical_offset;
  }
}

fbme::CallbackAction ToAction(int action) {
  switch (action) {
    case FBME_SKIP_REST_OF_FILE:
      return fbme::CallbackAction::kSkipRestOfFile;
    case FBME_STOP_ARCHIVE:
      return fbme::CallbackAction::kStopArchive;
    case FBME_STOP_ALL:
      return fbme::CallbackAction::kStopAll;
    default:
      return fbme::CallbackAction::kContinue;
  }
}

}  // namespace

extern "C" {

const char* fbme_version(void) {
  static const std::string kVersion(fbme::Version());
  return kVersion.c_str();
}

int fbme_attest(const uint8_t nonce[32], uint8_t out_mac[64]) {
  return fbme::license::Attest(fbme::Version(), nonce, out_mac)
             ? FBME_OK
             : FBME_INVALID_ARGUMENT;
}

const char* fbme_status_name(int status) {
  if (status < 0 ||
      status > static_cast<int>(fbme::StatusCode::kLicenseExpired)) {
    return "Unknown";
  }
  // StatusCodeName returns views of string literals, which are
  // NUL-terminated.
  return fbme::StatusCodeName(static_cast<fbme::StatusCode>(status)).data();
}

int fbme_context_create(const fbme_context_options* options,
                        fbme_context** out) {
  if (out == nullptr) return FBME_INVALID_ARGUMENT;
  fbme_context_options o = {};
  if (options != nullptr) {
    std::memcpy(&o, options, UsableSize(options));
  }
  fbme::ContextOptions cpp;
  cpp.threads = o.threads;
  cpp.max_open_archives = o.max_open_archives;
  cpp.max_active_archives = o.max_active_archives;
  cpp.max_inner_archives = o.max_inner_archives;
  cpp.memory_budget = o.memory_budget;
  cpp.max_cpu_percent = o.max_cpu_percent;
  cpp.memory_budget_percent = o.memory_budget_percent;
  cpp.max_memory_budget = o.max_memory_budget;
  if (o.license_path != nullptr) cpp.license_path = o.license_path;
  if (o.license_text != nullptr) cpp.license_text = o.license_text;
  *out = new (std::nothrow) fbme_context(cpp);
  return *out == nullptr ? FBME_OUT_OF_MEMORY : FBME_OK;
}

int fbme_context_license_info(const fbme_context* context,
                              fbme_license_info* out) {
  if (context == nullptr || out == nullptr) return FBME_INVALID_ARGUMENT;
  fbme_license_info c = {};
  c.size = out->size;
  ToCLicenseInfo(context->ctx.license_info(), c);
  std::memcpy(out, &c, UsableSize(out));
  return FBME_OK;
}

int fbme_verify_license(const char* token, fbme_license_info* out) {
  if (out == nullptr) return FBME_INVALID_ARGUMENT;
  fbme_license_info c = {};
  c.size = out->size;
  ToCLicenseInfo(fbme::VerifyLicense(token != nullptr ? std::string_view(token)
                                                      : std::string_view()),
                 c);
  std::memcpy(out, &c, UsableSize(out));
  return FBME_OK;
}

void fbme_context_destroy(fbme_context* context) { delete context; }

int fbme_cancel_token_create(fbme_cancel_token** out) {
  if (out == nullptr) return FBME_INVALID_ARGUMENT;
  *out = new (std::nothrow) fbme_cancel_token;
  return *out == nullptr ? FBME_OUT_OF_MEMORY : FBME_OK;
}

void fbme_cancel_token_cancel(fbme_cancel_token* token) {
  if (token != nullptr) token->token.Cancel();
}

void fbme_cancel_token_destroy(fbme_cancel_token* token) { delete token; }

int fbme_extract(fbme_context* context, const fbme_request* request,
                 fbme_manifest** out) {
  if (context == nullptr || request == nullptr || out == nullptr) {
    return FBME_INVALID_ARGUMENT;
  }
  fbme_request r = {};
  std::memcpy(&r, request, UsableSize(request));
  const bool callback = r.output == FBME_OUTPUT_CALLBACK;
  const bool folder = r.output == FBME_OUTPUT_FOLDER;
  const bool named = r.format != nullptr && r.format[0] != '\0';
  if ((!named && (r.kind < FBME_KIND_ZIP || r.kind > FBME_KIND_CAB_WITH_CAB)) ||
      (r.output != FBME_OUTPUT_LOCATIONS && !callback && !folder) ||
      (callback && r.callback == nullptr) ||
      (folder &&
       (r.output_dir == nullptr || r.output_dir[0] == '\0' ||
        r.folder_layout < FBME_LAYOUT_PER_ARCHIVE ||
        r.folder_layout > FBME_LAYOUT_FLAT || r.overwrite < FBME_OVERWRITE ||
        r.overwrite > FBME_OVERWRITE_RENAME)) ||
      r.inner_detect < FBME_INNER_BY_EXTENSION ||
      r.inner_detect > FBME_INNER_BY_MAGIC ||
      r.inner_zip_mode < FBME_INNER_ZIP_STREAM ||
      r.inner_zip_mode > FBME_INNER_ZIP_MATERIALIZE ||
      r.io_mode < FBME_IO_AUTO || r.io_mode > FBME_IO_MAP ||
      (r.archives == nullptr && r.archive_count != 0)) {
    return FBME_INVALID_ARGUMENT;
  }

  fbme::Request req;
  for (const std::string& a : Strings(r.archives, r.archive_count)) {
    req.archives.emplace_back(a);
  }
  req.hint.archive_count = r.hint_archive_count;
  req.hint.total_bytes = r.hint_total_bytes;
  req.hint.expected_entries = r.hint_expected_entries;
  req.kind = static_cast<fbme::ArchiveKind>(r.kind);
  if (r.format != nullptr) req.format = r.format;
  if (r.inner_format != nullptr) req.inner_format = r.inner_format;
  if (r.folder != nullptr) req.folder = r.folder;
  req.match = fbme::Match::Ext(Strings(r.extensions, r.extension_count))
                  .Glob(Strings(r.globs, r.glob_count))
                  .PathGlob(Strings(r.path_globs, r.path_glob_count))
                  .CaseSensitive(r.case_sensitive != 0);
  req.recursive = r.recursive != 0;
  req.io.mode = static_cast<fbme::IoMode>(r.io_mode);
  req.inner_detect = static_cast<fbme::InnerDetect>(r.inner_detect);
  if (r.inner_folder != nullptr) req.inner_folder = r.inner_folder;
  req.inner_zip_mode = static_cast<fbme::InnerZipMode>(r.inner_zip_mode);
  if (r.cancel != nullptr) req.cancel = r.cancel->token;
  if (callback) {
    fbme::CallbackOptions options;
    options.parallel = r.callback_serial == 0;
    options.whole_file = r.callback_whole_file != 0;
    if (r.chunk_size != 0) options.chunk_size = r.chunk_size;
    options.verify_crc = r.skip_crc_check == 0;
    const fbme_chunk_fn fn = r.callback;
    void* const user = r.callback_user;
    req.output = fbme::Output::Callback(
        [fn, user](const fbme::FileRecord& record, const fbme::Chunk& chunk) {
          fbme_file_record c = {};
          c.size = sizeof(c);
          ToC(record, c);
          return ToAction(fn(user, &c, chunk.data.data(), chunk.data.size(),
                             chunk.offset, chunk.last ? 1 : 0));
        },
        options);
  } else if (folder) {
    fbme::FolderOptions options;
    options.layout = static_cast<fbme::FolderLayout>(r.folder_layout);
    options.overwrite = static_cast<fbme::Overwrite>(r.overwrite);
    options.keep_timestamps = r.skip_timestamps == 0;
    options.keep_attributes = r.skip_attributes == 0;
    options.durable = r.durable != 0;
    options.verify_crc = r.skip_crc_check == 0;
    req.output = fbme::Output::ToFolder(r.output_dir, options);
  } else {
    req.output = fbme::Output::Locations();
  }

  auto* m = new (std::nothrow) fbme_manifest{fbme::Extract(context->ctx, req)};
  if (m == nullptr) return FBME_OUT_OF_MEMORY;
  if (!m->manifest.status().ok()) {
    const int code = Code(m->manifest.status());
    delete m;
    return code;
  }
  *out = m;
  return FBME_OK;
}

size_t fbme_manifest_count(const fbme_manifest* manifest) {
  return manifest == nullptr ? 0 : manifest->manifest.size();
}

int fbme_manifest_get(const fbme_manifest* manifest, size_t index,
                      fbme_file_record* out) {
  if (manifest == nullptr || out == nullptr ||
      index >= manifest->manifest.size()) {
    return FBME_INVALID_ARGUMENT;
  }
  fbme_file_record c = {};
  c.size = out->size;
  ToC(manifest->manifest[index], c);
  std::memcpy(out, &c, UsableSize(out));
  return FBME_OK;
}

int fbme_manifest_find(const fbme_manifest* manifest, const char* path,
                       size_t* index) {
  if (manifest == nullptr || path == nullptr || index == nullptr) {
    return FBME_INVALID_ARGUMENT;
  }
  const fbme::FileRecord* r = manifest->manifest.Find(path);
  if (r == nullptr) return FBME_INVALID_ARGUMENT;
  *index = static_cast<size_t>(r - manifest->manifest.records().data());
  return FBME_OK;
}

int fbme_manifest_write_json(const fbme_manifest* manifest, const char* path) {
  if (manifest == nullptr || path == nullptr) return FBME_INVALID_ARGUMENT;
  return Code(manifest->manifest.WriteJson(path));
}

int fbme_manifest_write_csv(const fbme_manifest* manifest, const char* path) {
  if (manifest == nullptr || path == nullptr) return FBME_INVALID_ARGUMENT;
  return Code(manifest->manifest.WriteCsv(path));
}

void fbme_manifest_free(fbme_manifest* manifest) { delete manifest; }

}  // extern "C"
