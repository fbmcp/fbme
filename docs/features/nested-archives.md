<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Archives inside archives

Windows driver and setup packages often hold a CAB inside a ZIP, or a ZIP inside a CAB. fbme matches files inside those inner archives directly.

| Kind | Inputs | Files matched |
|---|---|---|
| `kZipWithCab` | ZIP | inside the CABs found in each ZIP |
| `kCabWithZip` | CAB | inside the ZIPs found in each CAB |
| `kCabWithCab` | CAB | inside the CABs found in each CAB |

Files sitting directly in the outer archive are never matched. Nesting is exactly one level: a CAB inside a CAB inside a CAB is just a file. `Request::format` and `Request::inner_format` can name the pair of formats instead of `kind` (`"zip"`, `"cab"`), so a ZIP inside a ZIP also works.

```cpp
fbme::Request req{
    .archives = {"drivers.zip"},
    .kind = fbme::ArchiveKind::kZipWithCab,
    .folder = "drivers/x64",          // inside the inner CABs
    .match = fbme::Match::Ext({".sys"}),
    .output = fbme::Output::ToFolder("out"),
    .inner_folder = "payload",        // only CABs below payload/ in the ZIP
};
// payload/net.cab:drivers/x64/net.sys  ->  out/drivers/payload/net.cab/net.sys
```

## How it runs (`src/engine/nested.cc`)

1. **Find candidates.** The outer directory is read with a second matcher: names ending in the inner format's extension (`.cab`, `.zip`) below `inner_folder`. With `inner_detect = InnerDetect::kMagicAll`, every entry is a candidate, and compressed ones are decoded just far enough to read their first bytes.
2. **Take inner slots.** Candidates go in batches of at most `max_inner_archives`. A batch takes that many places of the Context's inner-archive semaphore at once. These are separate from the outer archive places, so nested requests cannot deadlock each other.
3. **Open each inner archive** in one of three ways:
   - **In place.** An inner archive stored in one piece of the outer file (a stored CAB in a ZIP, or an archive inside one piece of a stored CAB folder) becomes a slice of the outer source. Nothing is copied. Its records' offsets are folded into the outer file, so they get plain locations.
   - **Decoded into memory**, up to `Limits::max_inner_archive`. Its size counts against `max_total_output`, so a small outer archive cannot hide a huge inner one. Its records get `kNested` locations.
   - **Streamed** (CAB-with-ZIP only, see below).
4. **Check the magic.** A candidate that does not start like the inner format is a misnamed file and is dropped without a record.
5. **Process it** like a top-level archive, with the request's matcher and output mode.
6. An outer archive with no inner archive gets one record, `kNoInnerArchive`.

Every record names its inner archive in `record.inner`: its path, format, method, size and location in the outer file.

Outer archives run in a sliding window: up to `max_active_archives` slots each take the next outer archive as soon as their last one is done, so one slow archive holds one slot, not a whole window.

## Streaming an inner ZIP out of a CAB (`src/engine/zip_stream.cc`)

With `kCabWithZip` and `inner_zip_mode = InnerZipMode::kStream` (the default), an inner ZIP compressed in a CAB folder is read front to back while the folder decodes. It is never held in memory whole.

- **Who drives.** The CAB folder job is stepped one block at a time, and the ZIP reader pulls the next decoded piece when it needs one. Several inner ZIPs in one folder come from one decode.
- **Each entry** is found by its local header, which has its name, method and usually its sizes. A match is decoded on the fly into the callback or the file. Anything else is skipped. An entry whose sizes come only after its data (flag bit 3) is decoded to find its end; a matched one is held in memory first (at most `max_whole_file`).
- **The central directory decides.** At the end, every delivered record is checked against it: name, offset, method, encryption, CRC and both sizes. A record that disagrees gets `kDirectoryMismatch`. In folder mode its file is deleted again; a callback has already seen the bytes. A wanted file that the directory lists but the stream did not show is reported with `kDirectoryMismatch` too.
- **Fallback.** When the local headers cannot be followed (a Stored or encrypted entry with bit 3, an unknown signature, broken Deflate with bit 3, or a directory that is not where the stream ended), the inner ZIP is decoded into memory and read like any ZIP. Files already delivered are not delivered again.

`InnerZipMode::kMaterialize` always decodes the inner ZIP into memory first and trusts only its directory. It is the strict choice. It is also faster on one big inner ZIP that fits in memory, because its files are then decoded on all threads, while a stream is read on one.

## Limits

- A compressed CAB inside a ZIP is always decoded into memory, because reading a CAB needs random access to its folders. One bigger than `max_inner_archive` gets `kLimitExceeded`, detail 5.
- Streamed files written to a folder take their time stamp from the local header. When only the central directory has the extended time stamp, the file on disk keeps the DOS time.
