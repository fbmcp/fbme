// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// End-to-end tests of Output::ToFolder for kind kZip: layouts, overwrite
// policies, collisions, unsafe names, failures that must leave no file
// behind, time stamps, permissions, big files and determinism.

#include <sys/stat.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "gtest/gtest.h"
#include "tests/zip_builder.h"

#include "fbme/fbme.h"
#include "fbme/fbme_c.h"
#include "src/engine/out_path.h"
#include "src/platform/out_file.h"

namespace fbme {
namespace {

namespace fs = std::filesystem;
using testing::ZipBuilder;
using testing::ZipEntrySpec;

std::string Random(size_t n, uint32_t seed) {
  std::mt19937 rng(seed);
  std::string s(n, '\0');
  for (char& c : s) c = static_cast<char>('a' + rng() % 8);
  return s;
}

std::string ReadFile(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void WriteFile(const fs::path& p, const std::string& data) {
  fs::create_directories(p.parent_path());
  std::ofstream(p, std::ios::binary) << data;
}

// Modification time (Unix seconds) and mode bits of a file on disk.
struct DiskStat {
  int64_t mtime = 0;
  unsigned mode = 0;
};

// Returns false if `p` cannot be read. Windows keeps no Unix mode bits, so
// `mode` is only meaningful on POSIX.
bool StatFile(const fs::path& p, DiskStat* out) {
#if defined(_WIN32)
  struct _stat64 st;
  if (_wstat64(p.c_str(), &st) != 0) return false;
#else
  struct stat st;
  if (stat(p.c_str(), &st) != 0) return false;
#endif
  out->mtime = static_cast<int64_t>(st.st_mtime);
  out->mode = static_cast<unsigned>(st.st_mode);
  return true;
}

// Every regular file below `root`, as '/'-separated relative paths.
std::map<std::string, std::string> Tree(const fs::path& root) {
  std::map<std::string, std::string> out;
  for (const auto& e : fs::recursive_directory_iterator(root)) {
    if (e.is_regular_file()) {
      out[fs::relative(e.path(), root).generic_string()] = ReadFile(e.path());
    }
  }
  return out;
}

// `p` in a form std::filesystem can use even past MAX_PATH. On Windows that
// is the "\\?\" form; elsewhere `p` is returned as it is.
fs::path LongPath(const fs::path& p) {
#if defined(_WIN32)
  return fs::path(L"\\\\?\\" + fs::absolute(p).make_preferred().wstring());
#else
  return p;
#endif
}

class ExtractFolderTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    root_ = fs::temp_directory_path() / "fbme_folder_test" / info->name();
    fs::remove_all(LongPath(root_));
    fs::create_directories(root_);
    out_ = root_ / "out";
  }
  void TearDown() override {
    // Read-only files from permission tests must be deletable.
    // Some tests leave paths longer than MAX_PATH. Step with an error code:
    // a range-for would throw from operator++.
    const fs::path root = LongPath(root_);
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end;
         it.increment(ec)) {
      fs::permissions(it->path(), fs::perms::owner_all, fs::perm_options::add,
                      ec);
      ec.clear();  // Keep walking even if one file refused.
    }
    fs::remove_all(root, ec);
  }

  Manifest Run(const std::vector<std::vector<uint8_t>*>& zips,
               std::vector<std::string> names, FolderOptions options = {},
               std::string folder = "", Match match = Match()) {
    Request req;
    for (size_t i = 0; i < zips.size(); ++i) {
      req.archives.push_back(ArchiveInput::FromMemory(names[i], *zips[i]));
    }
    req.folder = std::move(folder);
    req.match = std::move(match);
    req.output = Output::ToFolder(out_.string(), options);
    return Extract(ctx_, req);
  }

  Context ctx_;
  fs::path root_;
  fs::path out_;
};

