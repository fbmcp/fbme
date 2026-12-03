// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Mirror of fbme's C API (include/fbme/fbme_c.h). Field order and types match
// the C structs exactly; tests compare them against scripts/abi_probe.c.
using System.Runtime.InteropServices;

namespace Fbme;

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct FbmeContextOptionsNative
{
    public uint Size;
    public int Threads;
    public int MaxOpenArchives;
    public int MaxActiveArchives;
    public int MaxInnerArchives;
    public ulong MemoryBudget;
    public int MaxCpuPercent;
    public int MemoryBudgetPercent;
    public ulong MaxMemoryBudget;
    public byte* LicensePath;
    public byte* LicenseText;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct FbmeLicenseInfoNative
{
    public uint Size;
    public int State;
    public int Usable;
    public int InGrace;
    public int ExpiringSoon;
    public int Status;
    public int MaxMajor;
    public long ExpiresAt;
    public long GraceEndsAt;
    public fixed byte Customer[128];
    public fixed byte LicenseId[64];
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct FbmeRequestNative
{
    public uint Size;
    public byte** Archives;
    public nuint ArchiveCount;
    public ulong HintArchiveCount;
    public ulong HintTotalBytes;
    public ulong HintExpectedEntries;
    public int Kind;
    public byte* Folder;
    public byte** Extensions;
    public nuint ExtensionCount;
    public byte** Globs;
    public nuint GlobCount;
    public byte** PathGlobs;
    public nuint PathGlobCount;
    public int Recursive;
    public int CaseSensitive;
    public int Output;
    // fbme_chunk_fn: int (*)(void*, const fbme_file_record*, const uint8_t*, size_t, uint64_t, int)
    public nint Callback;
    public nint CallbackUser;
    public int CallbackSerial;
    public int CallbackWholeFile;
    public ulong ChunkSize;
    public int SkipCrcCheck;
    public int IoMode;
    public nint Cancel;
    public byte* OutputDir;
    public int FolderLayout;
    public int Overwrite;
    public int SkipTimestamps;
    public int SkipAttributes;
    public int Durable;
    public int InnerDetect;
    public byte* InnerFolder;
    public int InnerZipMode;
    public byte* Format;
    public byte* InnerFormat;
}

[StructLayout(LayoutKind.Sequential)]
internal struct FbmeByteRangeNative
{
    public ulong Offset;
    public ulong Length;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct FbmeFileRecordNative
{
    public uint Size;
    public int Type;
    public byte* Path;
    public byte* Folder;
    public byte* Name;
    public byte* Extension;
    public byte* SourceFile;
    public int ArchiveKind;
    public ulong UncompressedSize;
    public ulong CompressedSize;
    public uint Crc32;
    public int Method;
    public uint RawMethod;
    public long ModifiedTime;
    public int ModifiedTimeIsUtc;
    public uint Attributes;
    public uint UnixMode;
    public int IsEncrypted;
    public int Status;
    public long StatusDetail;
    public int LocationKind;
    public int DirectlyReadable;
    public FbmeByteRangeNative* Ranges;
    public nuint RangeCount;
    public byte* DiskPath;
    public ulong LogicalOffset;
    public int InnerKind;
    public byte* InnerArchive;
    public int InnerArchiveKind;
    public int InnerArchiveMethod;
    public ulong InnerArchiveSize;
    public int InnerArchiveLocationKind;
    public FbmeByteRangeNative* InnerArchiveRanges;
    public nuint InnerArchiveRangeCount;
    public ulong InnerArchiveLogicalOffset;
    public byte* Format;
    public byte* InnerArchiveFormat;
}

internal static unsafe partial class FbmeNative
{
    private const string Lib = FbmeLibrary.Name;

    static FbmeNative() => FbmeLibrary.Register();

    [LibraryImport(Lib)] internal static partial byte* fbme_version();
    [LibraryImport(Lib)] internal static partial byte* fbme_status_name(int status);
    [LibraryImport(Lib)] internal static partial int fbme_context_create(FbmeContextOptionsNative* options, out nint context);
    [LibraryImport(Lib)] internal static partial int fbme_context_license_info(nint context, FbmeLicenseInfoNative* info);
    [LibraryImport(Lib)] internal static partial int fbme_verify_license(byte* token, FbmeLicenseInfoNative* info);
    [LibraryImport(Lib)] internal static partial void fbme_context_destroy(nint context);
    [LibraryImport(Lib)] internal static partial int fbme_cancel_token_create(out nint token);
    [LibraryImport(Lib)] internal static partial void fbme_cancel_token_cancel(nint token);
    [LibraryImport(Lib)] internal static partial void fbme_cancel_token_destroy(nint token);
    [LibraryImport(Lib)] internal static partial int fbme_extract(nint context, FbmeRequestNative* request, out nint manifest);
    [LibraryImport(Lib)] internal static partial nuint fbme_manifest_count(nint manifest);
    [LibraryImport(Lib)] internal static partial int fbme_manifest_get(nint manifest, nuint index, FbmeFileRecordNative* record);
    [LibraryImport(Lib)] internal static partial int fbme_manifest_find(nint manifest, byte* path, out nuint index);
    [LibraryImport(Lib)] internal static partial int fbme_manifest_write_json(nint manifest, byte* path);
    [LibraryImport(Lib)] internal static partial int fbme_manifest_write_csv(nint manifest, byte* path);
    [LibraryImport(Lib)] internal static partial void fbme_manifest_free(nint manifest);

    internal static string Version() => Utf8Arena.Read(fbme_version());

    internal static string StatusName(int status) => Utf8Arena.Read(fbme_status_name(status));
}
