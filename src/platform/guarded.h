// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Turns a failed read of a memory-mapped file into an error instead of a
// crash (docs/performance/io.md).
//
// On Windows, reading a mapped page whose disk or network share has gone
// raises EXCEPTION_IN_PAGE_ERROR. GuardedCall runs a function inside a
// structured exception handler (in guarded_win.c, since SEH cannot share a
// function with C++ objects that need unwinding) and returns false if that
// exception happened. Guarded functions must only copy bytes: no C++
// objects with destructors may be live inside them.
//
// macOS has no safe per-thread equivalent for SIGBUS, so there fbme maps
// only files on local volumes and GuardedCall simply calls the function.

#ifndef FBME_SRC_PLATFORM_GUARDED_H_
#define FBME_SRC_PLATFORM_GUARDED_H_

#include <cstring>

#if defined(_WIN32)
extern "C" int fbme_guarded_call(void (*fn)(void*), void* context);
#endif

namespace fbme::internal {

inline bool GuardedCall(void (*fn)(void*), void* context) {
#if defined(_WIN32)
  return fbme_guarded_call(fn, context) == 0;
#else
  fn(context);
  return true;
#endif
}

// memcpy from mapped memory; false if the source page could not be read.
inline bool GuardedCopy(void* dst, const void* src, size_t size) {
  struct Args {
    void* dst;
    const void* src;
    size_t size;
  } args{dst, src, size};
  return GuardedCall(
      [](void* p) {
        const auto* a = static_cast<const Args*>(p);
        std::memcpy(a->dst, a->src, a->size);
      },
      &args);
}

}  // namespace fbme::internal

#endif  // FBME_SRC_PLATFORM_GUARDED_H_