TEST_F(ExtractFolderTest, PerArchiveLayoutWritesExactlyTheMatches) {
  const std::vector<ZipEntrySpec> files = {
      {.name = "drivers/x64/net.sys", .data = Random(5000, 1)},
      {.name = "drivers/x64/sub/disk.sys",
       .data = Random(300000, 2),
       .method = 8},
      {.name = "drivers/x64/empty.sys", .data = ""},
      {.name = "drivers/x64/d64.sys", .data = Random(90000, 3), .method = 9},
      {.name = "drivers/x64/readme.txt", .data = "no"},
      {.name = "other/net.sys", .data = "no"},
  };
  std::vector<uint8_t> zip = ZipBuilder::Build(files);
  const Manifest m =
      Run({&zip}, {"/in/setup.zip"}, {}, "drivers/x64", Match::Ext({".sys"}));
  ASSERT_TRUE(m.status().ok());
  ASSERT_EQ(m.size(), 4u);
  const std::string root =
      fs::absolute(out_).lexically_normal().generic_string();
  for (const FileRecord& r : m) {
    EXPECT_TRUE(r.status.ok())
        << r.path << " " << StatusCodeName(r.status.code());
    EXPECT_EQ(r.disk_path.substr(0, root.size()), root) << r.disk_path;
  }
  const auto tree = Tree(out_);
  const std::map<std::string, std::string> expected = {
      {"setup/net.sys", files[0].data},
      {"setup/sub/disk.sys", files[1].data},
      {"setup/empty.sys", ""},
      {"setup/d64.sys", files[3].data},
  };
  EXPECT_EQ(tree, expected);
  EXPECT_EQ(m.Find("drivers/x64/sub/disk.sys")->disk_path,
            root + "/setup/sub/disk.sys");
  EXPECT_NE(m.ToJson().find("\"disk_path\":"), std::string::npos);
}

TEST_F(ExtractFolderTest, SameArchiveNamesGetNumberedFolders) {
  std::vector<uint8_t> a = ZipBuilder::Build({{.name = "x.sys", .data = "a"}});
  std::vector<uint8_t> b = ZipBuilder::Build({{.name = "x.sys", .data = "b"}});
  std::vector<uint8_t> c = ZipBuilder::Build({{.name = "x.sys", .data = "c"}});
  const Manifest m = Run({&a, &b, &c}, {"/1/pkg.zip", "/2/PKG.zip", "/3/pkg"});
  ASSERT_EQ(m.Summary().files_ok, 3u);
  const std::map<std::string, std::string> expected = {
      {"pkg/x.sys", "a"}, {"PKG (1)/x.sys", "b"}, {"pkg (2)/x.sys", "c"}};
  EXPECT_EQ(Tree(out_), expected);
}

TEST_F(ExtractFolderTest, RelativeToFolderFirstFileWins) {
  std::vector<uint8_t> a = ZipBuilder::Build({
      {.name = "d/x.sys", .data = "a"},
      {.name = "d/sub/y.sys", .data = "ay"},
  });
  std::vector<uint8_t> b = ZipBuilder::Build({
      {.name = "d/X.SYS", .data = "b"},
      {.name = "d/z.sys", .data = "bz"},
  });
  FolderOptions o;
  o.layout = FolderLayout::kRelativeToFolder;
  const Manifest m = Run({&a, &b}, {"a.zip", "b.zip"}, o, "d");
  const std::map<std::string, std::string> expected = {
      {"x.sys", "a"}, {"sub/y.sys", "ay"}, {"z.sys", "bz"}};
  EXPECT_EQ(Tree(out_), expected);
  const FileRecord* dup = m.ForArchive("b.zip").data();
  EXPECT_EQ(dup->status, Status(StatusCode::kAlreadyExists, 1));
  EXPECT_TRUE(dup->disk_path.empty());
}

TEST_F(ExtractFolderTest, FlatLayoutRenamesCollisions) {
  std::vector<uint8_t> zip = ZipBuilder::Build({
      {.name = "a/net.sys", .data = "1"},
      {.name = "b/net.sys", .data = "2"},
      {.name = "c/NET.sys", .data = "3"},
      {.name = "d/net (1).sys", .data = "4"},
  });
  FolderOptions o;
  o.layout = FolderLayout::kFlat;
  const Manifest m = Run({&zip}, {"z.zip"}, o);
  EXPECT_EQ(m.Summary().files_ok, 4u);
  const std::map<std::string, std::string> expected = {
      {"net.sys", "1"},
      {"net (1).sys", "2"},
      {"NET (2).sys", "3"},
      {"net (1) (1).sys", "4"}};
  EXPECT_EQ(Tree(out_), expected);
}

