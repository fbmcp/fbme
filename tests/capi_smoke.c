/* Copyright (c) 2026 Ioannis Brant-Ioannidis
 * SPDX-License-Identifier: MIT */

/* Compiled as C to prove fbme_c.h is valid C. Called from capi_test.cc. */
#include <string.h>

#include "fbme/fbme_c.h"

/* Returns the number of matched files with status OK, or -1 on error. */
int fbme_test_c_smoke(const char* zip_path, const char* folder,
                      const char* extension) {
  fbme_context* ctx = NULL;
  fbme_manifest* manifest = NULL;
  const char* archives[1];
  const char* extensions[1];
  fbme_request req;
  size_t i;
  int ok = 0;

  fbme_license_info lic;
  if (fbme_context_create(NULL, &ctx) != FBME_OK) return -1;
  memset(&lic, 0, sizeof(lic));
  lic.size = sizeof(lic);
  if (fbme_context_license_info(ctx, &lic) != FBME_OK || !lic.usable) {
    fbme_context_destroy(ctx);
    return -1;
  }
  archives[0] = zip_path;
  extensions[0] = extension;
  memset(&req, 0, sizeof(req));
  req.size = sizeof(req);
  req.archives = archives;
  req.archive_count = 1;
  req.kind = FBME_KIND_ZIP;
  req.folder = folder;
  req.extensions = extensions;
  req.extension_count = 1;
  req.recursive = 1;
  req.output = FBME_OUTPUT_LOCATIONS;
  if (fbme_extract(ctx, &req, &manifest) != FBME_OK) {
    fbme_context_destroy(ctx);
    return -1;
  }
  for (i = 0; i < fbme_manifest_count(manifest); ++i) {
    fbme_file_record r;
    memset(&r, 0, sizeof(r));
    r.size = sizeof(r);
    if (fbme_manifest_get(manifest, i, &r) != FBME_OK) continue;
    if (r.type == FBME_RECORD_FILE && r.status == FBME_OK &&
        r.range_count == 1 && r.path[0] != '\0') {
      ++ok;
    }
  }
  fbme_manifest_free(manifest);
  fbme_context_destroy(ctx);
  return ok;
}

struct CallbackTotals {
  size_t files;
  size_t bytes;
};

static int CountBytes(void* user, const fbme_file_record* record,
                      const uint8_t* data, size_t size, uint64_t offset,
                      int last) {
  struct CallbackTotals* totals = (struct CallbackTotals*)user;
  (void)record;
  (void)data;
  (void)offset;
  totals->bytes += size;
  if (last) ++totals->files;
  return FBME_CONTINUE;
}

/* Decodes every matching file in pieces, on one thread. Returns the number
 * of complete files and stores their total size in *bytes. */
int fbme_test_c_callback(const char* zip_path, const char* extension,
                         size_t* bytes) {
  fbme_context* ctx = NULL;
  fbme_manifest* manifest = NULL;
  const char* archives[1];
  const char* extensions[1];
  struct CallbackTotals totals = {0, 0};
  fbme_request req;

  fbme_license_info lic;
  if (fbme_context_create(NULL, &ctx) != FBME_OK) return -1;
  memset(&lic, 0, sizeof(lic));
  lic.size = sizeof(lic);
  if (fbme_context_license_info(ctx, &lic) != FBME_OK || !lic.usable) {
    fbme_context_destroy(ctx);
    return -1;
  }
  archives[0] = zip_path;
  extensions[0] = extension;
  memset(&req, 0, sizeof(req));
  req.size = sizeof(req);
  req.archives = archives;
  req.archive_count = 1;
  req.kind = FBME_KIND_ZIP;
  req.extensions = extensions;
  req.extension_count = 1;
  req.recursive = 1;
  req.output = FBME_OUTPUT_CALLBACK;
  req.callback = CountBytes;
  req.callback_user = &totals;
  req.callback_serial = 1;
  /* Pieces are the default (callback_whole_file = 0). */
  req.chunk_size = 100;
  if (fbme_extract(ctx, &req, &manifest) != FBME_OK) {
    fbme_context_destroy(ctx);
    return -1;
  }
  fbme_manifest_free(manifest);
  fbme_context_destroy(ctx);
  *bytes = totals.bytes;
  return (int)totals.files;
}
