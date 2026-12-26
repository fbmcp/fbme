# Licensing and Integrity

`fbme` performs offline Ed25519 license verification when a `Context` is created and checks cached license validity on every `Extract()` call. It also provides runtime attestation (`fbme_attest`) and release package manifest signing/verification scripts.

## Token Format (`FBM1`)

Implemented in `src/license/license.cc` and `src/license/ed25519_verify.cc`:

- Format: `FBM1.<base64url(json_payload)>.<base64url(ed25519_signature)>` (64-byte signature over `"FBM1.<payload_b64>"`).
- Required JSON payload fields:
  - `v`: must be `1`
  - `kid`: non-blank key ID matching a compiled-in key in `src/license/pubkeys.generated.h`
  - `jti`: non-blank license ID (checked against `kRevokedJtis`)
  - `product`: must equal `"fbme"`
  - `customer`: non-blank customer name
  - `iat`: positive UTC Unix timestamp
  - `nbf`, `exp`, `warn_days` (default `30`), `grace_days` (default `14`), `max_major`: non-negative integers (`exp == 0` denotes a perpetual license; `kVersionMajor` must be `<= max_major`).
- Strict base64url decoding enforces zero trailing padding bits per RFC 4648 §3.5.
- Production public keys are stored XOR-masked at compile time (`BuildMaskedKeys`) and unmasked on demand; no build trusts `fbmcp-l`'s test keys.

## License Discovery Order

`license::ResolveAndVerify` (`src/license/license.cc`) checks sources in order, reading files up to `kMaxLicenseFileBytes = 16,384` bytes:

1. `ContextOptions::license_text` (raw `FBM1` token)
2. `ContextOptions::license_path` (UTF-8 file path)
3. `FBME_LICENSE` environment variable (raw token)
4. `FBME_LICENSE_FILE` environment variable (file path)
5. Standard `fbme.lic` file paths:
   - `./fbme.lic` (current working directory)
   - Directory containing the loaded `libfbme` shared library (`dladdr` on POSIX, `GetModuleHandleExW` on Windows)
   - Executable directory on macOS (`_NSGetExecutablePath`)
   - `/etc/fbm/fbme.lic` on POSIX, or `%ProgramData%\fbm\fbme.lic` on Windows

## License States and Clock-Skew Checks

| `LicenseState` | Usable | `StatusCode` | Meaning |
| --- | --- | --- | --- |
| `kValid` | Yes | `kOk` | Valid and outside warning/grace window |
| `kExpiringSoon` | Yes | `kOk` | Within `warn_days` of `exp` |
| `kGracePeriod` | Yes | `kOk` | Between `exp` and `exp + grace_days * 86400` |
| `kMissing` | No | `kLicenseMissing` | No token or file found |
| `kExpired` | No | `kLicenseExpired` | Current time `>= grace_end` |
| `kInvalidFormat` | No | `kLicenseInvalid` | Malformed token, base64url, JSON, or fields |
| `kUnknownKey` | No | `kLicenseInvalid` | `kid` not in compiled-in public keys |
| `kInvalidSignature` | No | `kLicenseInvalid` | Ed25519 signature verification failed |
| `kWrongProduct` | No | `kLicenseInvalid` | `product != "fbme"` |
| `kUnsupportedVersion` | No | `kLicenseInvalid` | `kVersionMajor > max_major` |
| `kRevoked` | No | `kLicenseInvalid` | `jti` listed in `RevokedJtis()` |
| `kClockSkew` | No | `kLicenseInvalid` | System clock is more than 86,400 s behind `FBME_BUILD_EPOCH` or `iat` |
| `kNotYetValid` | No | `kLicenseInvalid` | Current time `< nbf` |

`CheckCachedLicense` runs in O(1) at the start of every `fbme::Extract()` call and re-checks `CurrentUnixSeconds() >= cached.grace_end` for non-perpetual licenses.

## Runtime Attestation (`fbme_attest`)

`fbme_attest(const uint8_t nonce[32], uint8_t out_mac[64])` (`src/license/license.cc`):

1. Decodes a masked RFC 8032 Ed25519 self-test public key and signature and verifies both that the valid signature passes and that flipping 1 bit causes verification to fail.
2. Unmasks the first compiled-in production public key (`keys[0]`).
3. Computes SHA-512 over `"FBMATTEST1|fbme|<version>|<32-byte nonce>|<32-byte pubkey>"` into `out_mac`.

Host processes such as `fbmcp-w` use `fbme_attest` at startup to confirm that the loaded `libfbme` binary has intact crypto and expected key material.

## Release Manifest Signing (`FBMINT1`)

`scripts/sign-manifest.mjs` and `scripts/verify-manifest.mjs` (Node.js) sign and verify release directories using `INTEGRITY_SIGNING_KEY` (Ed25519 private key in PEM, 64-hex, base64url, or base64) and `INTEGRITY_KEY_ID` (default `ci-2026-01`):

- `sign-manifest.mjs`: hashes every file in `--dir` with SHA-512 (rejecting `.pdb` and `.dSYM/` debug artifacts), signs `FBMINT1.<base64url(payload)>`, and writes `integrity.json`.
- `verify-manifest.mjs`: verifies the Ed25519 signature, checks every listed file's size and SHA-512 digest, and runs a negative tamper check against a flipped signature byte.
