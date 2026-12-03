<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Licensing

fbme needs a license token to run requests. Without a usable one, `Extract` returns an empty Manifest whose status is `kLicenseMissing`, `kLicenseInvalid` or `kLicenseExpired`, and the C API's `fbme_extract` returns the same code. The token format and the tool that issues tokens live in the separate repository fbmcp-l.

## The token

A token is one line of ASCII:

```text
FBM1.<base64url(payload JSON)>.<base64url(Ed25519 signature)>
```

The payload, decoded:

```json
{"v":1,"kid":"test-01","jti":"lic_valid_perpetual","product":"fbme",
 "customer":"Golden Test Customer","iat":1769000100,"nbf":1769000100,
 "exp":0,"warn_days":30,"grace_days":14,"max_major":1}
```

`exp` 0 means perpetual. `warn_days` and `grace_days` default to 30 and 14 when absent.

## Where fbme looks (`ResolveAndVerify`, `src/license/license.cc`)

The first source that is set wins:
1. `ContextOptions::license_text` (C: `license_text`): the token itself.
2. `ContextOptions::license_path` (C: `license_path`): a file holding it.
3. The `FBME_LICENSE` environment variable: the token.
4. The `FBME_LICENSE_FILE` environment variable: a file path.
5. A file named `fbme.lic`, tried in this order: the current folder; the folder of the fbme library; on macOS the folder of the executable; then `/etc/fbm/fbme.lic` (macOS, Linux) or `%ProgramData%\fbm\fbme.lic` (Windows).

License files larger than 16 KB are ignored. Leading and trailing whitespace is trimmed.

## How it is checked (`VerifyToken`)

The check runs once, when the Context is created. The checks run in this order, and the first failure decides the state:

| Check | State on failure |
|---|---|
| Three dot-separated parts, prefix `FBM1`, strict base64url, a 64-byte signature, a JSON payload with `v = 1` and all required fields | `kInvalidFormat` (or `kMissing` if empty) |
| `kid` names a public key compiled into fbme | `kUnknownKey` |
| The Ed25519 signature over `FBM1.<payload>` is valid (RFC 8032, `src/license/ed25519_verify.cc`) | `kInvalidSignature` |
| `jti` is not on the compiled-in revocation list | `kRevoked` |
| `product` is `"fbme"` | `kWrongProduct` |
| fbme's major version is at most `max_major` | `kUnsupportedVersion` |
| The clock is not more than one day before the build time or before `iat` | `kClockSkew` |
| Now is at or after `nbf` | `kNotYetValid` |
| Now is before `exp` + `grace_days` | `kExpired` |

A token that passes is `kValid`, `kExpiringSoon` (within `warn_days` of `exp`) or `kGracePeriod` (after `exp`, before the grace end). All three are usable.

Each `Extract` call then does one cheap check (`CheckCachedLicense`): if the token was usable and has an end date, it compares the clock with the grace end. So a long-running process stops working when its license runs out.

## Inspecting it

```cpp
fbme::LicenseInfo info = ctx.license_info();   // state, usable, expires_at, customer, ...
fbme::LicenseInfo other = fbme::VerifyLicense(token);  // any token, without a Context
```

In C: `fbme_context_license_info(ctx, &info)` and `fbme_verify_license(token, &info)` fill an `fbme_license_info`.

## Keys and builds

- Production public keys are generated into `src/license/pubkeys.generated.h` by fbmcp-l (`export-pubkeys`). In the current tree that list is empty.
- `FBME_ENABLE_TEST_LICENSE_KEY` adds the test key from `src/license/test_pubkeys.generated.h`. It defaults to the value of `FBME_BUILD_TESTS`.
- `FBME_BUILD_EPOCH` (CMake cache, default: the configure time) is the clock-skew floor.
- The tests take the `valid_perpetual` token from `testdata/license/vectors.json` and pass it to every test as `FBME_LICENSE` (`tests/CMakeLists.txt`). `tests/license_test.cc` checks all golden vectors and the RFC 8032 Ed25519 vectors.
