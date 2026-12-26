# Context, Concurrency, I/O, and Safety Limits

A `fbme::Context` (`include/fbme/fbme.h`, `src/engine/context.cc`) owns the thread pool, concurrency semaphores, scratch memory pool, format registry, and verified license. It is thread-safe and designed to be created once and reused across requests.

## Context Options and Hard Caps

Implemented in `src/core/caps.h`, `src/core/caps.cc`, and `src/engine/context.cc`. Values of `0` select defaults; values above hard maximums are clamped (setting `Context::Effective::clamped = true`) rather than rejected:

| Option | Default | Hard Maximum | Notes |
| --- | --- | --- | --- |
| `threads` | Performance cores, capped at `8` | `16` | Includes calling thread (`ThreadPool` starts `threads - 1` workers) |
| `max_open_archives` | `8` | `16` | Enforced across all concurrent requests via `FairSemaphore` |
| `max_active_archives` | `4` | `8` | Clamped to `<= max_open_archives` |
| `max_inner_archives` | `4` | `8` | Concurrent inner archives held in nested requests |
| `memory_budget` | `min(RAM * memory_budget_percent / 100, max_memory_budget)` | `16 GB` default cap (`1 GB` fallback if RAM unknown) | `memory_budget_percent` defaults to `75` (clamped to `1..100`) |
| `max_cpu_percent` | `100` (no limit) | `100` | `0` means `100` |

## CPU Governor

When `max_cpu_percent` is below `100` (`src/core/caps.cc`, `src/platform/cpu_governor.h`):

- Effective thread count is lowered to `clamp(ceil(logical_cpus * percent / 100), 1, threads)`.
- `effective.busy_cores` is set to `logical_cpus * percent / 100.0`.
- `CpuGovernor` maintains a steady-clock credit bucket (default 100 ms window) refilling at `busy_cores` per second. Worker threads call `Wait()` before a job and `Charge(duration)` after, sleeping when credit drops below zero so average CPU utilization stays at or below the cap.

## I/O Modes (`IoOptions`)

Implemented in `src/engine/source.cc` and `src/formats/zip.cc`:

- `IoMode::kAuto` (default): memory-maps local files whose size is `>= map_threshold` (default `16 MB`) with random-access advice; uses positioned reads (`pread` / `ReadFile`) for smaller or non-local files. Falls back to positioned reads if mapping fails.
- `IoMode::kRead`: always uses positioned reads.
- `IoMode::kMap`: memory-maps every non-empty local file regardless of size.
- `coalesce_gap` (default `64 KB`): merges nearby ZIP local header reads whose gap is at most `coalesce_gap`.
- On Windows, mapped reads always copy through SEH-guarded `GuardedCopy` (`src/platform/guarded_win.c`) so I/O faults return `StatusCode::kIo` instead of crashing.

## Safety Limits (`Limits`)

Checked against actual archive data:

| Field | Default | Enforcement |
| --- | --- | --- |
| `max_entries` | `10,000,000` | Per archive; exceeding returns `kLimitExceeded` |
| `max_name_length` | `4,096` bytes | Exceeding (or embedded NUL byte) marks entry `kPathRejected` |
| `max_total_output` | `1 TB` (`1ULL << 40`) | Atomic counter across a request, including materialized inner archives (`kLimitExceeded`, detail `4`) |
| `max_ratio` | `1000` | Checked for entries with `uncompressed_size >= 1 MB` (`kLimitExceeded`, detail `3`); `0` disables |
| `max_whole_file` | `0` (`max(memory_budget / threads, 64 MB)`) | Limits single-buffer delivery in `whole_file` callback mode (`kLimitExceeded`, detail `2`) |
| `max_inner_archive` | `0` (`max(memory_budget / max_inner_archives, 64 MB)`) | Limits materialized inner archive buffer size (`kLimitExceeded`, detail `5`) |

Additional structural defenses:
- **Overlapping ZIP ranges (`FlagOverlaps`)**: detects overlapping compressed byte ranges across matched ZIP entries and marks the later overlapping entry `StatusCode::kLimitExceeded` (detail `1`).
- **Path traversal & reserved names (`src/engine/out_path.cc`)**: `CleanOutputPath` and `IsSafeComponent` reject `.`, `..`, empty components, components over `kMaxComponentBytes`, embedded NUL/`/`/`\`, ASCII control characters `< 0x20`, Windows forbidden characters (`<>:"|?*`), trailing dots/spaces, and Windows device names (`CON`, `PRN`, `AUX`, `NUL`, `COM0–9`, `LPT0–9`, including superscript digits `¹²³`).

## Cancellation (`CancelToken`)

`CancelToken` wraps a `std::shared_ptr<std::atomic<bool>>` (`fbme_cancel_token` in C). Calling `Cancel()` from any thread stops an in-flight `Extract()` call; undelivered files receive `StatusCode::kCancelled`. A cancelled token cannot be reset.
