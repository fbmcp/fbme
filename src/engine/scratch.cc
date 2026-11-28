// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/engine/scratch.h"

#include <new>

namespace fbme::internal {

namespace {

// Committed memory a released arena may keep for the next job.
constexpr size_t kKeepCommitted = size_t{64} << 20;

}  // namespace

Scratch::~Scratch() {
  if (deflate != nullptr) libdeflate_free_decompressor(deflate);
}

Scratch* ScratchPool::Acquire() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!free_.empty()) {
      Scratch* s = free_.back();
      free_.pop_back();
      return s;
    }
  }
  auto scratch = std::unique_ptr<Scratch>(new (std::nothrow) Scratch);
  if (scratch == nullptr) return nullptr;
  Result<Arena> arena = Arena::Create(arena_reserve_);
  scratch->deflate = libdeflate_alloc_decompressor();
  scratch->inflater.reset(new (std::nothrow) Inflater);
  if (!arena.ok() || scratch->deflate == nullptr ||
      scratch->inflater == nullptr) {
    return nullptr;
  }
  scratch->arena = std::move(arena).value();
  Scratch* raw = scratch.get();
  std::lock_guard<std::mutex> lock(mutex_);
  all_.push_back(std::move(scratch));
  return raw;
}

void ScratchPool::Release(Scratch* scratch) {
  scratch->arena.Reset();
  if (scratch->arena.stats().committed_bytes > kKeepCommitted) {
    scratch->arena.Trim();
  }
  std::lock_guard<std::mutex> lock(mutex_);
  free_.push_back(scratch);
}

}  // namespace fbme::internal
