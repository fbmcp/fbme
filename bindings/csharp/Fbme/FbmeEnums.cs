// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Same values as the FBME_* constants in include/fbme/fbme_c.h.
namespace Fbme;

public enum FbmeStatus
{
    Ok = 0,
    InvalidArgument = 1,
    OutOfMemory = 2,
    Truncated = 3,
    BadSignature = 4,
    BadHuffmanTable = 5,
    CrcMismatch = 6,
    CabChecksumMismatch = 7,
    Unsupported = 8,
    Encrypted = 9,
    PathRejected = 10,
    LimitExceeded = 11,
    MissingCabinet = 12,
    SkippedKindMismatch = 13,
    NoInnerArchive = 14,
    DirectoryMismatch = 15,
    Cancelled = 16,
    Busy = 17,
    Io = 18,
    CorruptData = 19,
    AlreadyExists = 20,
    LicenseMissing = 21,
    LicenseInvalid = 22,
    LicenseExpired = 23,
}

public enum FbmeArchiveKind
{
    Zip = 0,
    Cab = 1,
    ZipWithCab = 2,
    CabWithZip = 3,
    CabWithCab = 4,
}

public enum FbmeOutputMode
{
    Locations = 0,
    Callback = 1,
    Folder = 2,
}

public enum FbmeFolderLayout
{
    PerArchive = 0,
    RelativeToFolder = 1,
    Flat = 2,
}

public enum FbmeOverwrite
{
    Replace = 0,
    Skip = 1,
    Error = 2,
    Rename = 3,
}

/// <summary>What a chunk callback tells fbme to do next.</summary>
public enum FbmeCallbackAction
{
    Continue = 0,
    SkipRestOfFile = 1,
    StopArchive = 2,
    StopAll = 3,
}

public enum FbmeInnerDetect
{
    ByExtension = 0,
    ByMagic = 1,
}

public enum FbmeInnerZipMode
{
    Stream = 0,
    Materialize = 1,
}

public enum FbmeIoMode
{
    Auto = 0,
    Read = 1,
    Map = 2,
}

public enum FbmeRecordType
{
    File = 0,
    Archive = 1,
}

public enum FbmeLocationKind
{
    None = 0,
    PhysicalRaw = 1,
    PhysicalCompressed = 2,
    PhysicalExtents = 3,
    LogicalInFolder = 4,
    Nested = 5,
}

/// <summary>The kind of archive a record comes from, as <c>archive_kind</c> reports it.</summary>
public enum FbmeRecordArchiveKind
{
    Unknown = 0,
    Zip = 1,
    Cab = 2,
    Other = 3,
}

/// <summary>Same values as <c>fbme::Method</c>.</summary>
public enum FbmeMethod
{
    Stored = 0,
    Deflate = 1,
    Deflate64 = 2,
    Bzip2 = 3,
    Lzma = 4,
    Zstd = 5,
    Xz = 6,
    Ppmd = 7,
    Aes = 8,
    Mszip = 9,
    Lzx = 10,
    Quantum = 11,
    Other = 12,
}
