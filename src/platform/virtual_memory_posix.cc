// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include <sys/mman.h>
#include <unistd.h>

#include "src/platform/virtual_memory.h"

namespace fbme::internal {

size_t PageSize() {
  static const size_t kPageSize = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  return kPageSize;
}

size_t ReserveGranularity() { return PageSize(); }

void* ReserveAddressSpace(size_t size) {
  void* p = mmap(nullptr, size, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
  return p == MAP_FAILED ? nullptr : p;
}

bool CommitMemory(void* address, size_t size) {
  return mprotect(address, size, PROT_READ | PROT_WRITE) == 0;
}

void DecommitMemory(void* address, size_t size) {
  // Replacing the mapping drops the pages at once and guarantees zeroed
  // memory on the next commit, unlike MADV_FREE which is lazy.
  void* p =
      mmap(address, size, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
  if (p == MAP_FAILED) {
    // Still give the pages back. MADV_DONTNEED on private anonymous memory
    // also makes the next touch read zeros.
    madvise(address, size, MADV_DONTNEED);
    mprotect(address, size, PROT_NONE);
  }
}

void ReleaseAddressSpace(void* address, size_t size) { munmap(address, size); }

}  // namespace fbme::internal
