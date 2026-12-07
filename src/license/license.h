// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#ifndef FBME_SRC_LICENSE_LICENSE_H_
#define FBME_SRC_LICENSE_LICENSE_H_

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "fbme/fbme.h"
#include "src/license/pubkeys.generated.h"

namespace fbme::license {

struct VerifiedLicense {
  LicenseInfo info;
  int64_t exp = 0;
  int64_t grace_end = 0;
  bool initially_usable = false;
  Status initial_status;
};

// Returns the compiled-in production keys. No build trusts fbmcp-l's test keys.
std::vector<PublicKeyEntry> DefaultPublicKeys();

// Returns the compiled-in revoked license IDs.
std::span<const std::string_view> RevokedJtis();

// Returns the build-time UTC epoch floor (0 if unset).
int64_t BuildEpochUnix();

// Returns current UTC time in seconds since the Unix epoch.
int64_t CurrentUnixSeconds();

// Verifies an FBM1 license token against an explicit key set and clock.
VerifiedLicense VerifyToken(std::string_view token,
                            std::string_view expected_product,
                            int current_major,
                            std::span<const PublicKeyEntry> keys,
                            int64_t now_unix, int64_t build_epoch_unix,
                            std::span<const std::string_view> revoked_jtis);

// Discovers and verifies the active fbme license from ContextOptions,
// environment variables, or standard file paths.
VerifiedLicense ResolveAndVerify(std::string_view explicit_text,
                                 std::string_view explicit_path);

// O(1) runtime check called by fbme::Extract().
Status CheckCachedLicense(const VerifiedLicense& cached);

// Computes an integrity attestation digest binding runtime crypto self-tests,
// unmasked key material, library version, and caller nonce.
bool Attest(std::string_view version, const uint8_t nonce[32],
            uint8_t out_mac[64]);

}  // namespace fbme::license

#endif  // FBME_SRC_LICENSE_LICENSE_H_
