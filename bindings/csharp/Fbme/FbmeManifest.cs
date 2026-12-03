// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

namespace Fbme;

/// <summary>The result of a request: one record per matched file and per archive.</summary>
public sealed unsafe class FbmeManifest : IDisposable
{
    private readonly FbmeManifestHandle _handle;

    internal FbmeManifest(FbmeManifestHandle handle)
    {
        _handle = handle;
        nint m = handle.DangerousGetHandle();
        int count = checked((int)FbmeNative.fbme_manifest_count(m));
        var records = new FbmeFileRecord[count];
        for (int i = 0; i < count; i++)
        {
            FbmeFileRecordNative native = default;
            native.Size = (uint)sizeof(FbmeFileRecordNative);
            int status = FbmeNative.fbme_manifest_get(m, (nuint)i, &native);
            if (status != 0)
            {
                throw new FbmeException((FbmeStatus)status, "fbme_manifest_get failed");
            }
            records[i] = FbmeFileRecord.From(&native);
        }
        Records = records;
    }

    /// <summary>Copies of every record, files and archives, in manifest order.</summary>
    public IReadOnlyList<FbmeFileRecord> Records { get; }

    /// <summary>Only the file records.</summary>
    public IEnumerable<FbmeFileRecord> Files => Records.Where(r => r.Type == FbmeRecordType.File);

    public void WriteJson(string path) => Write(path, json: true);

    public void WriteCsv(string path) => Write(path, json: false);

    private void Write(string path, bool json)
    {
        ObjectDisposedException.ThrowIf(_handle.IsClosed, this);
        using var arena = new Utf8Arena();
        byte* p = arena.Str(path);
        int status = json
            ? FbmeNative.fbme_manifest_write_json(_handle.DangerousGetHandle(), p)
            : FbmeNative.fbme_manifest_write_csv(_handle.DangerousGetHandle(), p);
        if (status != 0)
        {
            throw new FbmeException((FbmeStatus)status, $"Writing the manifest to '{path}' failed");
        }
    }

    public void Dispose() => _handle.Dispose();
}
