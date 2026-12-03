// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using System.Runtime.InteropServices;

namespace Fbme;

/// <summary>
/// Cancels running fbme requests from any thread. One token can serve several requests.
/// It cannot be reset.
/// </summary>
public sealed class FbmeCancelToken : IDisposable
{
    internal FbmeCancelTokenHandle Handle { get; }

    public FbmeCancelToken()
    {
        int status = FbmeNative.fbme_cancel_token_create(out nint token);
        var handle = new FbmeCancelTokenHandle();
        Marshal.InitHandle(handle, token);
        Handle = handle;
        if (status != 0)
        {
            Handle.Dispose();
            throw new FbmeException((FbmeStatus)status, "fbme_cancel_token_create failed");
        }
    }

    public void Cancel()
    {
        bool added = false;
        Handle.DangerousAddRef(ref added);
        try
        {
            FbmeNative.fbme_cancel_token_cancel(Handle.DangerousGetHandle());
        }
        finally
        {
            if (added)
            {
                Handle.DangerousRelease();
            }
        }
    }

    public void Dispose() => Handle.Dispose();
}
