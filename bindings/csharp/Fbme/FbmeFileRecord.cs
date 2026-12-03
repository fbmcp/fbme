// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

namespace Fbme;

/// <summary>A byte range in a file.</summary>
public readonly record struct FbmeByteRange(ulong Offset, ulong Length);

/// <summary>A managed copy of <c>fbme_file_record</c>. It stays valid after the manifest is freed.</summary>
public sealed record FbmeFileRecord
{
    public FbmeRecordType Type { get; init; }
    public string Path { get; init; } = "";
    public string Folder { get; init; } = "";
    public string Name { get; init; } = "";
    public string Extension { get; init; } = "";
    public string SourceFile { get; init; } = "";
    public FbmeRecordArchiveKind ArchiveKind { get; init; }
    public ulong UncompressedSize { get; init; }
    public ulong CompressedSize { get; init; }
    public uint Crc32 { get; init; }
    public FbmeMethod Method { get; init; }
    public uint RawMethod { get; init; }
    public long ModifiedTime { get; init; }
    public bool ModifiedTimeIsUtc { get; init; }
    public uint Attributes { get; init; }
    public uint UnixMode { get; init; }
    public bool IsEncrypted { get; init; }
    public FbmeStatus Status { get; init; }
    public long StatusDetail { get; init; }
    public FbmeLocationKind LocationKind { get; init; }
    public bool DirectlyReadable { get; init; }
    public IReadOnlyList<FbmeByteRange> Ranges { get; init; } = [];

    /// <summary>Folder output: where the file was written. "" if it was not.</summary>
    public string DiskPath { get; init; } = "";

    public ulong LogicalOffset { get; init; }
    public FbmeRecordArchiveKind InnerKind { get; init; }
    public string InnerArchive { get; init; } = "";
    public FbmeRecordArchiveKind InnerArchiveKind { get; init; }
    public FbmeMethod InnerArchiveMethod { get; init; }
    public ulong InnerArchiveSize { get; init; }
    public FbmeLocationKind InnerArchiveLocationKind { get; init; }
    public IReadOnlyList<FbmeByteRange> InnerArchiveRanges { get; init; } = [];
    public ulong InnerArchiveLogicalOffset { get; init; }
    public string Format { get; init; } = "";
    public string InnerArchiveFormat { get; init; } = "";

    public bool Ok => Status == FbmeStatus.Ok;

    internal static unsafe FbmeFileRecord From(FbmeFileRecordNative* r) => new()
    {
        Type = (FbmeRecordType)r->Type,
        Path = Utf8Arena.Read(r->Path),
        Folder = Utf8Arena.Read(r->Folder),
        Name = Utf8Arena.Read(r->Name),
        Extension = Utf8Arena.Read(r->Extension),
        SourceFile = Utf8Arena.Read(r->SourceFile),
        ArchiveKind = (FbmeRecordArchiveKind)r->ArchiveKind,
        UncompressedSize = r->UncompressedSize,
        CompressedSize = r->CompressedSize,
        Crc32 = r->Crc32,
        Method = (FbmeMethod)r->Method,
        RawMethod = r->RawMethod,
        ModifiedTime = r->ModifiedTime,
        ModifiedTimeIsUtc = r->ModifiedTimeIsUtc != 0,
        Attributes = r->Attributes,
        UnixMode = r->UnixMode,
        IsEncrypted = r->IsEncrypted != 0,
        Status = (FbmeStatus)r->Status,
        StatusDetail = r->StatusDetail,
        LocationKind = (FbmeLocationKind)r->LocationKind,
        DirectlyReadable = r->DirectlyReadable != 0,
        Ranges = CopyRanges(r->Ranges, r->RangeCount),
        DiskPath = Utf8Arena.Read(r->DiskPath),
        LogicalOffset = r->LogicalOffset,
        InnerKind = (FbmeRecordArchiveKind)r->InnerKind,
        InnerArchive = Utf8Arena.Read(r->InnerArchive),
        InnerArchiveKind = (FbmeRecordArchiveKind)r->InnerArchiveKind,
        InnerArchiveMethod = (FbmeMethod)r->InnerArchiveMethod,
        InnerArchiveSize = r->InnerArchiveSize,
        InnerArchiveLocationKind = (FbmeLocationKind)r->InnerArchiveLocationKind,
        InnerArchiveRanges = CopyRanges(r->InnerArchiveRanges, r->InnerArchiveRangeCount),
        InnerArchiveLogicalOffset = r->InnerArchiveLogicalOffset,
        Format = Utf8Arena.Read(r->Format),
        InnerArchiveFormat = Utf8Arena.Read(r->InnerArchiveFormat),
    };

    private static unsafe FbmeByteRange[] CopyRanges(FbmeByteRangeNative* ranges, nuint count)
    {
        if (ranges is null || count == 0)
        {
            return [];
        }
        var result = new FbmeByteRange[checked((int)count)];
        for (int i = 0; i < result.Length; i++)
        {
            result[i] = new FbmeByteRange(ranges[i].Offset, ranges[i].Length);
        }
        return result;
    }
}
