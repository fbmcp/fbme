<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Build flags and profile-guided optimisation

## Release flags (`cmake/FbmeFlags.cmake`)

- `-O3` (MSVC: `/O2 /Oi /Ob3`) in Release and RelWithDebInfo.
- Link-time optimisation when the compiler supports it (`FBME_LTO`, on by default).
- No exceptions and no RTTI (`-fno-exceptions -fno-rtti`, MSVC `/EHs-c- /GR-`).
- Hidden symbols by default; only `FBME_API` functions are exported. The shared library also hides the vendored libdeflate's symbols.

## PGO (`cmake/Pgo.cmake`)

```sh
cmake --preset pgo-gen && cmake --build --preset pgo-gen --target pgo-train
cmake --preset pgo-use && cmake --build --preset pgo-use
ctest --preset pgo-use
```

1. `FBME_PGO=generate` builds an instrumented library. The `pgo-train` target runs `fbme_bench` as the training workload and merges the profile into `build/pgo-gen/fbme.profdata` (with `llvm-profdata` from the same LLVM as the compiler).
2. `FBME_PGO=use` builds with that profile.

Clang uses its front-end instrumentation; GCC (`-fprofile-generate`) and MSVC (`/GENPROFILE`, `/USEPROFILE`) branches exist too. Only the Clang path has been run.

The training workload is synthetic and covers every decoder and output mode. Code it never reaches (error paths, the Windows files) is optimised as if there were no profile. Train again after big code changes.

## Measured

`pgo-use` against `release` on an Apple M4, two runs each:

| Benchmark | `release` | `pgo-use` |
|---|---|---|
| Filter a 100,000-entry directory, folder + extension | 0.585 ms | 0.533 ms (−9%) |
| Callback mode, 2,000 files × 64 KB, 4 threads | 8.0 GB/s | 8.2 GB/s |
| fbme inflater, text | 2.18 GB/s | 2.17 GB/s |
| CAB, MSZIP / LZX | 1.20 / 0.43 GB/s | 1.20 / 0.43 GB/s |

PGO helps the branchy directory and matcher code a little. The decoders do not change, because their hot loops already carry hand-placed branch hints and inlining.

Note: `Extract` now needs a license (see [../features/licensing.md](../features/licensing.md)). The `pgo-gen` preset builds without tests, so without the test key; the request-level benchmarks in the training run need a valid `FBME_LICENSE` in the environment, or they train only the failure path.
