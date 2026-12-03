// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

namespace Fbme;

/// <summary>An fbme call failed. <see cref="Status"/> is the fbme status code.</summary>
public sealed class FbmeException : Exception
{
    public FbmeException(FbmeStatus status, string message)
        : base($"{message}: {FbmeNative.StatusName((int)status)}")
    {
        Status = status;
    }

    public FbmeException()
    {
    }

    public FbmeException(string message) : base(message)
    {
    }

    public FbmeException(string message, Exception innerException) : base(message, innerException)
    {
    }

    public FbmeStatus Status { get; }
}
