// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

namespace Fbme;

/// <summary>License validation state reported by fbme (matches C FBME_LICENSE_STATE_*).</summary>
public enum FbmeLicenseState
{
    Valid = 0,
    ExpiringSoon = 1,
    GracePeriod = 2,
    Missing = 3,
    InvalidFormat = 4,
    UnknownKey = 5,
    InvalidSignature = 6,
    WrongProduct = 7,
    UnsupportedVersion = 8,
    Revoked = 9,
    ClockSkew = 10,
    NotYetValid = 11,
    Expired = 12,
}

/// <summary>License status details returned by fbme.</summary>
public sealed record FbmeLicenseInfo(
    FbmeLicenseState State,
    bool Usable,
    bool InGrace,
    bool ExpiringSoon,
    int Status,
    int MaxMajor,
    long ExpiresAt,
    long GraceEndsAt,
    string Customer,
    string LicenseId);
