// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Test helper (not a user tool) for the independent Python checker. Runs
// one request and writes the Manifest as JSON.
//
// Usage: fbme_locate_helper <mode> <out> <folder> <recursive 0|1>
//                           <ext,ext,...> <archive>...
//   mode "locate": locations mode; <out> is the JSON file.
//   mode "whole" / "chunked": callback mode; every delivered file is
//     written below the directory <out>, and the JSON goes to
//     <out>/manifest.json.
//   mode "folder": folder mode (one folder per archive) into <out>/files,
//     and the JSON goes to <out>/manifest.json.

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include "fbme/fbme.h"

int main(int argc, char** argv) {  // NOLINT(bugprone-exception-escape)
  if (argc < 7) {
    std::fprintf(stderr, "usage: %s mode out folder recursive exts zip...\n",
                 argv[0]);
    return 2;
  }
  const std::string mode = argv[1];
  const std::filesystem::path out = argv[2];
  fbme::Request req;
  // CAB inputs are named *.cab; everything else is a ZIP.
  const std::string first = argv[6];
  req.kind = first.size() > 4 && first.substr(first.size() - 4) == ".cab"
                 ? fbme::ArchiveKind::kCab
                 : fbme::ArchiveKind::kZip;
  req.folder = argv[3];
  req.recursive = std::string(argv[4]) == "1";
  std::vector<std::string> exts;
  std::stringstream list(argv[5]);
  for (std::string e; std::getline(list, e, ',');) {
    if (!e.empty()) exts.push_back(e);
  }
  req.match = fbme::Match::Ext(exts);
  for (int i = 6; i < argc; ++i) req.archives.emplace_back(argv[i]);

  std::filesystem::path json = out;
  std::mutex mutex;
  if (mode != "locate") {
    std::filesystem::create_directories(out);
    json = out / "manifest.json";
    const bool whole = mode == "whole";
    if (mode == "folder") {
      req.output = fbme::Output::ToFolder((out / "files").string());
    } else {
      req.output = fbme::Output::Callback(
          [&](const fbme::FileRecord& r, const fbme::Chunk& chunk) {
            const std::filesystem::path file =
                out / "files" /
                std::filesystem::path(
                    std::u8string(r.path.begin(), r.path.end()));
            std::lock_guard<std::mutex> lock(mutex);
            std::filesystem::create_directories(file.parent_path());
            std::ofstream f(
                file, std::ios::binary | (chunk.offset == 0 ? std::ios::trunc
                                                            : std::ios::app));
            f.write(reinterpret_cast<const char*>(chunk.data.data()),
                    static_cast<std::streamsize>(chunk.data.size()));
          },
          {.parallel = whole, .whole_file = whole, .chunk_size = 4096});
    }
  }

  fbme::Context ctx;
  const fbme::Manifest m = fbme::Extract(ctx, req);
  if (!m.status().ok()) return 3;
  return m.WriteJson(json.string()).ok() ? 0 : 4;
}