TEST_F(ExtractFolderTest, UnsafeNamesAreRejected) {
  std::vector<uint8_t> zip = ZipBuilder::Build({
      {.name = "../evil.sys", .data = "x"},
      {.name = "a/../../evil2.sys", .data = "x"},
      {.name = "/abs/ok.sys", .data = "fine"},
      {.name = "a\\..\\..\\evil3.sys", .data = "x"},
      {.name = "./dot/ok2.sys", .data = "fine2"},
  });
  FolderOptions o;
  o.layout = FolderLayout::kRelativeToFolder;
  const Manifest m = Run({&zip}, {"z.zip"}, o);
  EXPECT_EQ(m.Find("../evil.sys")->status.code(), StatusCode::kPathRejected);
  EXPECT_EQ(m.Find("a/../../evil2.sys")->status.code(),
            StatusCode::kPathRejected);
  EXPECT_EQ(m.Find("a/../../evil3.sys")->status.code(),
            StatusCode::kPathRejected);
  const std::map<std::string, std::string> expected = {
      {"abs/ok.sys", "fine"}, {"dot/ok2.sys", "fine2"}};
  EXPECT_EQ(Tree(out_), expected);
  EXPECT_FALSE(fs::exists(root_ / "evil.sys"));
  EXPECT_FALSE(fs::exists(root_ / "evil2.sys"));
}

// Paths longer than MAX_PATH (260) work, and names Windows reserves
// (devices, trailing dots) are refused there but written elsewhere.
TEST_F(ExtractFolderTest, LongPathsAndWindowsNames) {
  std::string deep;
  for (char c : std::string("abcdef")) deep += std::string(60, c) + "/";
  std::vector<uint8_t> zip = ZipBuilder::Build({
      {.name = deep + "long.sys", .data = "far down"},
      {.name = "CON.sys", .data = "device"},
      {.name = "dir/nul", .data = "device"},
      {.name = "trailing.", .data = "dot"},
  });
  FolderOptions o;
  o.layout = FolderLayout::kRelativeToFolder;
  const Manifest m = Run({&zip}, {"z.zip"}, o);
  const FileRecord* longest = m.Find(deep + "long.sys");
  ASSERT_NE(longest, nullptr);
  ASSERT_TRUE(longest->status.ok()) << StatusCodeName(longest->status.code());
  EXPECT_GT(longest->disk_path.size(), 360u);
  fs::path on_disk = std::string(longest->disk_path);
#if defined(_WIN32)
  // std::filesystem needs the long-path form itself.
  on_disk = LongPath(on_disk);
#endif
  EXPECT_EQ(fs::file_size(on_disk), 8u);
  for (const char* name : {"CON.sys", "dir/nul", "trailing."}) {
    EXPECT_EQ(m.Find(name)->status.code(), internal::kWindowsPathRules
                                               ? StatusCode::kPathRejected
                                               : StatusCode::kOk)
        << name;
  }
}

TEST_F(ExtractFolderTest, FileInTheWayOfAFolder) {
  std::vector<uint8_t> zip = ZipBuilder::Build({
      {.name = "a/b", .data = "file"},
      {.name = "a/B/c.sys", .data = "under"},
  });
  FolderOptions o;
  o.layout = FolderLayout::kRelativeToFolder;
  const Manifest m = Run({&zip}, {"z.zip"}, o);
  EXPECT_TRUE(m.Find("a/b")->status.ok());
  EXPECT_EQ(m.Find("a/B/c.sys")->status, Status(StatusCode::kAlreadyExists, 2));
}

TEST_F(ExtractFolderTest, OverwritePolicies) {
  std::vector<uint8_t> zip = ZipBuilder::Build({
      {.name = "x.sys", .data = "new"},
      {.name = "y.sys", .data = "new y"},
  });
  FolderOptions o;
  o.layout = FolderLayout::kRelativeToFolder;

  WriteFile(out_ / "x.sys", "old");
  o.overwrite = Overwrite::kSkip;
  Manifest m = Run({&zip}, {"z.zip"}, o);
  EXPECT_EQ(m.Find("x.sys")->status, Status(StatusCode::kAlreadyExists, 0));
  EXPECT_FALSE(m.Find("x.sys")->disk_path.empty());
  EXPECT_TRUE(m.Find("y.sys")->status.ok());
  EXPECT_EQ(ReadFile(out_ / "x.sys"), "old");

  o.overwrite = Overwrite::kRename;
  m = Run({&zip}, {"z.zip"}, o);
  EXPECT_TRUE(m.Find("x.sys")->status.ok());
  EXPECT_EQ(ReadFile(out_ / "x (1).sys"), "new");
  EXPECT_EQ(ReadFile(out_ / "y (1).sys"), "new y");
  EXPECT_NE(m.Find("x.sys")->disk_path.find("x (1).sys"), std::string::npos);

  // A read-only file and a link are replaced, never written through.
  fs::permissions(out_ / "x.sys", fs::perms::owner_read);
  const fs::path outside = root_ / "outside.txt";
  WriteFile(outside, "keep");
  fs::remove(out_ / "y.sys");
  fs::create_symlink(outside, out_ / "y.sys");
  o.overwrite = Overwrite::kOverwrite;
  m = Run({&zip}, {"z.zip"}, o);
  EXPECT_EQ(m.Summary().files_ok, 2u);
  EXPECT_EQ(ReadFile(out_ / "x.sys"), "new");
  EXPECT_FALSE(fs::is_symlink(out_ / "y.sys"));
  EXPECT_EQ(ReadFile(out_ / "y.sys"), "new y");
  EXPECT_EQ(ReadFile(outside), "keep");
}

