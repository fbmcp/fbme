// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Steps of a request shared by plain and nested archives: opening an input
// and reading its directory, and running decoding jobs
// (docs/performance/scheduling.md).

#ifndef FBME_SRC_ENGINE_PIPELINE_H_
#define FBME_SRC_ENGINE_PIPELINE_H_

#include <optional>
#include <span>
#include <vector>

#include "fbme/fbme.h"
#include "src/engine/archive_format.h"
#include "src/engine/file_sink.h"
#include "src/engine/manifest_builder.h"
#include "src/engine/matcher.h"
#include "src/engine/request_state.h"
#include "src/engine/source.h"

namespace fbme::internal {

// Opens one input, detects its kind, applies the request's kind filter and
// reads its directory with `matcher`. With `keep`, the open source is kept
// for decoding and the records are checked: as files to deliver, or as
// inner archive candidates if `candidates`. Failures become one archive
// record in `result`.
void ProcessArchive(const ArchiveInput& input, RequestState& state,
                    const Matcher& matcher, bool candidates,
                    ArchiveResult& result, std::optional<Source>* keep);

// Reads the directory of an archive that is already open (an inner
// archive) with `format`, then checks its records as ProcessArchive does.
void ReadDirectory(const Source& source, const ArchiveFormat& format,
                   RequestState& state, const Matcher& matcher, bool candidates,
                   ArchiveResult& result);

// Runs the decoding jobs of `results`, whose sources are `sources` (unset:
// nothing to decode), largest first, in one batch on the pool. When
// `captures` is given, captures[k] (if not null) sends the wanted records
// of results[k] into memory instead of to the client. `may_parallel`
// false runs the jobs on this thread, in order.
void RunJobs(RequestState& state, std::span<ArchiveResult> results,
             std::span<std::optional<Source>> sources,
             std::span<Capture* const> captures = {}, bool may_parallel = true);

// kZipWithCab, kCabWithZip and kCabWithCab (src/engine/nested.cc).
void RunNested(RequestState& state, const Matcher& candidates,
               std::vector<ArchiveResult>& results);

}  // namespace fbme::internal

#endif  // FBME_SRC_ENGINE_PIPELINE_H_
