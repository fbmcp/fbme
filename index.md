# fbme Documentation Index

Complete map of documentation in this repository.

## Root Documents

- [README.md](./README.md) — Starter overview of `fbme`, prerequisites, and build/test commands.
- [AGENTS.md](./AGENTS.md) — Mandatory rules for agents modifying code or documentation in this repository.

## Architecture

- [docs/architecture.md](./docs/architecture.md) — Internal architecture of `fbme`: formats, codecs, execution pipeline, memory/concurrency model, safety checks, licensing, C ABI, and build hardening.
- [docs/system-architecture.md](./docs/system-architecture.md) — How `fbme` integrates into `fbmcp-suite` across `fbmcp-w`, `fbmcp-c`, `fbme-mcp`, `fbmcp-l`, and `fbmcp-docker`.

## Features

- [docs/features/archive-formats.md](./docs/features/archive-formats.md) — ZIP/ZIP64 and CAB directory parsing, magic-byte detection, text encoding normalization, and the format registry.
- [docs/features/codecs.md](./docs/features/codecs.md) — Decompression codecs (Stored, Deflate, Deflate64, MSZIP, LZX) and integrity checksums (CRC-32, CAB block checksums).
- [docs/features/matching.md](./docs/features/matching.md) — Folder filtering, extension fast-path matching, filename/path globs, and case-sensitivity rules.
- [docs/features/output-modes.md](./docs/features/output-modes.md) — Locations, Callback, and ToFolder output modes, overwrite policies, and Manifest JSON/CSV export.
- [docs/features/nested-archives.md](./docs/features/nested-archives.md) — One-level nested archive extraction (`kZipWithCab`, `kCabWithZip`, `kCabWithCab`), slicing, materialization, and streamed inner ZIP reading.
- [docs/features/context-and-limits.md](./docs/features/context-and-limits.md) — `Context` concurrency caps, CPU governor, I/O modes, safety limits, zip-bomb/path-traversal checks, and cancellation.
- [docs/features/c-api-and-bindings.md](./docs/features/c-api-and-bindings.md) — Stable C ABI (`fbme_c.h`), struct-size versioning, and NativeAOT-compatible C# bindings (`Fbme`).
- [docs/features/licensing-and-integrity.md](./docs/features/licensing-and-integrity.md) — Offline `FBM1` Ed25519 license verification, discovery paths, runtime attestation (`fbme_attest`), and `FBMINT1` release manifest signing.
