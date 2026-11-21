// fbme::Extract: runs one request (plan §2, §3.3).
//
// All four kinds work in all three output modes. The nested kinds are run
// by src/engine/nested.cc.
//
// Locations mode runs one job per archive. The modes that decode work in
// windows of up to max_active_archives archives, in input order: open and
// read the directories of the whole window, plan the output paths (folder
// mode), then decode the files of all its archives from one combined job
// list, largest jobs first, so threads stay busy across archive
// boundaries.

#include <algorithm>
#include <memory>
#include <optional>
#include <vector>

#include "fbme/fbme.h"
#include "src/core/arena.h"
#include "src/engine/cab_archive.h"
#include "src/engine/context_impl.h"
#include "src/engine/folder_output.h"
#include "src/engine/manifest_builder.h"
#include "src/engine/matcher.h"
#include "src/engine/pipeline.h"
#include "src/engine/request_state.h"
#include "src/engine/source.h"
#include "src/engine/zip_archive.h"
#include "src/formats/detect.h"
#include "src/formats/zip.h"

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

// Callback and folder mode (see the top of this file).
void RunDecodeWindows(RequestState& state,
                      std::vector<ArchiveResult>& results) {
  Context::Impl& ctx = state.context;
  const std::vector<ArchiveInput>& inputs = state.request.archives;
  const size_t window =
      state.parallel ? static_cast<size_t>(ctx.effective.max_active_archives)
                     : 1;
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
  const Status valid = Validate(request);
  if (!valid.ok()) return ManifestBuilder::Error(valid);
  Result<Matcher> matcher =
      Matcher::Create(request.folder, request.match, request.recursive);
  if (!matcher.ok()) return ManifestBuilder::Error(matcher.status());

  Context::Impl& ctx = context.impl();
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

  const bool nested = request.kind == ArchiveKind::kZipWithCab ||
                      request.kind == ArchiveKind::kCabWithZip ||
                      request.kind == ArchiveKind::kCabWithCab;
  std::optional<Matcher> candidates;
  if (nested) {
    // Inner archives: "*.cab" / "*.zip" names, or every file.
    Match m;
    if (request.inner_detect == InnerDetect::kExtensionThenMagic) {
      m = Match::Ext(
          {request.kind == ArchiveKind::kCabWithZip ? ".zip" : ".cab"});
    }
    Result<Matcher> c = Matcher::Create(request.inner_folder, m, true);
    if (!c.ok()) return ManifestBuilder::Error(c.status());
    candidates.emplace(std::move(c).value());
  }

  std::vector<ArchiveResult> results(request.archives.size());
  if (!state.decode && !nested) {
    ctx.pool.ParallelFor(results.size(), [&](size_t i) {
      // Caps the archives open at once across all requests (plan §3.2).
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
