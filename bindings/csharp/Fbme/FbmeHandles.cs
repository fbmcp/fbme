// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using System.Runtime.InteropServices;

namespace Fbme;

internal sealed class FbmeContextHandle() : SafeHandle(0, ownsHandle: true)
{
    public override bool IsInvalid => handle == 0;

    protected override bool ReleaseHandle()
    {
        FbmeNative.fbme_context_destroy(handle);
        return true;
    }
}

internal sealed class FbmeManifestHandle() : SafeHandle(0, ownsHandle: true)
{
    public override bool IsInvalid => handle == 0;

    protected override bool ReleaseHandle()
    {
        FbmeNative.fbme_manifest_free(handle);
        return true;
    }
}

internal sealed class FbmeCancelTokenHandle() : SafeHandle(0, ownsHandle: true)
{
    public override bool IsInvalid => handle == 0;

    protected override bool ReleaseHandle()
    {
        FbmeNative.fbme_cancel_token_destroy(handle);
        return true;
    }
}
