// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// fbme::Extract: runs one request (docs/data-flow.md).
//
// Every kind, and every format or pair of formats named by Request::format
// and Request::inner_format, works in all three output modes. Nested
// requests are run by src/engine/nested.cc.
//
// Locations mode runs one job per archive. The modes that decode work in
// windows of up to max_active_archives archives, in input order: open and
// read the directories of the whole window, plan the output paths (folder
// mode), then decode the files of all its archives from one combined job
// list, largest jobs first, so threads stay busy across archive
// boundaries.

#include <algorithm>
#include <atomic>
#include <memory>
#include <optional>
#include <vector>

#include "fbme/fbme.h"
#include "src/core/arena.h"
#include "src/engine/context_impl.h"
#include "src/engine/folder_output.h"
#include "src/engine/format_registry.h"
#include "src/engine/manifest_builder.h"
#include "src/engine/matcher.h"
#include "src/engine/pipeline.h"
#include "src/engine/request_state.h"
#include "src/engine/source.h"

namespace fbme {

namespace {

using internal::ArchiveRecord;
using internal::Arena;
using internal::Matcher;
using internal::RequestState;
using internal::Source;
using internal::StoreString;

// Files above this are never delivered whole, whatever the budget says.
constexpr uint64_t kMinWholeFileLimit = uint64_t{64} << 20;
// Folder mode decodes files up to this size in one piece, and bigger ones
// in pieces of this size, each written with one call.
constexpr size_t kFolderChunk = size_t{4} << 20;

// Callback and folder mode (see the top of this file). Folder mode plans
// output paths per window, so it keeps fixed windows; callback mode slides:
// each slot takes the next archive as soon as its last one is done.
void RunDecodeWindows(RequestState& state,
                      std::vector<ArchiveResult>& results) {
  Context::Impl& ctx = state.context;
  const std::vector<ArchiveInput>& inputs = state.request.archives;
  const size_t window =
      state.parallel ? static_cast<size_t>(ctx.effective.max_active_archives)
                     : 1;
  if (state.folder == nullptr && window > 1 && inputs.size() > 1) {
    std::atomic<size_t> next{0};
    auto slot = [&](size_t) {
      for (;;) {
        const size_t i = next.fetch_add(1, std::memory_order_relaxed);
        if (i >= inputs.size()) return;
        internal::SemaphoreSlot open(ctx.open_archives, 1);
        internal::SemaphoreSlot active(ctx.active_archives, 1);
        std::vector<std::optional<Source>> sources(1);
        internal::ProcessArchive(inputs[i], state, state.matcher, false,
                                 results[i], &sources[0]);
        internal::RunJobs(state, std::span<ArchiveResult>(results.data() + i, 1),
                          sources);
      }
    };
    ctx.pool.ParallelFor(std::min(window, inputs.size()), slot);
    return;
  }
  for (size_t start = 0; start < inputs.size(); start += window) {
    const size_t count = std::min(window, inputs.size() - start);
    // All slots of the window at once (see FairSemaphore::Acquire).
    internal::SemaphoreSlot open(ctx.open_archives, static_cast<int>(count));
    internal::SemaphoreSlot active(ctx.active_archives,
                                   static_cast<int>(count));

    std::vector<std::optional<Source>> sources(count);
    auto read = [&](size_t k) {
      internal::ProcessArchive(inputs[start + k], state, state.matcher, false,
                               results[start + k], &sources[k]);
    };
    if (state.parallel) {
      ctx.pool.ParallelFor(count, read);
    } else {
      for (size_t k = 0; k < count; ++k) read(k);
    }
    const std::span<ArchiveResult> window_results(results.data() + start,
                                                  count);
    if (state.folder != nullptr) {
      internal::PlanOutputPaths(
          *state.folder, state.matcher, window_results,
          std::span<const std::string>(state.folder->archive_dirs)
              .subspan(start, count));
    }

    internal::RunJobs(state, window_results, sources);
  }
}

Status Validate(const Request& request) {
  const Output& output = request.output;
  if (output.kind() == Output::Kind::kFolder) {
    const FolderOptions& o = output.folder_options();
    if (output.dir().empty() || o.layout > FolderLayout::kFlat ||
        o.overwrite > Overwrite::kRename) {
      return Status(StatusCode::kInvalidArgument);
    }
  }
  if (output.kind() == Output::Kind::kCallback) {
    if (!output.callback()) return Status(StatusCode::kInvalidArgument);
    const CallbackOptions& o = output.callback_options();
    if (!o.whole_file && o.chunk_size == 0) {
      return Status(StatusCode::kInvalidArgument);
    }
  }
  if (request.inner_detect != InnerDetect::kExtensionThenMagic &&
      request.inner_detect != InnerDetect::kMagicAll) {
    return Status(StatusCode::kInvalidArgument);
  }
  if (request.inner_zip_mode != InnerZipMode::kStream &&
      request.inner_zip_mode != InnerZipMode::kMaterialize) {
    return Status(StatusCode::kInvalidArgument);
  }
  if (request.io.mode != IoMode::kAuto && request.io.mode != IoMode::kRead &&
      request.io.mode != IoMode::kMap) {
    return Status(StatusCode::kInvalidArgument);
  }
  return Status::Ok();
}

}  // namespace

Manifest Extract(Context& context, const Request& request) {
  Context::Impl& ctx = context.impl();
  if (Status lic = license::CheckCachedLicense(ctx.license); !lic.ok()) {
    return ManifestBuilder::Error(lic);
  }
  const Status valid = Validate(request);
  if (!valid.ok()) return ManifestBuilder::Error(valid);
  Result<Matcher> matcher =
      Matcher::Create(request.folder, request.match, request.recursive);
  if (!matcher.ok()) return ManifestBuilder::Error(matcher.status());

  uint64_t whole_file_limit = request.limits.max_whole_file;
  if (whole_file_limit == 0) {
    whole_file_limit =
        std::max(ctx.effective.memory_budget /
                     static_cast<uint64_t>(ctx.effective.threads),
                 kMinWholeFileLimit);
  }
  internal::SinkOptions sink;
  bool parallel = true;
  if (request.output.kind() == Output::Kind::kCallback) {
    const CallbackOptions& o = request.output.callback_options();
    sink = {o.whole_file, o.chunk_size, o.verify_crc};
    parallel = o.parallel;
  } else if (request.output.kind() == Output::Kind::kFolder) {
    sink = {false, kFolderChunk, request.output.folder_options().verify_crc};
  }
  RequestState state(request, *matcher, ctx, whole_file_limit, sink, parallel);

  // The formats of the inputs and (nested kinds) of the inner archives:
  // named by the request, or given by its kind.
  std::string_view outer_name;
  std::string_view inner_name;
  if (!request.format.empty()) {
    outer_name = request.format;
    inner_name = request.inner_format;
  } else if (!request.inner_format.empty()) {
    return ManifestBuilder::Error(Status(StatusCode::kInvalidArgument));
  } else {
    switch (request.kind) {
      case ArchiveKind::kZip:
        outer_name = "zip";
        break;
      case ArchiveKind::kCab:
        outer_name = "cab";
        break;
      case ArchiveKind::kZipWithCab:
        outer_name = "zip";
        inner_name = "cab";
        break;
      case ArchiveKind::kCabWithZip:
        outer_name = "cab";
        inner_name = "zip";
        break;
      case ArchiveKind::kCabWithCab:
        outer_name = "cab";
        inner_name = "cab";
        break;
    }
  }
  state.outer = ctx.formats.Find(outer_name);
  if (!inner_name.empty()) state.inner = ctx.formats.Find(inner_name);
  if (state.outer == nullptr ||
      (!inner_name.empty() && state.inner == nullptr)) {
    return ManifestBuilder::Error(Status(StatusCode::kInvalidArgument));
  }
  const bool nested = state.inner != nullptr;

  std::optional<Matcher> candidates;
  if (nested) {
    // Inner archives: names with the inner format's extensions, or every
    // file.
    Match m;
    if (request.inner_detect == InnerDetect::kExtensionThenMagic) {
      std::vector<std::string> extensions(state.inner->extensions().begin(),
                                          state.inner->extensions().end());
      m = Match::Ext(extensions);
    }
    Result<Matcher> c = Matcher::Create(request.inner_folder, m, true);
    if (!c.ok()) return ManifestBuilder::Error(c.status());
    candidates.emplace(std::move(c).value());
  }

  std::vector<ArchiveResult> results(request.archives.size());
  if (!state.decode && !nested) {
    ctx.pool.ParallelFor(results.size(), [&](size_t i) {
      // Caps the archives open at once across all requests
      // (docs/performance/scheduling.md).
      internal::SemaphoreSlot slot(ctx.open_archives);
      internal::ProcessArchive(request.archives[i], state, state.matcher, false,
                               results[i], nullptr);
    });
    return ManifestBuilder::Build(std::move(results));
  }

  std::optional<internal::FolderState> folder;
  if (request.output.kind() == Output::Kind::kFolder) {
    Result<internal::OutputTree> tree =
        internal::OutputTree::Open(request.output.dir());
    if (!tree.ok()) return ManifestBuilder::Error(tree.status());
    folder.emplace(std::move(tree).value(), request.output.folder_options());
    internal::NameArchiveDirs(*folder, request.archives);
    state.folder = &*folder;
  }
  if (nested) {
    internal::RunNested(state, *candidates, results);
  } else {
    RunDecodeWindows(state, results);
  }
  // Windows closes files in the background; the client may open them as
  // soon as this returns.
  if (folder.has_value()) folder->tree.Drain();
  return ManifestBuilder::Build(std::move(results));
}

}  // namespace fbme
