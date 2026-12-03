// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using System.Runtime.InteropServices;
using System.Text;

namespace Fbme;

/// <summary>
/// Native memory for the UTF-8 strings and string arrays of one native call.
/// Everything is freed together when the arena is disposed.
/// </summary>
internal sealed unsafe class Utf8Arena : IDisposable
{
    private readonly List<nint> _blocks = [];

    /// <summary>A NUL-terminated copy of <paramref name="value"/>, or null for null.</summary>
    public byte* Str(string? value)
    {
        if (value is null)
        {
            return null;
        }
        int length = Encoding.UTF8.GetByteCount(value);
        byte* p = (byte*)Alloc((nuint)length + 1);
        Encoding.UTF8.GetBytes(value, new Span<byte>(p, length));
        p[length] = 0;
        return p;
    }

    /// <summary>An array of NUL-terminated strings, or null for an empty list.</summary>
    public byte** StrArray(IReadOnlyList<string>? values, out nuint count)
    {
        count = (nuint)(values?.Count ?? 0);
        if (values is null || values.Count == 0)
        {
            return null;
        }
        byte** array = (byte**)Alloc((nuint)(values.Count * sizeof(nint)));
        for (int i = 0; i < values.Count; i++)
        {
            array[i] = Str(values[i] ?? throw new ArgumentException("A list item is null.", nameof(values)));
        }
        return array;
    }

    public void* Alloc(nuint bytes)
    {
        void* p = NativeMemory.Alloc(bytes == 0 ? 1 : bytes);
        _blocks.Add((nint)p);
        return p;
    }

    public void Dispose()
    {
        foreach (nint p in _blocks)
        {
            NativeMemory.Free((void*)p);
        }
        _blocks.Clear();
    }

    /// <summary>Copies a NUL-terminated UTF-8 string. Null becomes "".</summary>
    public static string Read(byte* p) => p is null ? "" : Marshal.PtrToStringUTF8((nint)p) ?? "";

    /// <summary>Copies a UTF-8 string of known length.</summary>
    public static string Read(byte* p, nuint size) =>
        p is null || size == 0 ? "" : Encoding.UTF8.GetString(p, checked((int)size));
}
