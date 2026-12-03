// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

namespace Fbme;

/// <summary>
/// One fbme request. Every field of <c>fbme_request</c> has a property here, except the
/// callback and the cancel token, which <see cref="FbmeContext.Extract"/> takes as arguments.
/// Default values give fbme's own defaults.
/// </summary>
public sealed record FbmeRequest
{
    /// <summary>Archive paths.</summary>
    public required IReadOnlyList<string> Archives { get; init; }

    public ulong HintArchiveCount { get; init; }
    public ulong HintTotalBytes { get; init; }
    public ulong HintExpectedEntries { get; init; }

    public FbmeArchiveKind Kind { get; init; }

    /// <summary>Instead of <see cref="Kind"/>: the inputs' format name ("zip", "cab", or one added to the context).</summary>
    public string? Format { get; init; }

    /// <summary>The inner archives' format name, for nested requests.</summary>
    public string? InnerFormat { get; init; }

    /// <summary>The folder in the archive to look in. Null or "" is the root.</summary>
    public string? Folder { get; init; }

    public IReadOnlyList<string> Extensions { get; init; } = [];

    /// <summary>Globs on the file name.</summary>
    public IReadOnlyList<string> Globs { get; init; } = [];

    /// <summary>Globs on the path below <see cref="Folder"/>.</summary>
    public IReadOnlyList<string> PathGlobs { get; init; } = [];

    public bool Recursive { get; init; }
    public bool CaseSensitive { get; init; }

    public FbmeOutputMode Output { get; init; }

    /// <summary>Callback output: one thread, in archive order.</summary>
    public bool CallbackSerial { get; init; }

    /// <summary>
    /// Callback output: pieces of about <see cref="ChunkSize"/> (the default, as in fbme), or whole files when false.
    /// Whole files are limited to fbme's memory budget divided by its threads.
    /// </summary>
    public bool CallbackChunked { get; init; } = true;

    /// <summary>0 means 1 MB.</summary>
    public ulong ChunkSize { get; init; }

    public bool SkipCrcCheck { get; init; }
    public FbmeIoMode IoMode { get; init; }

    /// <summary>Folder output: where files are written. Created if needed.</summary>
    public string? OutputDir { get; init; }

    public FbmeFolderLayout FolderLayout { get; init; }
    public FbmeOverwrite Overwrite { get; init; }
    public bool SkipTimestamps { get; init; }
    public bool SkipAttributes { get; init; }

    /// <summary>Folder output: flush each file to the disk.</summary>
    public bool Durable { get; init; }

    public FbmeInnerDetect InnerDetect { get; init; }

    /// <summary>The folder of the outer archive to look for inner archives in. Null is anywhere.</summary>
    public string? InnerFolder { get; init; }

    public FbmeInnerZipMode InnerZipMode { get; init; }
}
