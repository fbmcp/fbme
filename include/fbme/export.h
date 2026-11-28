// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Symbol export control for the static and the shared library.

#ifndef FBME_INCLUDE_FBME_EXPORT_H_
#define FBME_INCLUDE_FBME_EXPORT_H_

#if defined(_WIN32)
#if defined(FBME_BUILDING_LIBRARY)
#define FBME_API __declspec(dllexport)
#elif defined(FBME_SHARED)
#define FBME_API __declspec(dllimport)
#else
#define FBME_API
#endif
#else
#define FBME_API __attribute__((visibility("default")))
#endif

#endif  // FBME_INCLUDE_FBME_EXPORT_H_
