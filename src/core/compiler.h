// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Compiler hints and small helpers used by hot code (see
// docs/performance/decoders.md). These are allowed exceptions to the
// Google style guide.

#ifndef FBME_SRC_CORE_COMPILER_H_
#define FBME_SRC_CORE_COMPILER_H_

#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#define FBME_ALWAYS_INLINE __forceinline
#define FBME_ALWAYS_INLINE_LAMBDA
#define FBME_NOINLINE __declspec(noinline)
#define FBME_LIKELY(x) (x)
#define FBME_UNLIKELY(x) (x)
#define FBME_RESTRICT __restrict
#else
#define FBME_ALWAYS_INLINE inline __attribute__((always_inline))
#define FBME_ALWAYS_INLINE_LAMBDA __attribute__((always_inline))
#define FBME_NOINLINE __attribute__((noinline))
#define FBME_LIKELY(x) __builtin_expect(!!(x), 1)
#define FBME_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define FBME_RESTRICT __restrict__
#endif

#if defined(__aarch64__) || defined(_M_ARM64)
#define FBME_ARCH_ARM64 1
#elif defined(__x86_64__) || defined(_M_X64)
#define FBME_ARCH_X64 1
#endif

namespace fbme::internal {

// Cache line size used for alignment and padding. Apple M-series cores use
// 128-byte lines for some caches, but 64 is the unit that matters for the
// L1 data cache on every supported CPU.
inline constexpr size_t kCacheLine = 64;

// Extra readable/writable bytes kept around buffers so the fast paths can use
// wide unaligned loads and stores without bounds checks.
inline constexpr size_t kBufferSlack = 64;

FBME_ALWAYS_INLINE uint16_t Load16Le(const uint8_t* p) {
  uint16_t v;
  std::memcpy(&v, p, sizeof(v));
  return v;  // All supported targets are little-endian.
}

FBME_ALWAYS_INLINE uint32_t Load32Le(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, sizeof(v));
  return v;
}

FBME_ALWAYS_INLINE uint64_t Load64Le(const uint8_t* p) {
  uint64_t v;
  std::memcpy(&v, p, sizeof(v));
  return v;
}

constexpr size_t AlignUp(size_t value, size_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

constexpr bool IsPowerOfTwo(size_t value) {
  return value != 0 && (value & (value - 1)) == 0;
}

}  // namespace fbme::internal

#endif  // FBME_SRC_CORE_COMPILER_H_
