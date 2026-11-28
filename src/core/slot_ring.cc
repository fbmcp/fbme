// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/core/slot_ring.h"

#include "src/core/compiler.h"

namespace fbme::internal {

Status SlotRing::Init(Arena& arena, int count, size_t slot_size) {
  if (count < 1 || count > kMaxSlots || slot_size == 0) {
    return Status(StatusCode::kInvalidArgument);
  }
  const size_t capacity = AlignUp(slot_size, kCacheLine);
  const size_t stride = capacity + 2 * kBufferSlack;
  if (capacity < slot_size || stride > SIZE_MAX / kMaxSlots) {
    return Status(StatusCode::kInvalidArgument);
  }
  auto* memory = static_cast<uint8_t*>(
      arena.Allocate(stride * static_cast<size_t>(count), kCacheLine));
  if (memory == nullptr) return Status(StatusCode::kOutOfMemory);

  for (int i = 0; i < count; ++i) {
    Slot& s = slots_[i];
    s.data = memory + stride * static_cast<size_t>(i) + kBufferSlack;
    s.capacity = capacity;
    s.size = 0;
    s.index = static_cast<uint32_t>(i);
    s.state.store(State::kFree, std::memory_order_relaxed);
  }
  count_ = count;
  next_ = 0;
  slot_size_ = capacity;
  return Status::Ok();
}

SlotRing::Slot* SlotRing::TryAcquire() {
  Slot& s = slots_[next_];
  // Acquire pairs with the consumer's release in Release(), so the
  // consumer's reads of the slot are finished before we overwrite it.
  if (s.state.load(std::memory_order_acquire) != State::kFree) return nullptr;
  s.state.store(State::kFilling, std::memory_order_relaxed);
  s.size = 0;
  next_ = next_ + 1 == count_ ? 0 : next_ + 1;
  return &s;
}

void SlotRing::Submit(Slot* slot) {
  slot->state.store(State::kReady, std::memory_order_release);
}

SlotRing::Slot* SlotRing::ClaimOldest() {
  Slot* s = &slots_[next_];
  return TryClaim(s) ? s : nullptr;
}

bool SlotRing::TryClaim(Slot* slot) {
  State expected = State::kReady;
  return slot->state.compare_exchange_strong(expected, State::kConsuming,
                                             std::memory_order_acquire,
                                             std::memory_order_relaxed);
}

void SlotRing::Release(Slot* slot) {
  slot->state.store(State::kFree, std::memory_order_release);
}

}  // namespace fbme::internal
