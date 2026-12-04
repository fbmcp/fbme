// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "src/license/license.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "gtest/gtest.h"

#include "fbme/fbme.h"
#include "fbme/fbme_c.h"
#include "src/license/ed25519_verify.h"

namespace fbme {
namespace {

std::vector<uint8_t> HexToBytes(std::string_view hex) {
  std::vector<uint8_t> out;
  out.reserve(hex.size() / 2);
  auto nibble = [](char c) -> uint8_t {
    if (c >= '0' && c <= '9') return static_cast<uint8_t>(c - '0');
    if (c >= 'a' && c <= 'f') return static_cast<uint8_t>(c - 'a' + 10);
    return static_cast<uint8_t>(c - 'A' + 10);
  };
  for (size_t i = 0; i + 1 < hex.size(); i += 2) {
    out.push_back(
        static_cast<uint8_t>((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
  }
  return out;
}

std::string ReadAll(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
}

LicenseState ParseStateName(std::string_view name) {
  if (name == "Valid") return LicenseState::kValid;
  if (name == "ExpiringSoon") return LicenseState::kExpiringSoon;
  if (name == "GracePeriod") return LicenseState::kGracePeriod;
  if (name == "Missing") return LicenseState::kMissing;
  if (name == "InvalidFormat") return LicenseState::kInvalidFormat;
  if (name == "UnknownKey") return LicenseState::kUnknownKey;
  if (name == "InvalidSignature") return LicenseState::kInvalidSignature;
  if (name == "WrongProduct") return LicenseState::kWrongProduct;
  if (name == "UnsupportedVersion") return LicenseState::kUnsupportedVersion;
  if (name == "Revoked") return LicenseState::kRevoked;
  if (name == "ClockSkew") return LicenseState::kClockSkew;
  if (name == "NotYetValid") return LicenseState::kNotYetValid;
  if (name == "Expired") return LicenseState::kExpired;
  ADD_FAILURE() << "Unknown LicenseState name: " << name;
  return LicenseState::kInvalidFormat;
}

std::string ExtractJsonStringField(std::string_view obj, std::string_view key) {
  const std::string needle = "\"" + std::string(key) + "\"";
  const size_t kpos = obj.find(needle);
  if (kpos == std::string_view::npos) return {};
  const size_t colon = obj.find(':', kpos + needle.size());
  if (colon == std::string_view::npos) return {};
  const size_t q1 = obj.find('"', colon + 1);
  if (q1 == std::string_view::npos) return {};
  const size_t q2 = obj.find('"', q1 + 1);
  if (q2 == std::string_view::npos) return {};
  return std::string(obj.substr(q1 + 1, q2 - q1 - 1));
}

int64_t ExtractJsonIntField(std::string_view obj, std::string_view key,
                            int64_t fallback) {
  const std::string needle = "\"" + std::string(key) + "\"";
  const size_t kpos = obj.find(needle);
  if (kpos == std::string_view::npos) return fallback;
  size_t pos = obj.find(':', kpos + needle.size());
  if (pos == std::string_view::npos) return fallback;
  ++pos;
  while (pos < obj.size() && (obj[pos] == ' ' || obj[pos] == '\t')) ++pos;
  if (pos >= obj.size() ||
      (obj[pos] != '-' && (obj[pos] < '0' || obj[pos] > '9'))) {
    return fallback;
  }
  bool neg = false;
  if (obj[pos] == '-') {
    neg = true;
    ++pos;
  }
  int64_t val = 0;
  while (pos < obj.size() && obj[pos] >= '0' && obj[pos] <= '9') {
    val = val * 10 + (obj[pos] - '0');
    ++pos;
  }
  return neg ? -val : val;
}

TEST(LicenseEd25519Test, Rfc8032Vectors) {
  struct Vec {
    const char* pub_hex;
    const char* msg_hex;
    const char* sig_hex;
  };
  static constexpr Vec kVecs[] = {
      {"d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "",
       "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
       "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"},
      {"3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
       "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
       "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"},
      {"fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025",
       "af82",
       "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac"
       "18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a"},
  };
  for (const Vec& v : kVecs) {
    const std::vector<uint8_t> pub = HexToBytes(v.pub_hex);
    const std::vector<uint8_t> msg = HexToBytes(v.msg_hex);
    const std::vector<uint8_t> sig = HexToBytes(v.sig_hex);
    ASSERT_EQ(pub.size(), 32u);
    ASSERT_EQ(sig.size(), 64u);
    EXPECT_TRUE(
        license::VerifyEd25519(msg.data(), msg.size(), sig.data(), pub.data()));

    std::vector<uint8_t> bad_sig = sig;
    bad_sig[10] ^= 0x01;
    EXPECT_FALSE(license::VerifyEd25519(msg.data(), msg.size(), bad_sig.data(),
                                        pub.data()));

    std::vector<uint8_t> non_canon_s = sig;
    non_canon_s[63] = 0xff;
    EXPECT_FALSE(license::VerifyEd25519(msg.data(), msg.size(),
                                        non_canon_s.data(), pub.data()));
  }
}

TEST(LicenseVectorsTest, MatchesAllGoldenVectors) {
  const std::string json = ReadAll(std::filesystem::path(FBME_TESTDATA_DIR) /
                                   "license/vectors.json");
  ASSERT_FALSE(json.empty());

  const std::string product = ExtractJsonStringField(json, "product");
  ASSERT_EQ(product, "fbme");
  const int current_major =
      static_cast<int>(ExtractJsonIntField(json, "currentMajor", 0));
  const int64_t now_unix = ExtractJsonIntField(json, "nowUnix", 0);
  const int64_t build_epoch = ExtractJsonIntField(json, "buildEpochUnix", 0);
  // The test key that signs the vectors, read from the vectors file. The
  // library never trusts it.
  const std::string test_kid = ExtractJsonStringField(json, "testKid");
  const std::vector<uint8_t> test_pub =
      HexToBytes(ExtractJsonStringField(json, "testPublicKeyHex"));
  ASSERT_EQ(test_pub.size(), 32u);
  license::PublicKeyEntry test_key{test_kid, {}};
  std::copy(test_pub.begin(), test_pub.end(), test_key.key.begin());
  const std::array<license::PublicKeyEntry, 1> test_keys = {test_key};
  const std::string revoked_jti = "lic_revoked_01";
  const std::array<std::string_view, 1> revoked = {revoked_jti};

  const size_t cases_pos = json.find("\"cases\"");
  ASSERT_NE(cases_pos, std::string::npos);
  const size_t arr_start = json.find('[', cases_pos);
  ASSERT_NE(arr_start, std::string::npos);

  int count = 0;
  size_t pos = arr_start + 1;
  while (true) {
    const size_t obj_start = json.find('{', pos);
    if (obj_start == std::string::npos) break;
    const size_t obj_end = json.find('}', obj_start);
    ASSERT_NE(obj_end, std::string::npos);
    const std::string_view obj(json.data() + obj_start,
                               obj_end - obj_start + 1);

    const std::string name = ExtractJsonStringField(obj, "name");
    const std::string token = ExtractJsonStringField(obj, "token");
    const std::string expected_str =
        ExtractJsonStringField(obj, "expectedState");
    const int major_override = static_cast<int>(
        ExtractJsonIntField(obj, "currentMajorOverride", current_major));
    const int64_t now_override =
        ExtractJsonIntField(obj, "nowUnixOverride", now_unix);

    const LicenseState expected = ParseStateName(expected_str);
    const license::VerifiedLicense res =
        license::VerifyToken(token, product, major_override, test_keys,
                             now_override, build_epoch, revoked);

    EXPECT_EQ(res.info.state, expected) << "vector=" << name;
    const bool expected_usable = (expected == LicenseState::kValid ||
                                  expected == LicenseState::kExpiringSoon ||
                                  expected == LicenseState::kGracePeriod);
    EXPECT_EQ(res.info.usable, expected_usable) << "vector=" << name;

    ++count;
    pos = obj_end + 1;
  }
  EXPECT_GE(count, 17);
}

TEST(LicenseContextTest, EnforcesOnExtractAndSupportsTextAndPath) {
  const std::string json = ReadAll(std::filesystem::path(FBME_TESTDATA_DIR) /
                                   "license/vectors.json");
  // Extract tokens from vectors.json.
  auto find_token = [&](std::string_view target_name) -> std::string {
    const std::string needle = "\"name\": \"" + std::string(target_name) + "\"";
    const size_t pos = json.find(needle);
    if (pos == std::string::npos) return {};
    const size_t end = json.find('}', pos);
    return ExtractJsonStringField(
        std::string_view(json.data() + pos, end - pos + 1), "token");
  };

  // The library trusts only real keys: the usable license is a real one
  // (FBME_LICENSE, set by tests/CMakeLists.txt), and the expired one is a real
  // license that expired in January 2026. A vector token, signed with fbmcp-l's
  // test key, is an unknown key here.
  const char* env_tok = std::getenv("FBME_LICENSE");
  const std::string valid_tok = env_tok != nullptr ? env_tok : "";
  const std::string expired_tok =
      ReadAll(std::filesystem::path(FBME_TESTDATA_DIR) / "license/expired.lic");
  const std::string wrong_prod_tok = find_token("wrong_product");
  ASSERT_FALSE(valid_tok.empty()) << "Set FBME_LICENSE to a real fbme license.";
  ASSERT_FALSE(expired_tok.empty());
  ASSERT_FALSE(wrong_prod_tok.empty());

  const std::string zip_path =
      std::string(FBME_TESTDATA_DIR) + "/zip/infozip_deflate.zip";
  Request req;
  req.archives = {zip_path};
  req.kind = ArchiveKind::kZip;

  // Missing file path -> kLicenseMissing.
  {
    ContextOptions opts;
    opts.license_path = "/nonexistent/fbme_missing.lic";
    Context ctx(opts);
    EXPECT_EQ(ctx.license_info().state, LicenseState::kMissing);
    EXPECT_EQ(ctx.license_status().code(), StatusCode::kLicenseMissing);
    Manifest m = Extract(ctx, req);
    EXPECT_EQ(m.status().code(), StatusCode::kLicenseMissing);
  }

  // Expired token -> kLicenseExpired.
  {
    ContextOptions opts;
    opts.license_text = expired_tok;
    Context ctx(opts);
    EXPECT_EQ(ctx.license_info().state, LicenseState::kExpired);
    EXPECT_EQ(ctx.license_status().code(), StatusCode::kLicenseExpired);
    Manifest m = Extract(ctx, req);
    EXPECT_EQ(m.status().code(), StatusCode::kLicenseExpired);
  }

  // Test-signed token -> kUnknownKey (kLicenseInvalid): no build trusts the
  // test key.
  {
    ContextOptions opts;
    opts.license_text = wrong_prod_tok;
    Context ctx(opts);
    EXPECT_EQ(ctx.license_info().state, LicenseState::kUnknownKey);
    EXPECT_EQ(ctx.license_status().code(), StatusCode::kLicenseInvalid);
    Manifest m = Extract(ctx, req);
    EXPECT_EQ(m.status().code(), StatusCode::kLicenseInvalid);
  }

  // Valid token via license_text -> succeeds.
  {
    ContextOptions opts;
    opts.license_text = valid_tok;
    Context ctx(opts);
    EXPECT_TRUE(ctx.license_info().usable);
    EXPECT_TRUE(ctx.license_status().ok());
    Manifest m = Extract(ctx, req);
    EXPECT_TRUE(m.status().ok());
    EXPECT_GT(m.size(), 0u);
  }

  // Valid token via license_path -> succeeds, plus C API check.
  {
    const std::filesystem::path lic_file =
        std::filesystem::temp_directory_path() /
        ("fbme_test_" + std::to_string(std::random_device{}()) + ".lic");
    {
      std::ofstream out(lic_file, std::ios::binary);
      out << valid_tok << '\n';
    }
    fbme_context_options copts = {};
    copts.size = sizeof(copts);
    const std::string lic_path_str = lic_file.string();
    copts.license_path = lic_path_str.c_str();
    fbme_context* cctx = nullptr;
    ASSERT_EQ(fbme_context_create(&copts, &cctx), FBME_OK);
    fbme_license_info info = {};
    info.size = sizeof(info);
    ASSERT_EQ(fbme_context_license_info(cctx, &info), FBME_OK);
    EXPECT_EQ(info.usable, 1);
    EXPECT_EQ(info.status, FBME_OK);
    EXPECT_GT(std::string(info.customer).size(), 0u);
    fbme_context_destroy(cctx);

    fbme_license_info vinfo = {};
    vinfo.size = sizeof(vinfo);
    ASSERT_EQ(fbme_verify_license(expired_tok.c_str(), &vinfo), FBME_OK);
    EXPECT_EQ(vinfo.usable, 0);
    EXPECT_EQ(vinfo.status, FBME_LICENSE_EXPIRED);

    std::error_code ec;
    std::filesystem::remove(lic_file, ec);
  }
}

}  // namespace
}  // namespace fbme
