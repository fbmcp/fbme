// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using System.Runtime.CompilerServices;
using System.Runtime.ExceptionServices;
using System.Runtime.InteropServices;

namespace Fbme;

/// <summary>Context settings. Zero means the fbme default.</summary>
public sealed record FbmeContextOptions
{
    public int Threads { get; init; }
    public int MaxOpenArchives { get; init; }
    public int MaxActiveArchives { get; init; }
    public int MaxInnerArchives { get; init; }
    public ulong MemoryBudget { get; init; }

    /// <summary>1-100; 0 means no limit.</summary>
    public int MaxCpuPercent { get; init; }

    /// <summary>When MemoryBudget is 0: share of RAM, 1-100; 0 means 75.</summary>
    public int MemoryBudgetPercent { get; init; }

    /// <summary>When MemoryBudget is 0: upper bound of the budget; 0 means 16 GB.</summary>
    public ulong MaxMemoryBudget { get; init; }
}

/// <summary>
/// Called for each piece of a file in callback mode. Unless
/// <see cref="FbmeRequest.CallbackSerial"/> is set, it is called from several threads at once.
/// An exception stops the request and is rethrown by <see cref="FbmeContext.Extract"/>.
/// </summary>
public delegate FbmeCallbackAction FbmeChunkHandler(in FbmeChunk chunk);

/// <summary>One piece of a decoded file. Valid only during the callback.</summary>
public readonly unsafe ref struct FbmeChunk
{
    private readonly FbmeFileRecordNative* _record;

    internal FbmeChunk(FbmeFileRecordNative* record, ReadOnlySpan<byte> data, ulong offset, bool last)
    {
        _record = record;
        Data = data;
        Offset = offset;
        Last = last;
    }

    /// <summary>The bytes of this piece.</summary>
    public ReadOnlySpan<byte> Data { get; }

    /// <summary>Where this piece starts in the file.</summary>
    public ulong Offset { get; }

    /// <summary>True for the piece that completes the file. Its CRC was checked before the call.</summary>
    public bool Last { get; }

    /// <summary>The file's path in the archive.</summary>
    public string Path => Utf8Arena.Read(_record->Path);

    /// <summary>The archive file the piece comes from.</summary>
    public string SourceFile => Utf8Arena.Read(_record->SourceFile);

    /// <summary>For nested archives: the inner archive the file is in. "" otherwise.</summary>
    public string InnerArchive => Utf8Arena.Read(_record->InnerArchive);

    /// <summary>A copy of the whole file record.</summary>
    public FbmeFileRecord GetRecord() => FbmeFileRecord.From(_record);
}

/// <summary>An fbme context: its threads, limits and buffers. Reuse it for many requests.</summary>
public sealed unsafe class FbmeContext : IDisposable
{
    private readonly FbmeContextHandle _handle;

    public FbmeContext(FbmeContextOptions? options = null, string? licensePath = null, string? licenseText = null)
    {
        int status;
        nint ctx;
        if (options is null && licensePath is null && licenseText is null)
        {
            status = FbmeNative.fbme_context_create(null, out ctx);
        }
        else
        {
            using var arena = new Utf8Arena();
            FbmeContextOptions o = options ?? new FbmeContextOptions();
            var native = new FbmeContextOptionsNative
            {
                Size = (uint)sizeof(FbmeContextOptionsNative),
                Threads = o.Threads,
                MaxOpenArchives = o.MaxOpenArchives,
                MaxActiveArchives = o.MaxActiveArchives,
                MaxInnerArchives = o.MaxInnerArchives,
                MemoryBudget = o.MemoryBudget,
                MaxCpuPercent = o.MaxCpuPercent,
                MemoryBudgetPercent = o.MemoryBudgetPercent,
                MaxMemoryBudget = o.MaxMemoryBudget,
                LicensePath = arena.Str(licensePath),
                LicenseText = arena.Str(licenseText),
            };
            status = FbmeNative.fbme_context_create(&native, out ctx);
        }

        _handle = new FbmeContextHandle();
        Marshal.InitHandle(_handle, ctx);
        if (status != 0)
        {
            _handle.Dispose();
            throw new FbmeException((FbmeStatus)status, "fbme_context_create failed");
        }
    }

