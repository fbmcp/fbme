// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

/* fbme C API: a stable ABI over the C++ library.
 *
 * Every struct passed in starts with a `size` field. Set it to
 * sizeof(the struct) so newer versions of the library can add fields
 * without breaking older callers. Functions return an fbme_status code
 * (FBME_OK is 0).
 *
 *   fbme_context* ctx = NULL;
 *   fbme_context_create(NULL, &ctx);
 *   const char* archives[] = {"a.zip"};
 *   const char* exts[] = {".sys"};
 *   fbme_request req = {sizeof(req)};
 *   req.archives = archives; req.archive_count = 1;
 *   req.kind = FBME_KIND_ZIP; req.folder = "drivers/";
 *   req.extensions = exts; req.extension_count = 1;
 *   req.recursive = 1;
 *   fbme_manifest* m = NULL;
 *   fbme_extract(ctx, &req, &m);
 *   for (size_t i = 0; i < fbme_manifest_count(m); ++i) {
 *     fbme_file_record r = {sizeof(r)};
 *     fbme_manifest_get(m, i, &r);
 *   }
 *   fbme_manifest_free(m);
 *   fbme_context_destroy(ctx);
 *
 * For bytes instead of locations, set req.output = FBME_OUTPUT_CALLBACK
 * and req.callback (see fbme_chunk_fn). To write the files to disk, set
 * req.output = FBME_OUTPUT_FOLDER and req.output_dir.
 */

#ifndef FBME_INCLUDE_FBME_FBME_C_H_
#define FBME_INCLUDE_FBME_FBME_C_H_

#include <stddef.h>
#include <stdint.h>

#include "fbme/export.h"

/* The C API uses C naming (fbme_ prefix, FBME_ constants), not the Google
 * C++ names, so the C++ naming checks are off for it. */
/* NOLINTBEGIN(readability-identifier-naming, performance-enum-size) */

