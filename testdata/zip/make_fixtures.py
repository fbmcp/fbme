# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

"""Regenerates the ZIP fixtures in this folder.

Run: python3 -I testdata/zip/make_fixtures.py
Needs Info-ZIP `zip` on PATH (preinstalled on macOS).
Each fixture uses the same file tree, so tests can expect the same matches.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))

TREE = {
    "drivers/x64/net.sys": b"net driver x64\n" * 200,
    "drivers/x64/NET.INF": b"[Version]\nSignature=$Windows NT$\n" * 20,
    "drivers/x64/sub/deep.sys": b"deep\n" * 1000,
    "drivers/x64/readme.txt": b"not a driver\n",
    "drivers_old/x64/old.sys": b"old\n" * 50,
    "drivers/arm64/net.sys": b"arm\n" * 300,
    "docs/manual.txt": b"manual " * 500,
    "empty.sys": b"",
}

FIXED_TIME = (2025, 6, 15, 12, 30, 10)


def make_tree(root):
    for name, data in TREE.items():
        path = os.path.join(root, *name.split("/"))
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(data)
        os.utime(path, (1750000000, 1750000000))


def python_zip(path, compression, force_zip64=False):
    with zipfile.ZipFile(path, "w") as z:
        for d in ["drivers/", "drivers/x64/"]:
            z.writestr(zipfile.ZipInfo(d, FIXED_TIME), b"")
        for name, data in TREE.items():
            info = zipfile.ZipInfo(name, FIXED_TIME)
            info.compress_type = compression
            info.external_attr = 0o100644 << 16
            info.create_system = 3
            with z.open(info, "w", force_zip64=force_zip64) as f:
                f.write(data)


def main():
    if shutil.which("zip") is None:
        sys.exit("Info-ZIP `zip` not found")
    with tempfile.TemporaryDirectory() as tmp:
        make_tree(tmp)
        out = os.path.join(HERE, "infozip_deflate.zip")
        if os.path.exists(out):
            os.remove(out)
        # -X: no extra uid/gid fields, so the file is reproducible-ish.
        subprocess.run(["zip", "-q", "-r", "-X", out, "."], cwd=tmp,
                       check=True)
    python_zip(os.path.join(HERE, "python_stored.zip"), zipfile.ZIP_STORED)
    python_zip(os.path.join(HERE, "python_deflate_zip64.zip"),
               zipfile.ZIP_DEFLATED, force_zip64=True)
    # A self-extracting style archive: junk in front, offsets not adjusted.
    with open(os.path.join(HERE, "python_stored.zip"), "rb") as f:
        body = f.read()
    with open(os.path.join(HERE, "prepended_stub.zip"), "wb") as f:
        f.write(b"MZ" + b"\x90" * 4094 + body)


if __name__ == "__main__":
    main()
