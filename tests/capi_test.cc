// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include <cstring>
#include <string>

#include "gtest/gtest.h"

#include "fbme/fbme_c.h"

extern "C" int fbme_test_c_smoke(const char* zip_path, const char* folder,
                                 const char* extension);
extern "C" int fbme_test_c_callback(const char* zip_path, const char* extension,
                                    size_t* bytes);

namespace {

const std::string kZip =
    std::string(FBME_TESTDATA_DIR) + "/zip/infozip_deflate.zip";

TEST(CApiTest, SmokeFromC) {
  EXPECT_EQ(fbme_test_c_smoke(kZip.c_str(), "drivers/x64", ".sys"), 2);
  EXPECT_EQ(fbme_test_c_smoke(kZip.c_str(), "", "sys"), 5);
}

TEST(CApiTest, CallbackFromC) {
  size_t bytes = 0;
  EXPECT_EQ(fbme_test_c_callback(kZip.c_str(), ".sys", &bytes), 5);
  EXPECT_GT(bytes, 0u);
}

struct StopState {
  int calls = 0;
};

TEST(CApiTest, CallbackStopAllAndCancelToken) {
  fbme_context* ctx = nullptr;
  ASSERT_EQ(fbme_context_create(nullptr, &ctx), FBME_OK);
  const char* archives[] = {kZip.c_str(), kZip.c_str()};
  fbme_request req = {};
  req.size = sizeof(req);
  req.archives = archives;
  req.archive_count = 2;
  req.kind = FBME_KIND_ZIP;
  req.recursive = 1;
  req.output = FBME_OUTPUT_CALLBACK;
  req.callback_serial = 1;
  StopState state;
  req.callback_user = &state;
  req.callback = [](void* user, const fbme_file_record* r, const uint8_t*,
                    size_t size, uint64_t, int last) {
    ++static_cast<StopState*>(user)->calls;
    EXPECT_TRUE(last);
    EXPECT_EQ(size, r->uncompressed_size);
    return static_cast<int>(FBME_STOP_ALL);
  };
  fbme_manifest* m = nullptr;
  ASSERT_EQ(fbme_extract(ctx, &req, &m), FBME_OK);
  EXPECT_EQ(state.calls, 1);
  fbme_manifest_free(m);

  // A cancelled token: nothing is delivered.
  fbme_cancel_token* token = nullptr;
  ASSERT_EQ(fbme_cancel_token_create(&token), FBME_OK);
  fbme_cancel_token_cancel(token);
  req.cancel = token;
  state.calls = 0;
  ASSERT_EQ(fbme_extract(ctx, &req, &m), FBME_OK);
  EXPECT_EQ(state.calls, 0);
  fbme_file_record r = {};
  r.size = sizeof(r);
  ASSERT_EQ(fbme_manifest_get(m, 0, &r), FBME_OK);
  EXPECT_EQ(r.status, FBME_CANCELLED);
  fbme_manifest_free(m);
  fbme_cancel_token_destroy(token);

  // A callback output without a callback is invalid.
  req.cancel = nullptr;
  req.callback = nullptr;
  EXPECT_EQ(fbme_extract(ctx, &req, &m), FBME_INVALID_ARGUMENT);
  fbme_context_destroy(ctx);
}

TEST(CApiTest, RecordFieldsAndFind) {
  fbme_context* ctx = nullptr;
  ASSERT_EQ(fbme_context_create(nullptr, &ctx), FBME_OK);
  const char* archives[] = {kZip.c_str()};
  const char* exts[] = {".inf"};
  fbme_request req = {};
  req.size = sizeof(req);
  req.archives = archives;
  req.archive_count = 1;
  req.kind = FBME_KIND_ZIP;
  req.folder = "drivers/x64/";
  req.extensions = exts;
  req.extension_count = 1;
  req.recursive = 1;
  fbme_manifest* m = nullptr;
  ASSERT_EQ(fbme_extract(ctx, &req, &m), FBME_OK);
  ASSERT_EQ(fbme_manifest_count(m), 1u);

  fbme_file_record r = {};
  r.size = sizeof(r);
  ASSERT_EQ(fbme_manifest_get(m, 0, &r), FBME_OK);
  EXPECT_STREQ(r.path, "drivers/x64/NET.INF");
  EXPECT_STREQ(r.folder, "drivers/x64/");
  EXPECT_STREQ(r.name, "NET.INF");
  EXPECT_STREQ(r.extension, ".INF");
  EXPECT_EQ(r.uncompressed_size, 660u);
  EXPECT_EQ(r.location_kind, FBME_LOCATION_PHYSICAL_COMPRESSED);
  EXPECT_EQ(r.range_count, 1u);
  EXPECT_STREQ(fbme_status_name(r.status), "Ok");

  size_t index = 99;
  EXPECT_EQ(fbme_manifest_find(m, "drivers/x64/NET.INF", &index), FBME_OK);
  EXPECT_EQ(index, 0u);
  EXPECT_NE(fbme_manifest_find(m, "nope", &index), FBME_OK);

  // An older caller with a smaller struct gets only the fields it knows.
  struct OldRecord {
    uint32_t size;
    int32_t type;
    const char* path;
  } old = {sizeof(OldRecord), -1, nullptr};
  ASSERT_EQ(fbme_manifest_get(m, 0, reinterpret_cast<fbme_file_record*>(&old)),
            FBME_OK);
  EXPECT_STREQ(old.path, "drivers/x64/NET.INF");

  fbme_manifest_free(m);
  fbme_context_destroy(ctx);
}

TEST(CApiTest, RejectsBadArguments) {
  fbme_context* ctx = nullptr;
  ASSERT_EQ(fbme_context_create(nullptr, &ctx), FBME_OK);
  fbme_request req = {};
  req.size = sizeof(req);
  req.kind = 42;
  fbme_manifest* m = nullptr;
  EXPECT_EQ(fbme_extract(ctx, &req, &m), FBME_INVALID_ARGUMENT);
  EXPECT_EQ(fbme_extract(nullptr, &req, &m), FBME_INVALID_ARGUMENT);
  fbme_context_destroy(ctx);
  EXPECT_STREQ(fbme_version(), "0.5.0");
}

}  // namespace
