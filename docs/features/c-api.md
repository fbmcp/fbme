<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# The C API

`include/fbme/fbme_c.h` is a stable C ABI over the C++ API (`src/capi/fbme_c.cc`). It is what other languages load: fbmcp-w calls it from C# with P/Invoke (`fbmcp-w/src/Fbmcp.Native/Fbme/FbmeInterop.cs`).

```c
#include "fbme/fbme_c.h"

fbme_context* ctx = NULL;
fbme_context_create(NULL, &ctx);              /* NULL = default options */

const char* archives[] = {"setup.zip"};
const char* exts[] = {".sys"};
fbme_request req = {0};
req.size = sizeof(req);                       /* always set size first */
req.archives = archives;  req.archive_count = 1;
req.kind = FBME_KIND_ZIP;
req.folder = "drivers/x64";
req.extensions = exts;    req.extension_count = 1;
req.recursive = 1;
req.output = FBME_OUTPUT_LOCATIONS;

fbme_manifest* m = NULL;
if (fbme_extract(ctx, &req, &m) == FBME_OK) {
  for (size_t i = 0; i < fbme_manifest_count(m); ++i) {
    fbme_file_record r = {0};
    r.size = sizeof(r);
    fbme_manifest_get(m, i, &r);
    /* r.path, r.status, r.ranges[0].offset, r.ranges[0].length ... */
  }
  fbme_manifest_free(m);
}
fbme_context_destroy(ctx);
```

## Rules

- **Opaque handles:** `fbme_context`, `fbme_manifest`, `fbme_cancel_token`.
- **Every struct starts with a `size` field.** fbme copies only `min(caller size, its own size)` bytes (`UsableSize`). So a caller built against an older header keeps working when fields are added at the end, and the new fields read as zero.
- **Zero means default.** A zeroed `fbme_request` gives the C++ defaults: parallel callbacks, pieces of 1 MB, CRC checked, one folder per archive, replace existing files, keep times and attributes.
- **Status codes and enums have the C++ numbers.** `static_assert`s in `fbme_c.cc` keep them equal.
- **`fbme_extract` returns** `FBME_OK`, or an error code for an invalid request or a license problem (`FBME_LICENSE_MISSING`, `_INVALID`, `_EXPIRED`). Problems with single archives or files are in the records.
- **Strings in records** are UTF-8 and NUL-terminated, and stay valid until `fbme_manifest_free`. The Manifest stores every string with a NUL, so `fbme_manifest_get` hands out pointers without copying.
- **The header is valid C.** `tests/capi_smoke.c` compiles it as C.

## Output modes

```c
/* Callback: called from several threads at once unless callback_serial is set. */
static int on_piece(void* user, const fbme_file_record* r, const uint8_t* data,
                    size_t size, uint64_t offset, int last) {
  /* last != 0: the file is complete and its CRC matched. */
  return FBME_CONTINUE; /* or FBME_SKIP_REST_OF_FILE, FBME_STOP_ARCHIVE, FBME_STOP_ALL */
}
req.output = FBME_OUTPUT_CALLBACK;
req.callback = on_piece;
req.callback_user = state;
req.callback_whole_file = 0;  /* 0 = pieces of chunk_size (0 = 1 MB) */

/* Folder */
req.output = FBME_OUTPUT_FOLDER;
req.output_dir = "out";
req.folder_layout = FBME_LAYOUT_FLAT;
req.overwrite = FBME_OVERWRITE_RENAME;   /* then read r.disk_path */
```

Cancel from another thread with `fbme_cancel_token_create`, `req.cancel = token`, and `fbme_cancel_token_cancel(token)`.

## Other functions

| Function | Purpose |
|---|---|
| `fbme_version`, `fbme_status_name` | Version string; name of a status code. |
| `fbme_manifest_find` | Index of the first file record with a path. |
| `fbme_manifest_write_json`, `fbme_manifest_write_csv` | Export the Manifest. |
| `fbme_context_license_info`, `fbme_verify_license` | License state of a Context, or of any token. See [licensing.md](licensing.md). |

What each field means is the same as in C++: see [output-modes.md](output-modes.md), [matching.md](matching.md) and [context.md](context.md).

## C# binding

`bindings/csharp/Fbme` is the C# binding of this C API: P/Invoke declarations and safe wrappers (`FbmeContext`, `FbmeRequest`, `FbmeManifest`).
fbmcp-w and fbmcp-ai's fbme-mcp reference it as a project; it targets .NET 8 or later.

- It loads libfbme from the file in `FBME_LIBRARY`, else from `runtimes/<rid>/native/` next to the program, else with .NET's default search (`FbmeLibrary.cs`).
- The native library is not part of the project: a host builds it with CMake (`-DFBME_BUILD_SHARED=ON`) and copies it next to the program.
- The C structs are mirrored by hand. fbmcp-w's ABI tests compare their sizes and field offsets with the C headers.
