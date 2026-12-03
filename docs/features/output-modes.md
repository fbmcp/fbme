<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Output modes: locations, callback, folder

Every request picks one output mode with `Request::output`. All three return a Manifest with one record per matching file.

| Mode | fbme does | You get |
|---|---|---|
| `Output::Locations()` (default) | Reads only the directories. Decodes nothing. | Where each file's bytes are ([archive-formats.md](archive-formats.md#locations)). The fastest mode. |
| `Output::Callback(fn, options)` | Decodes each file and checks its CRC. | `fn` is called with the bytes, whole or in pieces. |
| `Output::ToFolder(dir, options)` | Decodes, checks and writes each file. | Files on disk; each record's `disk_path` says where. |

## Callback

```cpp
req.output = fbme::Output::Callback(
    [](const fbme::FileRecord& f, const fbme::Chunk& piece) {
      parser.Feed(f.path, piece.data);  // piece.offset: where it starts
      if (piece.last && parser.Found(f.path)) {
        return fbme::CallbackAction::kStopAll;  // got what we need
      }
      return fbme::CallbackAction::kContinue;
    },
    {.chunk_size = 256 << 10});
```

- The callback takes `(const FileRecord&, ByteView)` or `(const FileRecord&, const Chunk&)`. It returns a `CallbackAction`, or `void` for "always continue". It must not throw.
- The bytes are valid only during the call. Stored files from a memory input or a memory map come as a zero-copy view of the archive.

| `CallbackOptions` | Default | Meaning |
|---|---|---|
| `parallel` | `true` | Several threads call back at once, for different files. `false`: one thread, input order, then entry order. |
| `whole_file` | `false` | `false`: pieces of about `chunk_size`, so any file size needs little memory. `true`: one call per file, for files up to `Limits::max_whole_file`. |
| `chunk_size` | 1 MB | Piece size. |
| `verify_crc` | `true` | Check each ZIP file's CRC-32. |

**A file is good only once you see `last`.** The piece that completes a file is handed over only after its CRC matched (`src/engine/file_sink.h`). A file whose CRC fails gets `kCrcMismatch` and never sees `last`. An empty file still gets one empty piece with `last` set.

| `CallbackAction` | Effect |
|---|---|
| `kContinue` | Go on. |
| `kSkipRestOfFile` | No more pieces of this file. Its status becomes `kCancelled`. |
| `kStopArchive` | No more files from this archive. |
| `kStopAll` | End the whole request. |

`Request::cancel` takes a `CancelToken`; calling `Cancel()` on any copy, from any thread, stops the request. Stopping is cooperative: the flags are checked before each file and each piece. Files not delivered get `kCancelled`, with detail 0 (never started) or 1 (stopped part-way).

## Folder

```cpp
req.output = fbme::Output::ToFolder("out", {.layout = fbme::FolderLayout::kFlat,
                                            .overwrite = fbme::Overwrite::kRename});
```

The output folder is created if needed. When `Extract` returns, every file is closed.

**Where files go.** The example entry is `drivers/x64/sub/net.sys` in `a.zip`, with `folder = "drivers/x64"`.

| `layout` | Path below the output folder |
|---|---|
| `kPerArchive` (default) | `a/sub/net.sys`. Two inputs named `a` become `a` and `a (1)`. |
| `kRelativeToFolder` | `sub/net.sys`, all archives together. |
| `kFlat` | `net.sys`. Repeated names become `net (1).sys`, `net (2).sys`. |

**When the path is taken.** Paths are compared ignoring ASCII case, like the default APFS and NTFS volumes.

| `overwrite` | A file already on disk |
|---|---|
| `kOverwrite` (default) | Is replaced. A read-only file or a symbolic link is removed and created again, so a link's target is never written. A folder is never replaced. |
| `kSkip` | Is kept. The new file gets `kAlreadyExists`, detail 0. |
| `kError` | Is kept, and the request stops. |
| `kRename` | Is kept. The new file gets the next free `name (n).ext`. |

Inside one request, the first file in input order, then entry order, wins. A later file with the same path gets `kAlreadyExists` detail 1, or a numbered name with `kRename` or `kFlat`. A file in the way of a needed folder gives detail 2. The result never depends on thread timing, because all paths are planned on one thread before decoding (`PlanOutputPaths`, `src/engine/folder_output.cc`).

| `FolderOptions` | Default | Meaning |
|---|---|---|
| `keep_timestamps` | `true` | Set the modification time from the archive. DOS times are read as the machine's local time. |
| `keep_attributes` | `true` | Unix permission bits (masked to `0777`, so never setuid, setgid or sticky), or the read-only, hidden and system attributes on Windows. |
| `durable` | `false` | Flush each file to the disk before it counts as done (`F_FULLFSYNC` on macOS). Slow. |
| `verify_crc` | `true` | Check each file's CRC-32. |

**Safety** (`src/engine/out_path.cc`, `src/platform/out_file_posix.cc`):
- A name with a `..` part, or a part longer than 255 bytes, gets `kPathRejected`.
- On Windows, device names (`CON`, `NUL`, `COM1`…), control characters, `<>:"|?*`, and a trailing dot or space are rejected too.
- On macOS, files are opened with `O_NOFOLLOW_ANY`, so a symbolic link anywhere in the path is refused. On Linux (not a target platform) only the last part is protected.
- A file that fails while being written (bad CRC, wrong size, cancel, disk error) is deleted again. A record with status `kOk` always means a complete, verified file.
- On Windows, handles are closed on a background thread, because `CloseHandle` can block while antivirus software scans a new file. `Extract` waits for all of them before it returns.
