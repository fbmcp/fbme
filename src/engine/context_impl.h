// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Internals of fbme::Context: the shared thread pool and the caps.

#ifndef FBME_SRC_ENGINE_CONTEXT_IMPL_H_
#define FBME_SRC_ENGINE_CONTEXT_IMPL_H_

#include "fbme/fbme.h"
#include "src/engine/format_registry.h"
#include "src/engine/scratch.h"
#include "src/license/license.h"
#include "src/platform/fair_semaphore.h"
#include "src/platform/thread_pool.h"

namespace fbme {

struct Context::Impl {
  explicit Impl(const ContextOptions& options);

  Context::Effective effective;
  license::VerifiedLicense license;
  internal::ThreadPool pool;
  // Archives open at once, across all requests and client threads.
  internal::FairSemaphore open_archives;
  // Archives being decoded at once (locations mode decodes nothing).
  internal::FairSemaphore active_archives;
  // Inner archives (nested kinds) held at once, across all requests.
  internal::FairSemaphore inner_archives;
  // Working memory for decoding jobs, reused across requests.
  internal::ScratchPool scratch;
  // The archive formats this Context reads.
  internal::FormatRegistry formats;
};

}  // namespace fbme

#endif  // FBME_SRC_ENGINE_CONTEXT_IMPL_H_