TEST_F(ExtractFolderTest, ErrorPolicyStopsTheRequest) {
  std::vector<ZipEntrySpec> files;
  files.reserve(200);
  for (int i = 0; i < 200; ++i) {
    files.push_back({.name = "f" + std::to_string(i) + ".sys",
                     .data = Random(2000, static_cast<uint32_t>(i))});
  }
  std::vector<uint8_t> zip = ZipBuilder::Build(files);
  WriteFile(out_ / "f0.sys", "old");
  FolderOptions o;
  o.layout = FolderLayout::kRelativeToFolder;
  o.overwrite = Overwrite::kError;
  const Manifest m = Run({&zip}, {"z.zip"}, o);
  EXPECT_EQ(m.Find("f0.sys")->status, Status(StatusCode::kAlreadyExists, 0));
  size_t cancelled = 0;
  for (const FileRecord& r : m) {
    if (r.status.code() == StatusCode::kCancelled) {
      ++cancelled;
      EXPECT_FALSE(fs::exists(out_ / std::string(r.path)));
      EXPECT_TRUE(r.disk_path.empty());
    }
  }
  EXPECT_GT(cancelled, 0u);
  EXPECT_EQ(ReadFile(out_ / "f0.sys"), "old");
}

TEST_F(ExtractFolderTest, FailedFilesLeaveNothingBehind) {
  std::vector<uint8_t> zip = ZipBuilder::Build({
      {.name = "bad_crc.bin",
       .data = Random(100000, 4),
       .method = 8,
       .crc_xor = 1},
      {.name = "bad_stored.bin", .data = Random(1000, 5), .crc_xor = 1},
      {.name = "short.bin",
       .data = Random(1000, 6),
       .method = 8,
       .declared_size = 2000},
      {.name = "good.bin", .data = "ok"},
  });
  FolderOptions o;
  o.layout = FolderLayout::kRelativeToFolder;
  const Manifest m = Run({&zip}, {"z.zip"}, o);
  EXPECT_EQ(m.Find("bad_crc.bin")->status.code(), StatusCode::kCrcMismatch);
  EXPECT_EQ(m.Find("bad_stored.bin")->status.code(), StatusCode::kCrcMismatch);
  EXPECT_FALSE(m.Find("short.bin")->status.ok());
  for (const FileRecord& r : m) {
    if (!r.status.ok()) EXPECT_TRUE(r.disk_path.empty()) << r.path;
  }
  const std::map<std::string, std::string> expected = {{"good.bin", "ok"}};
  EXPECT_EQ(Tree(out_), expected);
}

TEST_F(ExtractFolderTest, CancelledRequestWritesNothing) {
  std::vector<uint8_t> zip =
      ZipBuilder::Build({{.name = "a.bin", .data = "x"}});
  Request req;
  req.archives = {ArchiveInput::FromMemory("z.zip", zip)};
  req.output = Output::ToFolder(out_.string());
  req.cancel.Cancel();
  const Manifest m = Extract(ctx_, req);
  EXPECT_TRUE(Tree(out_).empty());
}

