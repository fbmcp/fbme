#include "src/core/caps.h"

#include <algorithm>

namespace fbme::internal {

namespace {

int Resolve(int requested, int default_value, int hard_max, bool& clamped) {
  if (requested <= 0) return default_value;
  if (requested > hard_max) {
    clamped = true;
    return hard_max;
  }
  return requested;
}

}  // namespace

Caps ResolveCaps(int threads, int open_archives, int active_archives,
                 int inner_archives, const CpuInfo& cpu) {
  Caps caps;
  const int default_threads =
      std::clamp(cpu.performance_cores, 1, kDefaultMaxThreads);
  caps.threads =
      Resolve(threads, default_threads, kHardMaxThreads, caps.clamped);
  caps.open_archives = Resolve(open_archives, kDefaultMaxOpenArchives,
                               kHardMaxOpenArchives, caps.clamped);
  caps.active_archives = Resolve(active_archives, kDefaultMaxActiveArchives,
                                 kHardMaxActiveArchives, caps.clamped);
  if (caps.active_archives > caps.open_archives) {
    // Lowering the default to fit is expected and not reported.
    if (active_archives > 0) caps.clamped = true;
    caps.active_archives = caps.open_archives;
  }
  caps.inner_archives = Resolve(inner_archives, kDefaultMaxInnerArchives,
                                kHardMaxInnerArchives, caps.clamped);
  return caps;
}

}  // namespace fbme::internal
