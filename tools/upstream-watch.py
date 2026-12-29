#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""List what changed upstream since Whatagram last looked.

Reads tools/upstream-watch.json, fetches each upstream with a treeless bare
clone (commit metadata only, no API token or rate limit), and writes a
Markdown report of the commits and tags after the pinned or reviewed commit,
plus newer releases of tag-tracked projects such as Qt.

usage: python -I tools/upstream-watch.py [--config PATH] [--cache DIR]
                                         [--output FILE] [--max-commits N]

Exit status: 0 with something to report, 3 when every source is up to date,
1 on error. The report is written in both cases.
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
import tomllib
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
NOTHING_NEW = 3


@dataclass
class Commit:
    sha: str
    date: str
    author: str
    subject: str


@dataclass
class SourceReport:
    name: str
    url: str
    base: str
    head: str
    branch: str
    note: str
    total: int
    commits: list[Commit] = field(default_factory=list)
    tags: list[str] = field(default_factory=list)
    error: str | None = None


@dataclass
class ReleaseReport:
    name: str
    url: str
    current: str
    newer: list[str]
    note: str
    error: str | None = None


def git(*args: str, cwd: Path | None = None) -> str:
    return subprocess.run(
        ["git", *args], cwd=cwd, check=True, capture_output=True, text=True
    ).stdout


def mirror(url: str, cache: Path) -> Path:
    """A bare, treeless clone of url under cache, fetched up to date."""
    path = cache / (re.sub(r"[^A-Za-z0-9_.-]+", "_", url.removeprefix("https://")) + ".git")
    if path.exists():
        git("fetch", "--quiet", "--prune", "--tags", "--force", "origin",
            "+refs/heads/*:refs/heads/*", cwd=path)
    else:
        git("clone", "--quiet", "--bare", "--filter=tree:0", url, str(path))
    return path


def cargo_git_rev(manifest: Path, crate: str) -> str:
    data = tomllib.loads(manifest.read_text(encoding="utf-8"))
    for table in (
        data.get("workspace", {}).get("dependencies", {}),
        data.get("dependencies", {}),
    ):
        spec = table.get(crate)
        if isinstance(spec, dict) and "rev" in spec:
            return spec["rev"]
    raise ValueError(f"{crate} has no git rev in {manifest}")


def resolve_base(source: dict) -> str:
    pin = source.get("pin")
    if pin is None:
        return source["reviewed"]
    if "cargo" in pin:
        return cargo_git_rev(ROOT / pin["cargo"], pin["crate"])
    if "submodule" in pin:
        # Works without the submodule checked out: reads the gitlink.
        return git("rev-parse", f"HEAD:{pin['submodule']}", cwd=ROOT).strip()
    raise ValueError(f"unknown pin kind: {pin}")


def check_source(source: dict, cache: Path, max_commits: int) -> SourceReport:
    name, url = source["name"], source["url"]
    note = source.get("note", "")
    try:
        base = resolve_base(source)
        repo = mirror(url, cache)
        branch = git("symbolic-ref", "--short", "HEAD", cwd=repo).strip()
        base = git("rev-parse", "--verify", f"{base}^{{commit}}", cwd=repo).strip()
        head = git("rev-parse", branch, cwd=repo).strip()
        span = f"{base}..{head}"
        total = int(git("rev-list", "--count", "--no-merges", span, cwd=repo))
        log = git(
            "log", "--no-merges", f"--max-count={max_commits}",
            "--format=%H%x1f%cs%x1f%an%x1f%s", span, cwd=repo,
        )
        commits = [Commit(*line.split("\x1f", 3)) for line in log.splitlines() if line]
        # Tags made after the baseline (those containing it, minus any on it).
        on_base = set(git("tag", "--points-at", base, cwd=repo).split())
        tags = [
            t for t in git("tag", "--contains", base, "--sort=-creatordate", cwd=repo).split()
            if t not in on_base
        ]
        return SourceReport(name, url, base, head, branch, note, total, commits, tags)
    except (subprocess.CalledProcessError, ValueError, KeyError, OSError) as e:
        detail = e.stderr.strip() if isinstance(e, subprocess.CalledProcessError) else str(e)
        return SourceReport(name, url, "", "", "", note, 0, error=detail)


def version_key(version: str) -> tuple[int, ...]:
    return tuple(int(part) for part in version.split("."))