    /// <summary>The version of the loaded fbme library.</summary>
    public static string Version => FbmeNative.Version();

    /// <summary>License status details for this context.</summary>
    public FbmeLicenseInfo GetLicenseInfo()
    {
        bool added = false;
        try
        {
            _handle.DangerousAddRef(ref added);
            FbmeLicenseInfoNative native = default;
            native.Size = (uint)sizeof(FbmeLicenseInfoNative);
            int status = FbmeNative.fbme_context_license_info(_handle.DangerousGetHandle(), &native);
            if (status != 0)
            {
                throw new FbmeException((FbmeStatus)status, "fbme_context_license_info failed");
            }
            return ToManaged(&native);
        }
        finally
        {
            if (added) _handle.DangerousRelease();
        }
    }

    /// <summary>Verifies an fbme FBM1 license token offline using fbme's built-in keys.</summary>
    public static FbmeLicenseInfo VerifyLicense(string? token)
    {
        using var arena = new Utf8Arena();
        FbmeLicenseInfoNative native = default;
        native.Size = (uint)sizeof(FbmeLicenseInfoNative);
        int status = FbmeNative.fbme_verify_license(arena.Str(token), &native);
        if (status != 0)
        {
            throw new FbmeException((FbmeStatus)status, "fbme_verify_license failed");
        }
        return ToManaged(&native);
    }

    private static FbmeLicenseInfo ToManaged(FbmeLicenseInfoNative* n) => new(
        (FbmeLicenseState)n->State,
        n->Usable != 0,
        n->InGrace != 0,
        n->ExpiringSoon != 0,
        n->Status,
        n->MaxMajor,
        n->ExpiresAt,
        n->GraceEndsAt,
        Utf8Arena.Read(n->Customer),
        Utf8Arena.Read(n->LicenseId));

