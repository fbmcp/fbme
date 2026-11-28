/* Copyright (c) 2026 Ioannis Brant-Ioannidis
 * SPDX-License-Identifier: MIT */

/* Structured exception handling for reads of memory-mapped files. Kept in
 * C so no C++ object can be skipped by the unwinding. See guarded.h. */

#include <windows.h>

int fbme_guarded_call(void (*fn)(void*), void* context) {
  __try {
    fn(context);
  } __except (GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR
                  ? EXCEPTION_EXECUTE_HANDLER
                  : EXCEPTION_CONTINUE_SEARCH) {
    return 1;
  }
  return 0;
}