def check_release(release: dict) -> ReleaseReport:
    name, url, note = release["name"], release["url"], release.get("note", "")
    try:
        spec = release["current"]
        text = (ROOT / spec["file"]).read_text(encoding="utf-8")
        found = re.search(spec["regex"], text)
        if not found:
            raise ValueError(f"no version matching {spec['regex']!r} in {spec['file']}")
        current = found.group(1)
        tag_re = re.compile(release["tag_regex"])
        refs = git("ls-remote", "--tags", "--refs", url).splitlines()
        versions = {
            m.group(1)
            for ref in refs
            if (m := tag_re.match(ref.split("\t", 1)[1].removeprefix("refs/tags/")))
        }
        newer = sorted(
            (v for v in versions if version_key(v) > version_key(current)),
            key=version_key, reverse=True,
        )
        return ReleaseReport(name, url, current, newer, note)
    except (subprocess.CalledProcessError, ValueError, KeyError, OSError) as e:
        detail = e.stderr.strip() if isinstance(e, subprocess.CalledProcessError) else str(e)
        return ReleaseReport(name, url, "", [], note, error=detail)


def escape(text: str) -> str:
    """Keep commit subjects from turning into Markdown or mentions."""
    text = re.sub(r"([\\`*_\[\]<>|])", r"\\\1", text)
    return text.replace("@", "@\u200b").replace("#", "#\u200b")


def render(sources: list[SourceReport], releases: list[ReleaseReport]) -> str:
    out = [
        "Weekly report of upstream changes since Whatagram's pinned or last reviewed commit. "
        "Generated by `tools/upstream-watch.py`; reviewed baselines live in `tools/upstream-watch.json`.",
        "",
    ]
    for s in sources:
        out.append(f"## {s.name}")
        if s.note:
            out.append(f"_{s.note}_")
        out.append("")
        if s.error:
            out += [f"**Check failed:** `{escape(s.error.splitlines()[-1] if s.error else '')}`", ""]
            continue
        if s.total == 0:
            out += [f"Up to date at [`{s.base[:7]}`]({s.url}/commit/{s.base}).", ""]
            continue
        out.append(
            f"**{s.total} new commit{'s' if s.total != 1 else ''}** on `{s.branch}` since "
            f"[`{s.base[:7]}`]({s.url}/commit/{s.base}): "
            f"[compare]({s.url}/compare/{s.base}...{s.head})"
        )
        if s.tags:
            out.append(f"New tags: {', '.join(f'`{escape(t)}`' for t in s.tags)}")
        out += ["", "| Commit | Date | Author | Subject |", "|---|---|---|---|"]
        for c in s.commits:
            out.append(
                f"| [`{c.sha[:7]}`]({s.url}/commit/{c.sha}) | {c.date} | "
                f"{escape(c.author)} | {escape(c.subject)} |"
            )
        if s.total > len(s.commits):
            out.append(f"\n…and {s.total - len(s.commits)} older; see the compare link.")
        out.append("")
    for r in releases:
        out.append(f"## {r.name} releases")
        if r.note:
            out.append(f"_{r.note}_")
        out.append("")
        if r.error:
            out += [f"**Check failed:** `{escape(r.error.splitlines()[-1] if r.error else '')}`", ""]
        elif r.newer:
            out += [f"Current `{r.current}`; newer: {', '.join(f'`{v}`' for v in r.newer)}", ""]
        else:
            out += [f"Up to date at `{r.current}`.", ""]
    return "\n".join(out).rstrip() + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--config", type=Path, default=ROOT / "tools" / "upstream-watch.json")
    parser.add_argument("--cache", type=Path, default=ROOT / "out" / "upstream-watch")
    parser.add_argument("--output", type=Path, help="write the Markdown report here (default: stdout)")
    parser.add_argument("--max-commits", type=int, default=60)
    args = parser.parse_args()

    config = json.loads(args.config.read_text(encoding="utf-8"))
    args.cache.mkdir(parents=True, exist_ok=True)
    sources = [check_source(s, args.cache, args.max_commits) for s in config.get("sources", [])]
    releases = [check_release(r) for r in config.get("releases", [])]

    report = render(sources, releases)
    if args.output:
        args.output.write_text(report, encoding="utf-8")
    else:
        sys.stdout.write(report)

    if any(s.error for s in sources) or any(r.error for r in releases):
        return 1
    if any(s.total for s in sources) or any(r.newer for r in releases):
        return 0
    return NOTHING_NEW


if __name__ == "__main__":
    sys.exit(main())
