// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Reserve address space first, back it with memory later. This lets the
// arena grow without ever moving, and the OS hands out committed pages
// already zeroed, so we never zero-fill large buffers ourselves.

#ifndef FBME_SRC_PLATFORM_VIRTUAL_MEMORY_H_
#define FBME_SRC_PLATFORM_VIRTUAL_MEMORY_H_

#include <cstddef>

namespace fbme::internal {

// The OS page size (16 KB on Apple Silicon, 4 KB on Windows x64).
size_t PageSize();

// Granularity of reservations (64 KB on Windows, the page size elsewhere).
size_t ReserveGranularity();

// Reserves `size` bytes of address space with no access. Returns nullptr on
// failure. `size` must be a multiple of ReserveGranularity().
void* ReserveAddressSpace(size_t size);

// Makes [address, address + size) readable and writable. Both must be page
// aligned. Returns false if the OS refuses (out of memory or commit limit).
bool CommitMemory(void* address, size_t size);

// Gives the physical pages back to the OS but keeps the range reserved. The
// next commit of the same range returns zeroed pages.
void DecommitMemory(void* address, size_t size);

// Releases a range obtained from ReserveAddressSpace.
void ReleaseAddressSpace(void* address, size_t size);

}  // namespace fbme::internal

#endif  // FBME_SRC_PLATFORM_VIRTUAL_MEMORY_H_
