// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Rotating output slots (borrowed from llama.cpp's rotating scratch buffers).
//
// A worker owns a small ring of equal slots. While it fills one slot with
// decoded bytes, earlier slots can be written to disk or read by a callback
// on another thread. Slots are used strictly in ring order, so when the next
// slot is still busy, it is also the oldest one handed off. The producer can
// then claim it and finish the pending work itself ("help instead of wait").
//
// Slot life cycle:  kFree -> kFilling -> kReady -> kConsuming -> kFree.
// Only the owning producer thread calls TryAcquire/Submit/ClaimOldest.
// Consumers on any thread call TryClaim and Release.

#ifndef FBME_SRC_CORE_SLOT_RING_H_
#define FBME_SRC_CORE_SLOT_RING_H_

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "fbme/status.h"
#include "src/core/arena.h"

namespace fbme::internal {

class SlotRing {
 public:
  static constexpr int kMaxSlots = 8;

  enum class State : uint8_t { kFree, kFilling, kReady, kConsuming };

  struct Slot {
    // Start of the usable bytes. kBufferSlack bytes before and after `data`
    // are also addressable, for wide unaligned loads and stores.
    uint8_t* data = nullptr;
    size_t capacity = 0;
    size_t size = 0;  // Bytes filled, set by the producer before Submit.
    uint32_t index = 0;
    std::atomic<State> state{State::kFree};
  };

  SlotRing() = default;
  SlotRing(const SlotRing&) = delete;
  SlotRing& operator=(const SlotRing&) = delete;

  // Carves `count` slots of `slot_size` bytes (64-byte aligned, with slack
  // on both sides) out of `arena`.
  Status Init(Arena& arena, int count, size_t slot_size);

  // Producer: returns the next slot in ring order if it is free, else
  // nullptr. The returned slot is in state kFilling.
  Slot* TryAcquire();

  // Producer: hands a filled slot to consumers (kFilling -> kReady).
  void Submit(Slot* slot);

  // Producer: when TryAcquire fails, claims the slot that blocks it, if a
  // consumer has not taken it yet. The caller must process it and Release.
  Slot* ClaimOldest();

  // Consumer: claims a ready slot (kReady -> kConsuming). Returns false if
  // someone else already claimed it.
  static bool TryClaim(Slot* slot);

  // Consumer: returns a processed slot to the ring (kConsuming -> kFree).
  static void Release(Slot* slot);

  int count() const { return count_; }
  size_t slot_size() const { return slot_size_; }
  Slot& slot(int i) { return slots_[i]; }

 private:
  Slot slots_[kMaxSlots];
  int count_ = 0;
  int next_ = 0;
  size_t slot_size_ = 0;
};

}  // namespace fbme::internal

#endif  // FBME_SRC_CORE_SLOT_RING_H_
