# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

"""Independent check of fbme's three output modes
(docs/features/output-modes.md).

For each archive it computes the expected matches with Python's zipfile
and its own folder/extension rules, runs fbme (through the helper), then:
  - locations: reads every reported byte range straight from the archive
    file, decodes it with zlib when needed, and compares the CRC with
    zipfile's;
  - callback (whole files and 4 KB chunks): compares every delivered file
    byte for byte with zipfile.read();
  - folder: every disk_path is where it should be, holds exactly
    zipfile.read(), and nothing else was written.

Usage: python3 -I verify_locations.py <helper> <work_dir> <zip>...
"""
import json
import os
import shutil
import subprocess
import sys
import zipfile
import zlib

QUERIES = [
    ("drivers/x64", True, [".sys", ".inf"]),
    ("drivers/x64", False, [".sys"]),
    ("", True, [".sys"]),
    ("DRIVERS", True, [".SYS"]),
    ("docs/", True, []),
]


def expected(zip_path, folder, recursive, exts):
    folder = folder.strip("/").lower()
    prefix = folder + "/" if folder else ""
    out = {}
    with zipfile.ZipFile(zip_path) as z:
        for info in z.infolist():
            name = info.filename.replace("\\", "/").lstrip("/")
            if name.endswith("/") or not name.lower().startswith(prefix):
                continue
            rest = name[len(prefix):]
            if not rest or (not recursive and "/" in rest):
                continue
            base = rest.rsplit("/", 1)[-1]
            if exts and not any(
                    len(base) > len(e) and base.lower().endswith(e.lower())
                    for e in exts):
                continue
            out[name] = info
    return out


def check(helper, work, zip_path):
    data = open(zip_path, "rb").read()
    failures = 0
    for i, (folder, recursive, exts) in enumerate(QUERIES):
        out_json = os.path.join(work, "m%d.json" % i)
        subprocess.run([helper, "locate", out_json, folder,
                        "1" if recursive else "0", ",".join(exts), zip_path],
                       check=True)
        records = json.load(open(out_json))["records"]
        want = expected(zip_path, folder, recursive, exts)
        got = {r["path"]: r for r in records if r["type"] == "file"}
        if set(got) != set(want):
            print("MISMATCH", zip_path, (folder, recursive, exts))
            print("  fbme  :", sorted(got))
            print("  python:", sorted(want))
            failures += 1
            continue
        for path, r in got.items():
            info = want[path]
            (offset, length), = r["location"]["ranges"]
            raw = data[offset:offset + length]
            if r["method"] == "stored":
                body = raw
                if r["location"]["directly_readable"] is not True:
                    print("stored file not directly readable:", path)
                    failures += 1
            elif r["method"] == "deflate":
                body = zlib.decompress(raw, -15)
                if r["location"]["directly_readable"] is not False:
                    print("deflate file marked directly readable:", path)
                    failures += 1
            else:
                print("unexpected method", r["method"], path)
                failures += 1
                continue
            if zlib.crc32(body) != info.CRC or len(body) != info.file_size:
                print("BAD BYTES", zip_path, path)
                failures += 1
        for mode in ("whole", "chunked"):
            failures += check_callback(helper, work, zip_path, i, mode,
                                       folder, recursive, exts, want)
        failures += check_folder(helper, work, zip_path, i, folder, recursive,
                                 exts, want)
    return failures


def check_folder(helper, work, zip_path, i, folder, recursive, exts, want):
    out_dir = os.path.join(work, "folder%d_%s" % (i, os.path.basename(zip_path)))
    shutil.rmtree(out_dir, ignore_errors=True)
    subprocess.run([helper, "folder", out_dir, folder,
                    "1" if recursive else "0", ",".join(exts), zip_path],
                   check=True)
    records = json.load(open(os.path.join(out_dir, "manifest.json")))
    got = {r["path"]: r for r in records["records"] if r["type"] == "file"}
    if set(got) != set(want):
        print("FOLDER MISMATCH", zip_path, sorted(got), sorted(want))
        return 1
    files_dir = os.path.realpath(os.path.join(out_dir, "files"))
    stem = os.path.splitext(os.path.basename(zip_path))[0]
    prefix = folder.strip("/") + "/" if folder.strip("/") else ""
    failures = 0
    written = set()
    with zipfile.ZipFile(zip_path) as z:
        for path, info in want.items():
            r = got[path]
            if r["status"] != "Ok":
                print("FOLDER NOT OK", zip_path, path, r["status"])
                failures += 1
                continue
            disk = os.path.realpath(r["disk_path"])
            rel = os.path.relpath(disk, files_dir).replace(os.sep, "/")
            if rel != stem + "/" + path[len(prefix):]:
                print("FOLDER WRONG PLACE", zip_path, path, rel)
                failures += 1
            written.add(disk)
            if open(disk, "rb").read() != z.read(info):
                print("BAD FOLDER BYTES", zip_path, path)
                failures += 1
    on_disk = set()
    for parent, _, names in os.walk(files_dir):
        on_disk.update(os.path.realpath(os.path.join(parent, n)) for n in names)
    if on_disk != written:
        print("FOLDER EXTRA FILES", zip_path, sorted(on_disk - written))
        failures += 1
    return failures


def check_callback(helper, work, zip_path, i, mode, folder, recursive, exts,
                   want):
    out_dir = os.path.join(work, "%s%d_%s" % (mode, i,
                                              os.path.basename(zip_path)))
    shutil.rmtree(out_dir, ignore_errors=True)
    subprocess.run([helper, mode, out_dir, folder, "1" if recursive else "0",
                    ",".join(exts), zip_path], check=True)
    records = json.load(open(os.path.join(out_dir, "manifest.json")))
    got = {r["path"]: r for r in records["records"] if r["type"] == "file"}
    failures = 0
    if set(got) != set(want):
        print("CALLBACK MISMATCH", mode, zip_path, sorted(got), sorted(want))
        return 1
    with zipfile.ZipFile(zip_path) as z:
        for path, info in want.items():
            if got[path]["status"] != "Ok":
                print("NOT OK", mode, zip_path, path, got[path]["status"])
                failures += 1
                continue
            file = os.path.join(out_dir, "files", path)
            body = open(file, "rb").read() if os.path.exists(file) else b""
            if body != z.read(info):
                print("BAD CALLBACK BYTES", mode, zip_path, path)
                failures += 1
    return failures


def main():
    helper, work = sys.argv[1], sys.argv[2]
    os.makedirs(work, exist_ok=True)
    failures = sum(check(helper, work, z) for z in sys.argv[3:])
    print("verify_locations: %d archive(s), %d failure(s)" %
          (len(sys.argv) - 3, failures))
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
