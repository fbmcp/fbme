<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Data flow: one request, end to end

This page follows one concrete request through fbme. Every stage names the code that runs it.

## The example

`setup.zip` is a 40 MB file on a local SSD. Its central directory lists 3 entries:

| Entry | Method | Size | Compressed |
|---|---|---|---|
| `drivers/x64/net.sys` | Deflate | 2,400,000 | 900,000 |
| `drivers/x64/readme.txt` | Stored | 1,200 | 1,200 |
| `drivers/arm64/net.sys` | Deflate | 2,100,000 | 800,000 |

The client wants the `.sys` files below `drivers/x64`, delivered to a callback in pieces (the default):

```cpp
fbme::Context ctx;  // once per process
fbme::Request req{
    .archives = {"setup.zip"},
    .kind = fbme::ArchiveKind::kZip,
    .folder = "drivers/x64",
    .match = fbme::Match::Ext({".sys"}),
    .output = fbme::Output::Callback(
        [&](const fbme::FileRecord& f, const fbme::Chunk& piece) {
          hasher.Update(f.path, piece.data);
          if (piece.last) hasher.Finish(f.path);  // complete and CRC-checked
        }),
};
fbme::Manifest m = fbme::Extract(ctx, req);
```

## The stages

```
Request ─▶ checks ─▶ open + detect ─▶ read directory + match ─▶ plan jobs ─▶ decode ─▶ FileSink ─▶ callback
                                                                                                 └─▶ Manifest
```

**1. Checks** (`src/engine/extract.cc`). `Extract` first checks the license that the Context verified when it was created; that check is one comparison of the clock. Then `Validate` checks the output options, and `Matcher::Create` compiles `folder`, `match` and `recursive` into a matcher. A bad pattern or option ends the request here: the Manifest's `status()` is `kInvalidArgument` and it has no records.

**2. Request state.** The whole-file limit is the memory budget divided by the thread count, and at least 64 MB. Callback mode sets the sink to pieces of `chunk_size` (1 MB). `kZip` resolves to the `"zip"` format in the Context's registry.

**3. Scheduling** (`RunDecodeWindows`). In callback mode, up to `max_active_archives` (default 4) slots each take the next input as soon as their last one is done. Our one archive takes one slot. Before opening it, the slot takes one place in the Context's fair semaphores for open and for active archives, so all requests on this Context together stay under the caps.

**4. Open and detect** (`ProcessArchive` in `src/engine/pipeline.cc`, `src/engine/source.cc`). The file is 40 MB on a local volume, so `IoMode::kAuto` memory-maps it (the threshold is 16 MB). fbme reads the first 8 bytes. They are `PK\3\4`, so the format is ZIP. The file extension is never used. An input of another format would get one archive record `kSkippedKindMismatch`, and an unknown one `kBadSignature`.

**5. Read the directory and match** (`src/engine/zip_archive.cc`, `src/formats/zip.cc`). fbme finds the end record by scanning backwards from the end of the file, then reads the central directory once. It matches each entry while it walks the directory:
- `drivers/x64/net.sys`: the folder matches and the extension matches. Kept.
- `drivers/x64/readme.txt`: the extension test fails. Dropped; no record is made.
- `drivers/arm64/net.sys`: the folder test fails. Dropped.

For the one match, fbme reads its 30-byte local header to find where the compressed data start. The record gets a `kPhysicalCompressed` location: one byte range in `setup.zip`. Its strings go into the archive's arena.

**6. Check and plan** (`CheckFiles`, `PlanJobs`). The file is not encrypted, Deflate is supported, and its ratio (2.7) is far below `max_ratio` (1000). Neighbouring matches would be grouped into one read of at most 4 MB; here there is one group with one file. Its work counts the bytes read plus the bytes produced: 3.3 MB. A batch under 1 MB of work would run on the calling thread without waking the pool (`kSmallBatchWork`, `src/engine/pipeline.cc:20`). This one goes to the pool's `ParallelFor`, in which the calling thread takes jobs too.

**7. Decode.** The job leases a scratch (an arena, a libdeflate decompressor and an fbme inflater) from the Context's pool. The file's 2.4 MB is bigger than one 1 MB piece, so fbme's streaming inflater decodes it with a fixed-size buffer. The input is a zero-copy view of the memory map.

**8. FileSink** (`src/engine/file_sink.h`). The sink receives the decoded bytes in order. It cuts them into pieces of 1 MB, 1 MB and 0.4 MB, and keeps a running CRC-32. The first two pieces go to the callback at once. The last piece is handed over only after the CRC matched the directory's, with `last = true`. If the CRC did not match, the callback would never see `last`, and the record would get `kCrcMismatch`.

**9. Manifest** (`src/engine/manifest.cc`). `ManifestBuilder::Build` takes over the archive's arena, so no string is copied. `m.ToJson()` gives (one record, shortened):

```json
{"manifest_version":1,"records":[
{"type":"file","path":"drivers/x64/net.sys","folder":"drivers/x64/","name":"net.sys",
 "extension":".sys","source_file":"setup.zip","archive_kind":"zip","format":"zip",
 "uncompressed_size":2400000,"compressed_size":900000,"crc32":2876423311,
 "method":"deflate","status":"Ok","status_detail":0,"disk_path":"",
 "location":{"kind":"physical_compressed","directly_readable":false,
             "ranges":[[1048622,900000]], ...}, ...}]}
```

## The same request in the other modes

- **Locations** (`Output::Locations()`): stages 1, 2, 4 and 5 only. Each input is one job on the pool. Nothing is decoded; the record above is the whole answer.
- **Folder** (`Output::ToFolder("out")`): inputs are processed in fixed windows of up to 4 archives. Before decoding, one thread plans every output path in input order. The sink then cuts files into 4 MB pieces, and the folder writer writes them to `out/setup/net.sys`. See [features/output-modes.md](features/output-modes.md).
- **Nested kinds** (`kZipWithCab` and others): stages 4–8 run twice, first for the outer archive and then for each inner one. See [features/nested-archives.md](features/nested-archives.md).
