#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Record build inputs and verify the Windows runtime before packaging."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess


INPUTS = (".gitmodules", ".gitattributes", "CMakeLists.txt", "vcpkg.json", "app", "cmake",
          "core", "installer", "third_party", "tools", "LICENSE", "docs/THIRD_PARTY.md")
PLUGINS = ("generic", "iconengines", "imageformats", "multimedia", "networkinformation",
           "platforms", "styles", "tls")


def run(directory, *command):
    return subprocess.check_output(command, cwd=directory)


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def tree_inputs(root, scope):
    entries = run(root, "git", "ls-files", "--stage", "-z", "--", *scope).split(b"\0")
    files = set(run(root, "git", "ls-files", "--others", "--exclude-standard", "-z", "--", *scope).split(b"\0")) - {b""}
    for entry in filter(None, entries):
        header, name = entry.split(b"\t", 1)
        mode, revision, stage = header.split()
        if stage != b"0":
            raise ValueError("a build input has an unresolved merge")
        if mode != b"160000":
            files.add(name)
            continue
        module = root / os.fsdecode(name)
        if not (module / ".git").exists():
            # Some vendor repositories have optional nested submodules that
            # the Windows configuration does not use. Record their absence.
            yield name, b"uninitialized-gitlink:" + revision
            continue
        yield name, b"gitlink:" + run(module, "git", "rev-parse", "HEAD").strip()
        for child, fingerprint in tree_inputs(module, ()):
            yield name + b"/" + child, fingerprint
    for name in files:
        path = root / os.fsdecode(name)
        if path.is_symlink():
            marker = "symlink:" + hashlib.sha256(os.fsencode(os.readlink(path))).hexdigest()
        elif path.is_file():
            marker = "file:" + sha256(path)
        else:
            marker = "missing"
        yield name, marker.encode("ascii")


def source_state(root):
    digest = hashlib.sha256()
    for name, fingerprint in sorted(tree_inputs(root, INPUTS)):
        digest.update(name + b"\0" + fingerprint + b"\0")
    return {
        "revision": run(root, "git", "rev-parse", "HEAD").decode("ascii").strip(),
        "working_tree_sha256": digest.hexdigest(),
        "dirty": bool(run(root, "git", "status", "--porcelain=v1", "-z", "--untracked-files=all",
                          "--ignore-submodules=none", "--", *INPUTS)),
    }


def rust_metadata(root, rustc, cargo):
    lock = root / "core/Cargo.lock"
    packages = [dict(re.findall(r'^(name|version|source) = "([^"]+)"$', block, re.M))
                for block in lock.read_text(encoding="utf-8").split("[[package]]")[1:]]
    sdk, = (p for p in packages if p["name"] == "whatsapp-rust")
    revision = sdk["source"].rsplit("#", 1)[-1]
    manifest = (root / "core/Cargo.toml").read_text(encoding="utf-8")
    configured = re.search(r'^whatsapp-rust\s*=\s*\{[^\n]*\brev\s*=\s*"([0-9a-f]{40})"', manifest, re.M)
    if not configured or configured.group(1) != revision:
        raise ValueError("SDK revision differs between Cargo.toml and Cargo.lock")
    compiler_output = run(root / "core", rustc, "-vV").decode("ascii").splitlines()
    compiler = dict(line.split(": ", 1) for line in compiler_output if ": " in line)
    return {
        "sdk_revision": revision,
        "sdk_version": sdk["version"],
        "cargo_lock_sha256": sha256(lock),
        "rustc": compiler["release"],
        "rustc_revision": compiler["commit-hash"],
        "llvm": compiler["LLVM version"],
        "host": compiler["host"],
        "cargo": run(root / "core", cargo, "--version").decode("ascii").split()[1],
        "libsqlite3_sys": next(p["version"] for p in packages if p["name"] == "libsqlite3-sys"),
    }


def native_packages(vcpkg, triplet):
    status = vcpkg / "vcpkg/status"
    if not status.is_file():
        return []
    packages = []
    for entry in status.read_text(encoding="utf-8").split("\n\n"):
        fields = dict(line.split(": ", 1) for line in entry.splitlines() if ": " in line)
        if fields.get("Architecture") == triplet and "Feature" not in fields and fields.get("Status") == "install ok installed":
            packages.append({"name": fields["Package"], "version": fields["Version"], "triplet": triplet})
    return sorted(packages, key=lambda package: package["name"])


def runtime(root, executable):
    files = {executable}
    files.update(p for p in root.glob("*.dll") if p.name.casefold() != "qt6test.dll")
    for plugin in PLUGINS:
        files.update((root / plugin).glob("*.dll"))
    return [
        {"path": path.relative_to(root).as_posix(), "bytes": path.stat().st_size, "sha256": sha256(path)}
        for path in sorted(files)
    ]


def write_json(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_suffix(".tmp")
    temporary.write_text(json.dumps(data, indent=2, sort_keys=True) + "\n", encoding="utf-8", newline="\n")
    temporary.replace(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(required=True, dest="command")
    snapshot = commands.add_parser("snapshot")
    final = commands.add_parser("finalize")
    for command in (snapshot, final):
        command.add_argument("--root", type=Path, required=True)
        command.add_argument("--snapshot", type=Path, required=True)
    snapshot.add_argument("--rustc", required=True)
    snapshot.add_argument("--cargo", required=True)
    snapshot.add_argument("--vcpkg", type=Path, required=True)
    snapshot.add_argument("--triplet", required=True)
    snapshot.add_argument("--version", required=True)
    snapshot.add_argument("--config", required=True)
    snapshot.add_argument("--tool", action="append", default=[])
    final.add_argument("--executable", type=Path, required=True)
    args = parser.parse_args()

    if args.command == "snapshot":
        tools = dict(tool.split("=", 1) for tool in args.tool)
        if any(not re.fullmatch(r"[a-zA-Z0-9 ._+-]*", version) for version in tools.values()):
            raise ValueError("invalid compiler or native dependency version")
        write_json(args.snapshot, {
            "schema": 1,
            "source": source_state(args.root),
            "application": {"name": "Whatagram", "version": args.version, "configuration": args.config},
            "toolchain": tools,
            "rust": rust_metadata(args.root, args.rustc, args.cargo),
            "native_packages": native_packages(args.vcpkg, args.triplet),
        })
    else:
        data = json.loads(args.snapshot.read_text(encoding="utf-8"))
        if data["source"] != source_state(args.root):
            raise ValueError("build inputs changed during the build; rebuild to generate provenance")
        folder = args.executable.parent
        data["runtime"] = runtime(folder, args.executable)
        write_json(folder / "build-provenance.json", data)


if __name__ == "__main__":
    main()
