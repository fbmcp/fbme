// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include <windows.h>

#include "src/platform/virtual_memory.h"

namespace fbme::internal {

namespace {

const SYSTEM_INFO& SystemInfo() {
  static const SYSTEM_INFO kInfo = [] {
    SYSTEM_INFO i;
    GetSystemInfo(&i);
    return i;
  }();
  return kInfo;
}

}  // namespace

size_t PageSize() { return SystemInfo().dwPageSize; }

size_t ReserveGranularity() { return SystemInfo().dwAllocationGranularity; }

void* ReserveAddressSpace(size_t size) {
  return VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_NOACCESS);
}

bool CommitMemory(void* address, size_t size) {
  return VirtualAlloc(address, size, MEM_COMMIT, PAGE_READWRITE) != nullptr;
}

void DecommitMemory(void* address, size_t size) {
  VirtualFree(address, size, MEM_DECOMMIT);
}

void ReleaseAddressSpace(void* address, size_t /*size*/) {
  VirtualFree(address, 0, MEM_RELEASE);
}

}  // namespace fbme::internal
