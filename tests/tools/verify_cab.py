# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

"""Independent check of fbme's CAB decoding against cabextract
(docs/testing.md).

cabextract uses libmspack, a separate decoder of MSZIP and LZX. For each
CAB, both tools extract every file, and the two trees must be identical.

Usage: python3 -I verify_cab.py <cabextract> <helper> <work_dir> <cab>...
"""
import os
import shutil
import subprocess
import sys


def tree(root):
    out = {}
    for parent, _, names in os.walk(root):
        for n in names:
            path = os.path.join(parent, n)
            rel = os.path.relpath(path, root).replace(os.sep, "/")
            with open(path, "rb") as f:
                out[rel] = f.read()
    return out


def check(cabextract, helper, work, cab):
    stem = os.path.splitext(os.path.basename(cab))[0]
    theirs = os.path.join(work, stem + "_cabextract")
    ours = os.path.join(work, stem + "_fbme")
    shutil.rmtree(theirs, ignore_errors=True)
    shutil.rmtree(ours, ignore_errors=True)
    subprocess.run([cabextract, "-q", "-d", theirs, cab], check=True)
    subprocess.run([helper, "folder", ours, "", "1", "", cab], check=True)
    want = tree(theirs)
    got = tree(os.path.join(ours, "files", stem))
    if want == got:
        return 0
    for path in sorted(set(want) | set(got)):
        if want.get(path) != got.get(path):
            print("DIFFERENT", cab, path,
                  len(want.get(path, b"")), len(got.get(path, b"")))
    return 1


def main():
    cabextract, helper, work = sys.argv[1:4]
    os.makedirs(work, exist_ok=True)
    failures = sum(check(cabextract, helper, work, c) for c in sys.argv[4:])
    print("verify_cab: %d cabinet(s), %d failure(s)" %
          (len(sys.argv) - 4, failures))
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