TEST_F(ExtractFolderTest, TimestampsAndPermissions) {
  const int64_t utc = 1700000000;
  const uint16_t dos_date = (44 << 9) | (1 << 5) | 15;  // 2024-01-15.
  const uint16_t dos_time = (8 << 11) | (0 << 5) | 0;   // 08:00:00.
  std::vector<uint8_t> zip = ZipBuilder::Build({
      {.name = "utc.bin", .data = "u", .unix_mtime = utc, .unix_mode = 0100755},
      {.name = "dos.bin",
       .data = "d",
       .unix_mode = 0104600,
       .dos_date = dos_date,
       .dos_time = dos_time},
  });
  FolderOptions o;
  o.layout = FolderLayout::kRelativeToFolder;
  const Manifest m = Run({&zip}, {"z.zip"}, o);
  ASSERT_EQ(m.Summary().files_ok, 2u);

  DiskStat st;
  ASSERT_TRUE(StatFile(out_ / "utc.bin", &st));
  EXPECT_EQ(st.mtime, utc);
#if !defined(_WIN32)
  EXPECT_EQ(st.mode & 07777, 0755u);
#endif
  ASSERT_TRUE(StatFile(out_ / "dos.bin", &st));
#if !defined(_WIN32)
  // The setuid bit is never set.
  EXPECT_EQ(st.mode & 07777, 0600u);
#endif
  std::tm tm = {};
  tm.tm_year = 124;
  tm.tm_mon = 0;
  tm.tm_mday = 15;
  tm.tm_hour = 8;
  tm.tm_isdst = -1;
  EXPECT_EQ(st.mtime, static_cast<int64_t>(mktime(&tm)));

  fs::remove_all(out_);
  o.keep_timestamps = false;
  o.keep_attributes = false;
  Run({&zip}, {"z.zip"}, o);
  ASSERT_TRUE(StatFile(out_ / "utc.bin", &st));
  EXPECT_NE(st.mtime, utc);
#if !defined(_WIN32)
  EXPECT_NE(st.mode & 0111, 0111u);
#endif
}

TEST_F(ExtractFolderTest, BigFilesFromDiskInEveryIoMode) {
  // Bigger than one 4 MB piece, so it is streamed and written in pieces.
  std::string big = Random(9 << 20, 7);
  for (size_t i = 0; i < big.size(); i += 4096) big[i] = static_cast<char>(i);
  std::vector<uint8_t> zip = ZipBuilder::Build({
      {.name = "big.bin", .data = big, .method = 8},
      {.name = "big_stored.bin", .data = big.substr(0, 6 << 20)},
      {.name = "small.bin", .data = "s", .method = 8},
  });
  const fs::path zip_path = root_ / "big.zip";
  std::ofstream(zip_path, std::ios::binary)
      .write(reinterpret_cast<const char*>(zip.data()),
             static_cast<std::streamsize>(zip.size()));
  for (const IoMode mode : {IoMode::kRead, IoMode::kMap, IoMode::kAuto}) {
    fs::remove_all(out_);
    Request req;
    req.archives = {zip_path.string()};
    req.io.mode = mode;
    req.output = Output::ToFolder(out_.string());
    const Manifest m = Extract(ctx_, req);
    ASSERT_EQ(m.Summary().files_ok, 3u) << static_cast<int>(mode);
    EXPECT_EQ(ReadFile(out_ / "big" / "big.bin"), big);
    EXPECT_EQ(ReadFile(out_ / "big" / "big_stored.bin"),
              big.substr(0, 6 << 20));
  }
}

TEST_F(ExtractFolderTest, TotalOutputLimit) {
  std::vector<uint8_t> zip = ZipBuilder::Build({
      {.name = "a.bin", .data = std::string(1000, 'a')},
      {.name = "b.bin", .data = std::string(1000, 'b')},
  });
  Request req;
  req.archives = {ArchiveInput::FromMemory("z.zip", zip)};
  req.limits.max_total_output = 1500;
  FolderOptions o;
  o.layout = FolderLayout::kFlat;
  req.output = Output::ToFolder(out_.string(), o);
  const Manifest m = Extract(ctx_, req);
  EXPECT_EQ(m.Summary().files_ok, 1u);
  EXPECT_EQ(m.Find("b.bin")->status, Status(StatusCode::kLimitExceeded, 4));
  EXPECT_EQ(Tree(out_).size(), 1u);
}