#ifdef __cplusplus
extern "C" {
#endif

/* Same values as fbme::StatusCode. */
enum {
  FBME_OK = 0,
  FBME_INVALID_ARGUMENT = 1,
  FBME_OUT_OF_MEMORY = 2,
  FBME_TRUNCATED = 3,
  FBME_BAD_SIGNATURE = 4,
  FBME_BAD_HUFFMAN_TABLE = 5,
  FBME_CRC_MISMATCH = 6,
  FBME_CAB_CHECKSUM_MISMATCH = 7,
  FBME_UNSUPPORTED = 8,
  FBME_ENCRYPTED = 9,
  FBME_PATH_REJECTED = 10,
  FBME_LIMIT_EXCEEDED = 11,
  FBME_MISSING_CABINET = 12,
  FBME_SKIPPED_KIND_MISMATCH = 13,
  FBME_NO_INNER_ARCHIVE = 14,
  FBME_DIRECTORY_MISMATCH = 15,
  FBME_CANCELLED = 16,
  FBME_BUSY = 17,
  FBME_IO = 18,
  FBME_CORRUPT_DATA = 19,
  FBME_ALREADY_EXISTS = 20,
  FBME_LICENSE_MISSING = 21,
  FBME_LICENSE_INVALID = 22,
  FBME_LICENSE_EXPIRED = 23
};

/* Same values as fbme::LicenseState. */
enum {
  FBME_LICENSE_STATE_VALID = 0,
  FBME_LICENSE_STATE_EXPIRING_SOON = 1,
  FBME_LICENSE_STATE_GRACE_PERIOD = 2,
  FBME_LICENSE_STATE_MISSING = 3,
  FBME_LICENSE_STATE_INVALID_FORMAT = 4,
  FBME_LICENSE_STATE_UNKNOWN_KEY = 5,
  FBME_LICENSE_STATE_INVALID_SIGNATURE = 6,
  FBME_LICENSE_STATE_WRONG_PRODUCT = 7,
  FBME_LICENSE_STATE_UNSUPPORTED_VERSION = 8,
  FBME_LICENSE_STATE_REVOKED = 9,
  FBME_LICENSE_STATE_CLOCK_SKEW = 10,
  FBME_LICENSE_STATE_NOT_YET_VALID = 11,
  FBME_LICENSE_STATE_EXPIRED = 12
};

enum {
  FBME_KIND_ZIP = 0,
  FBME_KIND_CAB = 1,
  FBME_KIND_ZIP_WITH_CAB = 2,
  FBME_KIND_CAB_WITH_ZIP = 3,
  FBME_KIND_CAB_WITH_CAB = 4
};

enum {
  FBME_OUTPUT_LOCATIONS = 0,
  FBME_OUTPUT_CALLBACK = 1,
  FBME_OUTPUT_FOLDER = 2
};

/* Same values as fbme::FolderLayout. */
enum {
  FBME_LAYOUT_PER_ARCHIVE = 0,
  FBME_LAYOUT_RELATIVE_TO_FOLDER = 1,
  FBME_LAYOUT_FLAT = 2
};

/* Same values as fbme::Overwrite. */
enum {
  FBME_OVERWRITE = 0,
  FBME_OVERWRITE_SKIP = 1,
  FBME_OVERWRITE_ERROR = 2,
  FBME_OVERWRITE_RENAME = 3
};

/* What a callback returns. Same values as fbme::CallbackAction. */
enum {
  FBME_CONTINUE = 0,
  FBME_SKIP_REST_OF_FILE = 1, /* Chunked delivery: stop this file. */
  FBME_STOP_ARCHIVE = 2,      /* No more files from this archive. */
  FBME_STOP_ALL = 3           /* End the whole request. */
};

/* Same values as fbme::InnerDetect. */
enum { FBME_INNER_BY_EXTENSION = 0, FBME_INNER_BY_MAGIC = 1 };
enum { FBME_INNER_ZIP_STREAM = 0, FBME_INNER_ZIP_MATERIALIZE = 1 };

/* Same values as fbme::IoMode. */
enum { FBME_IO_AUTO = 0, FBME_IO_READ = 1, FBME_IO_MAP = 2 };

enum { FBME_RECORD_FILE = 0, FBME_RECORD_ARCHIVE = 1 };

/* Same values as fbme::LocationKind. */
enum {
  FBME_LOCATION_NONE = 0,
  FBME_LOCATION_PHYSICAL_RAW = 1,
  FBME_LOCATION_PHYSICAL_COMPRESSED = 2,
  FBME_LOCATION_PHYSICAL_EXTENTS = 3,
  FBME_LOCATION_LOGICAL_IN_FOLDER = 4,
  FBME_LOCATION_NESTED = 5
};

typedef struct fbme_context fbme_context;
typedef struct fbme_manifest fbme_manifest;
typedef struct fbme_cancel_token fbme_cancel_token;
typedef struct fbme_file_record fbme_file_record;

/* Receives one piece of a file: `size` bytes at `offset` in the file. The
 * piece with `last` non-zero completes the file, and its CRC was checked
 * before it was handed over. `data` and `record` are valid only during the
 * call. Returns FBME_CONTINUE or another FBME_* action. Unless
 * callback_serial is set, it is called from several threads at once. */
typedef int (*fbme_chunk_fn)(void* user, const fbme_file_record* record,
                             const uint8_t* data, size_t size, uint64_t offset,
                             int last);

typedef struct fbme_context_options {
  uint32_t size;
  int32_t threads;             /* 0 = default. */
  int32_t max_open_archives;   /* 0 = default. */
  int32_t max_active_archives; /* 0 = default. */
  int32_t max_inner_archives;  /* 0 = default. */
  uint64_t memory_budget;      /* 0 = default. */
  int32_t max_cpu_percent;     /* 1-100; 0 = 100 (no limit). */
  /* When memory_budget is 0: share of RAM (1-100, 0 = 75) and its upper
   * bound (0 = 16 GB). */
  int32_t memory_budget_percent;
  uint64_t max_memory_budget;
  const char* license_path; /* Optional explicit license file path (UTF-8). */
  const char* license_text; /* Optional raw FBM1 token text (UTF-8). */
} fbme_context_options;

typedef struct fbme_license_info {
  uint32_t size;
  int32_t state;         /* FBME_LICENSE_STATE_*. */
  int32_t usable;        /* Non-zero when valid, expiring soon, or in grace. */
  int32_t in_grace;      /* Non-zero during grace period. */
  int32_t expiring_soon; /* Non-zero within warn_days of expiration. */
  int32_t status;        /* FBME_OK or FBME_LICENSE_*. */
  int32_t max_major;
  int64_t expires_at;    /* UTC epoch seconds; 0 = perpetual. */
  int64_t grace_ends_at; /* UTC epoch seconds; 0 = none/perpetual. */
  char customer[128];
  char license_id[64];
} fbme_license_info;

typedef struct fbme_request {
  uint32_t size;
  const char* const* archives; /* UTF-8 paths. */
  size_t archive_count;
  uint64_t hint_archive_count;
  uint64_t hint_total_bytes;
  uint64_t hint_expected_entries;
  int32_t kind;       /* FBME_KIND_*. */
  const char* folder; /* NULL or "" = root. */
  const char* const* extensions;
  size_t extension_count;
  const char* const* globs; /* On the file name. */
  size_t glob_count;
  const char* const* path_globs; /* On the path below the folder. */
  size_t path_glob_count;
  int32_t recursive;      /* Non-zero: include sub-folders. */
  int32_t case_sensitive; /* Non-zero: exact case. */
  int32_t output;         /* FBME_OUTPUT_*. */
  /* FBME_OUTPUT_CALLBACK. Zero values give the C++ defaults: parallel,
   * pieces, CRC checked. */
  fbme_chunk_fn callback;
  void* callback_user;
  int32_t callback_serial;     /* Non-zero: one thread, archive order. */
  int32_t callback_whole_file; /* Non-zero: one call per whole file. */
  uint64_t chunk_size;         /* 0 = 1 MB. */
  int32_t skip_crc_check;      /* Callback and folder output. */
  int32_t io_mode;             /* FBME_IO_*. */
  fbme_cancel_token* cancel;   /* NULL = not cancellable. */
  /* FBME_OUTPUT_FOLDER. Zero values give the C++ defaults: one folder per
   * archive, replace existing files, keep times and attributes. */
  const char* output_dir; /* UTF-8; created if needed. */
  int32_t folder_layout;  /* FBME_LAYOUT_*. */
  int32_t overwrite;      /* FBME_OVERWRITE*. */
  int32_t skip_timestamps;
  int32_t skip_attributes;
  int32_t durable; /* Non-zero: flush each file to the disk. */
  /* Nested kinds: FBME_INNER_BY_EXTENSION (default) or FBME_INNER_BY_MAGIC,
   * and the folder of the outer archive to look in (NULL = anywhere). */
  int32_t inner_detect;
  const char* inner_folder;
  /* CAB-with-ZIP: FBME_INNER_ZIP_STREAM (default) or
   * FBME_INNER_ZIP_MATERIALIZE. */
  int32_t inner_zip_mode;
  /* Instead of `kind` (NULL or "" = use kind): the name of the inputs'
   * format ("zip", "cab", or one added to the context), and of the inner
   * archives' format for nested requests (NULL or "" = not nested). */
  const char* format;
  const char* inner_format;
} fbme_request;

typedef struct fbme_byte_range {
  uint64_t offset;
  uint64_t length;
} fbme_byte_range;

/* Strings are UTF-8, NUL-terminated and valid until fbme_manifest_free. */
struct fbme_file_record {
  uint32_t size;
  int32_t type; /* FBME_RECORD_*. */
  const char* path;
  const char* folder;
  const char* name;
  const char* extension;
  const char* source_file;
  int32_t archive_kind; /* 0 unknown, 1 zip, 2 cab, 3 other (see format). */
  uint64_t uncompressed_size;
  uint64_t compressed_size;
  uint32_t crc32;
  int32_t method; /* fbme::Method value. */
  uint32_t raw_method;
  int64_t modified_time;
  int32_t modified_time_is_utc;
  uint32_t attributes;
  uint32_t unix_mode;
  int32_t is_encrypted;
  int32_t status; /* FBME_* status code. */
  int64_t status_detail;
  int32_t location_kind; /* FBME_LOCATION_*. */
  int32_t directly_readable;
  const fbme_byte_range* ranges;
  size_t range_count;
  const char* disk_path;   /* Folder output; "" if not written. */
  uint64_t logical_offset; /* FBME_LOCATION_LOGICAL_IN_FOLDER. */
  /* FBME_LOCATION_NESTED: the kind of `ranges` inside the inner archive. */
  int32_t inner_kind;
  /* Nested kinds: the inner archive the record comes from ("" / 0 when
   * none), and where its own bytes are in source_file. */
  const char* inner_archive;
  int32_t inner_archive_kind;   /* As archive_kind. */
  int32_t inner_archive_method; /* fbme::Method value. */
  uint64_t inner_archive_size;
  int32_t inner_archive_location_kind; /* FBME_LOCATION_*. */
  const fbme_byte_range* inner_archive_ranges;
  size_t inner_archive_range_count;
  uint64_t inner_archive_logical_offset;
  /* The name of the archive's format ("zip", "cab", ...; "" if unknown),
   * and of the inner archive's ("" when none). */
  const char* format;
  const char* inner_archive_format;
};

FBME_API const char* fbme_version(void);
FBME_API const char* fbme_status_name(int status);
FBME_API int fbme_attest(const uint8_t nonce[32], uint8_t out_mac[64]);

/* `options` may be NULL for defaults. */
FBME_API int fbme_context_create(const fbme_context_options* options,
                                 fbme_context** out);
FBME_API int fbme_context_license_info(const fbme_context* context,
                                       fbme_license_info* out);
FBME_API int fbme_verify_license(const char* token, fbme_license_info* out);
FBME_API void fbme_context_destroy(fbme_context* context);

/* A token that cancels a running request from any thread. One token can
 * serve several requests; it cannot be reset. */
FBME_API int fbme_cancel_token_create(fbme_cancel_token** out);
FBME_API void fbme_cancel_token_cancel(fbme_cancel_token* token);
FBME_API void fbme_cancel_token_destroy(fbme_cancel_token* token);

/* Runs a request. On FBME_OK, *out must be freed with fbme_manifest_free.
 * Problems with single archives or files are reported in the records; the
 * return value only reports invalid requests. */
FBME_API int fbme_extract(fbme_context* context, const fbme_request* request,
                          fbme_manifest** out);

FBME_API size_t fbme_manifest_count(const fbme_manifest* manifest);

/* Fills `out` (whose `size` field must be set). */
FBME_API int fbme_manifest_get(const fbme_manifest* manifest, size_t index,
                               fbme_file_record* out);

/* Index of the first file record with this path. */
FBME_API int fbme_manifest_find(const fbme_manifest* manifest, const char* path,
                                size_t* index);

FBME_API int fbme_manifest_write_json(const fbme_manifest* manifest,
                                      const char* path);
FBME_API int fbme_manifest_write_csv(const fbme_manifest* manifest,
                                     const char* path);

FBME_API void fbme_manifest_free(fbme_manifest* manifest);

#ifdef __cplusplus
} /* extern "C" */
#endif

/* NOLINTEND(readability-identifier-naming, performance-enum-size) */

#endif /* FBME_INCLUDE_FBME_FBME_C_H_ */
