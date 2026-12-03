<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Scheduling: few threads, kept busy

fbme uses a small, fixed number of fast threads and keeps them busy across archive boundaries.

## Few, capped threads (`src/core/caps.h`)

The default thread count is the number of performance cores, at most 8 (4 on an Apple M4). Efficiency cores are not counted. Open, active and inner archives are capped too (8, 4 and 4 by default). See [../features/context.md](../features/context.md).

Core counts come from `hw.perflevel0/1` on Apple Silicon and from `EfficiencyClass` on Windows, counting physical cores, not hyper-threads (`src/platform/cpu.cc`).

## The thread pool (`src/platform/thread_pool.h`)

- **`ParallelFor(count, fn)`** hands out job indices with one atomic counter. There is no locked queue on the hot path.
- **The caller runs jobs too.** The pool starts `threads - 1` workers, so `threads = 1` means no pool at all.
- **Several client threads may submit batches at once.** Workers serve the oldest batch first. A job may itself call `ParallelFor` without deadlock.
- **Idle workers spin briefly, then sleep** on an atomic wait (`kSpinIterations`, `src/platform/thread_pool.cc:20`). A stream of short batches then does not pay a thread wake-up each time.
- **Lifetime rule.** A batch lives on the caller's stack. A worker's last touch of a batch is one atomic decrement, and all waiting uses counters owned by the pool, so a worker never touches a batch after its caller returned.

## Fair archive slots (`src/platform/fair_semaphore.h`)

The archive caps are counting semaphores that serve waiters strictly in arrival order, across all requests and client threads. A caller that needs several slots takes them all at once, so two requests can never each hold half of what they need and block each other.

## How a request is split into jobs

| Mode | Scheduling (`src/engine/extract.cc`, `src/engine/nested.cc`) |
|---|---|
| Locations | One job per input archive on the pool. Each takes an open-archive slot first. |
| Callback | A sliding window: up to `max_active_archives` slots each take the next archive as soon as their last one is done. Each archive's decoding jobs then run on the pool. |
| Folder | Fixed windows of up to `max_active_archives` archives, in input order. Output paths of the whole window are planned on one thread first, so the result never depends on timing. Then the jobs of all archives in the window go into one list. |
| Nested kinds | A sliding window over the outer archives, like callback mode. |

Inside an archive (or a folder-mode window), jobs are ZIP read groups (at most 4 MB) or CAB folders. `RunJobs` (`src/engine/pipeline.cc`) sorts them **largest first** (the LPT rule), so no thread is left alone with a big job at the end. A batch with less than 1 MB of work runs on the calling thread, in order, because waking the pool would cost more than it saves.

One CAB folder is one stream, so it always decodes on one thread. Many Windows CABs have a single large LZX folder; that is a limit of the format.

## CPU governor

`ContextOptions::max_cpu_percent` below 100 first lowers the thread count to `ceil(logical cores × percent / 100)`. The thread count alone overshoots: 90% of 4 cores is 3.6 cores, but only 3 or 4 threads can run. So the pool shares a credit of CPU time between its threads (`src/platform/cpu_governor.h`):

- The credit grows with wall time at the allowed cores per second, up to a short window's worth, so idle time cannot be saved up for a long burst.
- Each job's run time is taken from the credit. A thread that finds the credit below zero sleeps until it is back at zero.
- Jobs are at most 4 MB of work, so pauses are short, and the decoders need no checks inside.
- Run time is wall time around each job, measured with a steady clock, the same on every OS. Time spent waiting for I/O counts as busy, so real CPU use can only be lower than the limit.

At 100% the pool has no governor at all. fbmp uses the same governor design.
