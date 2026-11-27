"""Fetch selected Qt packages from download.qt.io and extract them.

aqtinstall 3.3 does not understand Qt's per-architecture repository layout
(qt6_6121/qt6_6121_msvc2022_64/...), so this reads that layout's Updates.xml
directly, verifies each archive's SHA-1 published next to it, and extracts it
with py7zr (installed alongside aqtinstall).

usage: python -I qtfetch.py <repo-base-url> <dest-dir> <package-name>...
"""
# SPDX-License-Identifier: GPL-3.0-or-later
import hashlib
import os
import sys
import urllib.request
import xml.etree.ElementTree as ET

import py7zr


def main() -> None:
    base, dest, pkgs = sys.argv[1], sys.argv[2], set(sys.argv[3:])
    root = ET.fromstring(urllib.request.urlopen(base + "/Updates.xml").read())
    dl = os.path.join(dest, "_dl")
    os.makedirs(dl, exist_ok=True)
    found = set()
    for pu in root.findall("PackageUpdate"):
        name = pu.findtext("Name")
        if name not in pkgs:
            continue
        found.add(name)
        ver = pu.findtext("Version")
        archives = [a.strip() for a in (pu.findtext("DownloadableArchives") or "").split(",") if a.strip()]
        print(name, ver, len(archives), "archives", flush=True)
        for a in archives:
            url = f"{base}/{name}/{ver}{a}"
            path = os.path.join(dl, a)
            if not os.path.exists(path):
                urllib.request.urlretrieve(url, path)
            expected = urllib.request.urlopen(url + ".sha1").read().decode().split()[0]
            with open(path, "rb") as f:
                actual = hashlib.sha1(f.read()).hexdigest()
            if actual != expected:
                raise SystemExit(f"sha1 mismatch for {a}")
            with py7zr.SevenZipFile(path) as z:
                z.extractall(dest)
            print("  ok", a, flush=True)
    missing = pkgs - found
    if missing:
        raise SystemExit(f"packages not found: {sorted(missing)}")


if __name__ == "__main__":
    main()
