<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# The Context: threads, caps, memory and CPU

A `Context` is the shared engine. It owns the thread pool, the archive caps, the scratch memory, the format list and the verified license. Create one per process and send every request to it. It is thread-safe: many client threads may call `Extract` on it at once, and the caps apply across all of them.

```cpp
fbme::Context ctx({.threads = 4, .max_cpu_percent = 90, .memory_budget_percent = 50});
ctx.effective();  // the values actually used after defaults and clamping
```

## Caps (`src/core/caps.h`)

More threads or more open archives stop helping past a small number; they cost memory, handles and disk contention. So every count has a hard maximum. Values above it are clamped, never rejected, and `effective().clamped` tells you.

| `ContextOptions` | Default (`0`) | Hard maximum |
|---|---|---|
| `threads` | performance cores, at most 8 (Apple M4: 4) | 16 |
| `max_open_archives` | 8 | 16 |
| `max_active_archives` (being decoded) | 4 | 8, and never more than the open archives |
| `max_inner_archives` (nested kinds, held at once) | 4 | 8 |

The archive caps are enforced by fair (first in, first out) semaphores in the Context, so requests from different client threads take turns.

## Memory budget (`src/engine/context.cc`)

- `memory_budget` sets the budget in bytes.
- When it is `0`, the budget is `memory_budget_percent` of RAM (default 75), at most `max_memory_budget` (default 16 GB). If RAM cannot be read, it is 1 GB.
- The budget is not a hard cap on the process. It sizes two limits: the largest file delivered whole (budget ÷ threads) and the largest inner archive decoded into memory (budget ÷ `max_inner_archives`). See [limits-and-statuses.md](limits-and-statuses.md).

## CPU limit (`src/core/caps.h`, `src/platform/cpu_governor.h`)

`max_cpu_percent` (1–100, `0` = 100) is the share of all logical cores this Context may keep busy.
1. fbme lowers the thread count to `ceil(logical cores × percent / 100)`, the caller included.
2. The pool then paces its threads, so that on average only that many cores are busy. See [../performance/scheduling.md](../performance/scheduling.md#cpu-governor).

The limit covers fbme's own threads only. At 100 nothing is paced or measured, so the default costs nothing. If the OS must cap the whole process, the application must do it itself (a Job Object on Windows); fbme never does, because it would affect the whole host process.

## License options

`license_path` and `license_text` point the Context at its license. See [licensing.md](licensing.md).