TEST_F(ExtractFolderTest, ManifestIsTheSameOnEveryRun) {
  std::vector<std::vector<uint8_t>> zips;
  for (int z = 0; z < 6; ++z) {
    std::vector<ZipEntrySpec> files;
    files.reserve(120);
    for (int i = 0; i < 120; ++i) {
      // Many collisions across archives in the flat layout.
      files.push_back({.name = "d" + std::to_string(i % 7) + "/f" +
                               std::to_string(i % 40) + ".sys",
                       .data = Random(500 + 37 * i, z * 1000 + i),
                       .method = static_cast<uint16_t>(i % 2 ? 8 : 0)});
    }
    zips.push_back(ZipBuilder::Build(files));
  }
  FolderOptions o;
  o.layout = FolderLayout::kFlat;
  std::vector<std::string> json(10);
  std::vector<std::thread> threads;
  threads.reserve(10);
  for (int run = 0; run < 10; ++run) {
    threads.emplace_back([&, run] {
      Request req;
      for (int z = 0; z < 6; ++z) {
        req.archives.push_back(ArchiveInput::FromMemory(
            "z" + std::to_string(z) + ".zip", zips[z]));
      }
      const fs::path dir = root_ / ("run" + std::to_string(run));
      req.output = Output::ToFolder(dir.string(), o);
      std::string j = Extract(ctx_, req).ToJson();
      // The runs differ only in their output folder.
      const std::string from =
          fs::absolute(dir).lexically_normal().generic_string();
      for (size_t p = j.find(from); p != std::string::npos;
           p = j.find(from, p)) {
        j.replace(p, from.size(), "ROOT");
      }
      json[run] = j;
    });
  }
  for (std::thread& t : threads) t.join();
  for (int run = 1; run < 10; ++run) EXPECT_EQ(json[run], json[0]) << run;
  EXPECT_EQ(Tree(root_ / "run0").size(), 6u * 120u);
}

TEST_F(ExtractFolderTest, InvalidRequests) {
  Request req;
  req.output = Output::ToFolder("");
  EXPECT_EQ(Extract(ctx_, req).status().code(), StatusCode::kInvalidArgument);
  WriteFile(root_ / "file", "x");
  req.output = Output::ToFolder((root_ / "file" / "sub").string());
  EXPECT_EQ(Extract(ctx_, req).status().code(), StatusCode::kIo);
}

TEST_F(ExtractFolderTest, LinkedFolderIsNotFollowed) {
  const fs::path elsewhere = root_ / "elsewhere";
  fs::create_directories(elsewhere);
  fs::create_directories(out_);
  fs::create_directory_symlink(elsewhere, out_ / "z");
  std::vector<uint8_t> zip =
      ZipBuilder::Build({{.name = "a.sys", .data = "x"}});
  const Manifest m = Run({&zip}, {"z.zip"});
  EXPECT_EQ(m.Find("a.sys")->status, Status(StatusCode::kAlreadyExists, 2));
  EXPECT_TRUE(fs::is_empty(elsewhere));
}

TEST_F(ExtractFolderTest, FromC) {
  std::vector<uint8_t> zip =
      ZipBuilder::Build({{.name = "a/b.sys", .data = "c"}});
  const fs::path zip_path = root_ / "c.zip";
  std::ofstream(zip_path, std::ios::binary)
      .write(reinterpret_cast<const char*>(zip.data()),
             static_cast<std::streamsize>(zip.size()));
  fbme_context* ctx = nullptr;
  ASSERT_EQ(fbme_context_create(nullptr, &ctx), FBME_OK);
  const std::string path = zip_path.string();
  const std::string dir = out_.string();
  const char* archives[] = {path.c_str()};
  fbme_request req = {};
  req.size = sizeof(req);
  req.archives = archives;
  req.archive_count = 1;
  req.output = FBME_OUTPUT_FOLDER;
  req.output_dir = dir.c_str();
  req.folder_layout = FBME_LAYOUT_FLAT;
  req.recursive = 1;
  fbme_manifest* m = nullptr;
  ASSERT_EQ(fbme_extract(ctx, &req, &m), FBME_OK);
  ASSERT_EQ(fbme_manifest_count(m), 1u);
  fbme_file_record r = {};
  r.size = sizeof(r);
  ASSERT_EQ(fbme_manifest_get(m, 0, &r), FBME_OK);
  EXPECT_EQ(r.status, FBME_OK);
  EXPECT_EQ(ReadFile(r.disk_path), "c");
  EXPECT_STREQ(fbme_status_name(FBME_ALREADY_EXISTS), "AlreadyExists");
  fbme_manifest_free(m);

  req.output_dir = nullptr;
  EXPECT_EQ(fbme_extract(ctx, &req, &m), FBME_INVALID_ARGUMENT);
  req.output_dir = dir.c_str();
  req.overwrite = 7;
  EXPECT_EQ(fbme_extract(ctx, &req, &m), FBME_INVALID_ARGUMENT);
  fbme_context_destroy(ctx);
}

}  // namespace
}  // namespace fbme