    /// <summary>
    /// Runs a request. Problems with single archives or files are in the records' status;
    /// an exception means the request itself was invalid, or the callback threw.
    /// </summary>
    public FbmeManifest Extract(FbmeRequest request, FbmeChunkHandler? onChunk = null, FbmeCancelToken? cancel = null)
    {
        ArgumentNullException.ThrowIfNull(request);
        if (request.Archives.Count == 0)
        {
            throw new ArgumentException("A request needs at least one archive.", nameof(request));
        }
        if (request.Output == FbmeOutputMode.Callback && onChunk is null)
        {
            throw new ArgumentException("Callback output needs a chunk handler.", nameof(onChunk));
        }
        if (request.Output == FbmeOutputMode.Folder && string.IsNullOrEmpty(request.OutputDir))
        {
            throw new ArgumentException("Folder output needs OutputDir.", nameof(request));
        }

        using var arena = new Utf8Arena();
        var native = new FbmeRequestNative
        {
            Size = (uint)sizeof(FbmeRequestNative),
            Archives = arena.StrArray(request.Archives, out nuint archiveCount),
            ArchiveCount = archiveCount,
            HintArchiveCount = request.HintArchiveCount,
            HintTotalBytes = request.HintTotalBytes,
            HintExpectedEntries = request.HintExpectedEntries,
            Kind = (int)request.Kind,
            Folder = arena.Str(request.Folder),
            Extensions = arena.StrArray(request.Extensions, out nuint extensionCount),
            ExtensionCount = extensionCount,
            Globs = arena.StrArray(request.Globs, out nuint globCount),
            GlobCount = globCount,
            PathGlobs = arena.StrArray(request.PathGlobs, out nuint pathGlobCount),
            PathGlobCount = pathGlobCount,
            Recursive = request.Recursive ? 1 : 0,
            CaseSensitive = request.CaseSensitive ? 1 : 0,
            Output = (int)request.Output,
            CallbackSerial = request.CallbackSerial ? 1 : 0,
            CallbackWholeFile = request.CallbackChunked ? 0 : 1,
            ChunkSize = request.ChunkSize,
            SkipCrcCheck = request.SkipCrcCheck ? 1 : 0,
            IoMode = (int)request.IoMode,
            OutputDir = arena.Str(request.OutputDir),
            FolderLayout = (int)request.FolderLayout,
            Overwrite = (int)request.Overwrite,
            SkipTimestamps = request.SkipTimestamps ? 1 : 0,
            SkipAttributes = request.SkipAttributes ? 1 : 0,
            Durable = request.Durable ? 1 : 0,
            InnerDetect = (int)request.InnerDetect,
            InnerFolder = arena.Str(request.InnerFolder),
            InnerZipMode = (int)request.InnerZipMode,
            Format = arena.Str(request.Format),
            InnerFormat = arena.Str(request.InnerFormat),
        };

        CallbackState? state = null;
        GCHandle stateHandle = default;
        bool contextAdded = false;
        bool cancelAdded = false;
        try
        {
            if (onChunk is not null && request.Output == FbmeOutputMode.Callback)
            {
                state = new CallbackState(onChunk);
                stateHandle = GCHandle.Alloc(state);
                native.Callback = (nint)(delegate* unmanaged[Cdecl]<nint, FbmeFileRecordNative*, byte*, nuint, ulong, int, int>)&OnChunk;
                native.CallbackUser = GCHandle.ToIntPtr(stateHandle);
            }

            _handle.DangerousAddRef(ref contextAdded);
            if (cancel is not null)
            {
                cancel.Handle.DangerousAddRef(ref cancelAdded);
                native.Cancel = cancel.Handle.DangerousGetHandle();
            }

            int status = FbmeNative.fbme_extract(_handle.DangerousGetHandle(), &native, out nint manifest);
            var manifestHandle = new FbmeManifestHandle();
            Marshal.InitHandle(manifestHandle, manifest);
            if (status != 0)
            {
                manifestHandle.Dispose();
                throw new FbmeException((FbmeStatus)status, "fbme_extract failed");
            }

            var result = new FbmeManifest(manifestHandle);
            if (state?.Error is { } error)
            {
                result.Dispose();
                error.Throw();
            }
            return result;
        }
        finally
        {
            if (cancelAdded)
            {
                cancel!.Handle.DangerousRelease();
            }
            if (contextAdded)
            {
                _handle.DangerousRelease();
            }
            if (stateHandle.IsAllocated)
            {
                stateHandle.Free();
            }
        }
    }

    public void Dispose() => _handle.Dispose();

    private sealed class CallbackState(FbmeChunkHandler handler)
    {
        private ExceptionDispatchInfo? _error;

        public FbmeChunkHandler Handler { get; } = handler;

        public ExceptionDispatchInfo? Error => Volatile.Read(ref _error);

        public void Fail(Exception ex) => Interlocked.CompareExchange(ref _error, ExceptionDispatchInfo.Capture(ex), null);
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int OnChunk(nint user, FbmeFileRecordNative* record, byte* data, nuint size, ulong offset, int last)
    {
        var state = (CallbackState)GCHandle.FromIntPtr(user).Target!;
        if (state.Error is not null)
        {
            return (int)FbmeCallbackAction.StopAll;
        }
        try
        {
            if (size > int.MaxValue)
            {
                throw new NotSupportedException(
                    "A file piece over 2 GB cannot be handed to .NET. Use chunked callback output.");
            }
            var chunk = new FbmeChunk(record, new ReadOnlySpan<byte>(data, (int)size), offset, last != 0);
            return (int)state.Handler(in chunk);
        }
#pragma warning disable CA1031 // No exception may cross into native code; it is rethrown after fbme_extract.
        catch (Exception ex)
#pragma warning restore CA1031
        {
            state.Fail(ex);
            return (int)FbmeCallbackAction.StopAll;
        }
    }
}
