"""Check staged paths or every new public commit before publishing."""

import argparse
from pathlib import Path, PurePosixPath
import re
import subprocess


ROOT = Path(__file__).resolve().parents[1]
PUBLIC_MARKDOWN = {"README.md", "docs/THIRD_PARTY.md"}
PRIVATE_DIRECTORIES = {
    ".agents", ".aws", ".codex", ".codex-tools", ".tzdata", "audit", "audits",
    "build", "dist", "experiments", "implement", "internal", "out", "private",
    "research", "target", "__pycache__",
}
PRIVATE_SUFFIXES = {
    ".db", ".db-shm", ".db-wal", ".key", ".log", ".pdb", ".pem", ".pfx",
}
PRIVATE_NAME = re.compile(
    r"^(?:\.env(?:\.|$)|whatsapp-web-|whatagram_new_icon\.|credentials(?:\.|$))"
)


def git(*arguments):
    return subprocess.check_output(["git", *arguments], cwd=ROOT)


def paths(*arguments):
    return git(*arguments).decode("utf-8").split("\0")


def is_private(name):
    path = PurePosixPath(name.lower())
    if path.suffix == ".md":
        return name not in PUBLIC_MARKDOWN
    if path.parts[0] == "docs":
        return len(path.parts) != 3 or path.parts[1] != "screenshots" or path.suffix != ".png"
    return (
        not PRIVATE_DIRECTORIES.isdisjoint(path.parts[:-1])
        or path.suffix in PRIVATE_SUFFIXES
        or bool(PRIVATE_NAME.match(path.name))
    )


def check(label, names):
    violations = sorted(name for name in names if name and is_private(name))
    for name in violations:
        print(f"{label}: internal or unapproved path {name}")
    return bool(violations)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--staged", action="store_true")
    mode.add_argument("--range", metavar="BASE..TIP")
    args = parser.parse_args()
    if args.staged:
        return check("index", paths("ls-files", "-z"))
    base, _, tip = args.range.partition("..")
    if not base or not tip or tip.startswith("."):
        parser.error("expected BASE..TIP")
    commits = git("rev-list", args.range, "--").decode("ascii").splitlines()
    tip = git("rev-parse", "--verify", tip + "^{commit}")
    tip = tip.decode("ascii").strip()
    if tip not in commits:
        commits.append(tip)
    violations = False
    for sha in commits:
        violations |= check(sha, paths("ls-tree", "-rz", "--name-only", sha))
    if not violations:
        print(f"Reviewed public paths in {len(commits)} commit(s).")
    return violations


if __name__ == "__main__":
    raise SystemExit(main())
