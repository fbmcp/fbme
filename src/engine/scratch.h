// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Per-job working memory, reused across jobs and requests
// (docs/performance/memory.md).
//
// A job (decoding one group of files) leases a Scratch: a scratch arena
// for its buffers plus decoder state. The arena is used like a stack and
// rewound when the job ends, so after warm-up no job allocates from the
// OS. The pool lives in the Context and holds at most one Scratch per
// thread that ever worked at the same time.

#ifndef FBME_SRC_ENGINE_SCRATCH_H_
#define FBME_SRC_ENGINE_SCRATCH_H_

#include <cstddef>
#include <memory>
#include <mutex>
#include <vector>

#include "libdeflate.h"

#include "src/codecs/inflate.h"
#include "src/codecs/lzx.h"
#include "src/core/arena.h"

namespace fbme::internal {

struct Scratch {
  Scratch() = default;
  Scratch(const Scratch&) = delete;
  Scratch& operator=(const Scratch&) = delete;
  ~Scratch();

  Arena arena;
  libdeflate_decompressor* deflate = nullptr;
  std::unique_ptr<Inflater> inflater;
  // Made on first use: only CAB jobs with LZX folders need it.
  std::unique_ptr<LzxDecoder> lzx;
};

class ScratchPool {
 public:
  // Each scratch arena reserves `arena_reserve` bytes of address space.
  explicit ScratchPool(size_t arena_reserve) : arena_reserve_(arena_reserve) {}
  ScratchPool(const ScratchPool&) = delete;
  ScratchPool& operator=(const ScratchPool&) = delete;

  // A free Scratch, or a new one; nullptr if memory runs out.
  Scratch* Acquire();
  // Rewinds the arena and gives back memory above a small working set.
  void Release(Scratch* scratch);

 private:
  std::mutex mutex_;
  std::vector<std::unique_ptr<Scratch>> all_;
  std::vector<Scratch*> free_;
  size_t arena_reserve_;
};

// Holds a Scratch for one job.
class ScratchLease {
 public:
  explicit ScratchLease(ScratchPool& pool)
      : pool_(pool), scratch_(pool.Acquire()) {}
  ScratchLease(const ScratchLease&) = delete;
  ScratchLease& operator=(const ScratchLease&) = delete;
  ~ScratchLease() {
    if (scratch_ != nullptr) pool_.Release(scratch_);
  }

  Scratch* get() const { return scratch_; }
  Scratch* operator->() const { return scratch_; }
  explicit operator bool() const { return scratch_ != nullptr; }

 private:
  ScratchPool& pool_;
  Scratch* scratch_;
};

}  // namespace fbme::internal

#endif  // FBME_SRC_ENGINE_SCRATCH_H_
