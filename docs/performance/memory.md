<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Memory: arenas, scratch reuse, no copies

fbme reserves memory once and reuses it. After warm-up, a decoding job does not ask the OS for memory.

## Arenas (`src/core/arena.h`, `src/core/arena.cc`)

An arena reserves a large range of virtual addresses once. It commits real pages only as allocations reach them, 256 KB at a time (`kCommitStep`, `src/core/arena.cc:17`).

- **Allocation is a pointer bump:** one add and one compare on the fast path.
- **Pointers never move,** so tables can grow in place without copying.
- **Freeing is done in bulk.** `GetMark()` and `Rewind(mark)` free everything after a point; `Reset()` frees everything. Committed pages are kept for reuse until `Trim()` gives them back.
- **If the reservation runs out, the arena chains another block** instead of failing. Each new block is at least as big as all earlier ones together. `stats().chained_blocks` shows when a size hint was too small; a hint never affects correctness.
- **Fresh pages come from the OS already zeroed,** so fbme never zero-fills large buffers.
- **No locks.** Each arena belongs to one archive or one worker thread.

## Per-archive arenas become the Manifest

Each archive's records, strings and byte ranges are written into that archive's arena while the directory is read. `ManifestBuilder::Build` takes over the arenas, so nothing is copied into the Manifest (`src/engine/manifest_builder.h`). Every string is stored with a NUL after it, so the C API hands out `const char*` without converting.

## Scratch pool (`src/engine/scratch.h`, `src/engine/scratch.cc`)

A decoding job leases a **Scratch** from the Context: an arena, a libdeflate decompressor and an fbme inflater. The LZX decoder is made on first use, since only CAB jobs with LZX folders need it.

- Inside a job, the arena is used like a stack: a file's buffers are rewound after the file (`zip_archive.cc:468`, `cab_archive.cc:930`).
- On release, the arena is reset. If it holds more than 64 MB of committed pages, it is trimmed (`kKeepCommitted`, `src/engine/scratch.cc:13`), so one huge file does not keep its memory forever.
- The pool holds at most one Scratch per thread that ever worked at the same time, and it lives as long as the Context. So the next request starts warm.

## Fixed memory for any file size

- **Pieces instead of whole files.** In callback mode the default is pieces of `chunk_size` (1 MB); folder mode uses 4 MB pieces. A Deflate file bigger than one piece is decoded by fbme's streaming inflater, whose buffer is `[64 KB history | piece | slack]` (`src/codecs/inflate.h`). Memory stays the same however big the file is.
- **CAB folders** decode into `[32 KB history | piece | room for one block]`. When the piece is full, it goes to every file that overlaps it, and the last 32 KB slide to the front.
- **Whole-file delivery is capped** at the memory budget divided by the thread count (`Limits::max_whole_file`), so the threads together cannot exceed the budget.

## Built but not used yet

Two more allocators are built and unit-tested, but no engine code calls them:
- `src/core/slot_ring.h`: a ring of up to 8 output slots, so a writer thread could write piece N while piece N+1 is decoded. Measurements showed that creating files costs far more than writing them (see [folder-writes.md](folder-writes.md)), so writes stay synchronous.
- `src/core/scratch_plan.h`: a planner that gives each temporary buffer of a job a fixed offset in one region, letting buffers with non-overlapping lifetimes share bytes.
