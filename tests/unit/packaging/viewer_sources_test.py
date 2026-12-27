#!/usr/bin/env python3
"""Tests where tools/build_viewer.py takes the viewer's and its host's sources from: a clone of
the repository at the pinned commit, or a checkout that was given, which must be at that commit.

usage: viewer_sources_test.py
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import build_viewer  # noqa: E402

REPOSITORY = "owner/viewer"


def check(condition: bool, what: str) -> None:
    if not condition:
        print(f"FAILED: {what}", file=sys.stderr)
        sys.exit(1)


def git(folder: Path, *args: str) -> str:
    options = ("user.name=test", "user.email=test@example.com", "commit.gpgsign=false")
    return subprocess.run(["git", "-C", str(folder), *(word for option in options for word in ("-c", option)), *args],
                          check=True, capture_output=True, text=True).stdout.strip()


def commit(folder: Path, text: str) -> str:
    (folder / "file").write_text(text)
    git(folder, "add", "file")
    git(folder, "commit", "--quiet", "-m", text)
    return git(folder, "rev-parse", "HEAD")


def main() -> int:
    with tempfile.TemporaryDirectory() as directory:
        base = Path(directory).resolve()
        source = base / f"sources/{REPOSITORY}.git"
        source.mkdir(parents=True)
        git(source, "init", "--quiet")
        commits = [commit(source, text) for text in ("first", "second")]
        # The repositories of this folder in place of GitHub's.
        os.environ.update(GIT_CONFIG_COUNT="1", GIT_CONFIG_KEY_0=f"url.{(base / 'sources').as_uri()}/.insteadOf",
                          GIT_CONFIG_VALUE_0="https://github.com/")
        args = argparse.Namespace(work_dir=base / "work", allow_other_commit=False)
        for pin in commits:
            clone = build_viewer.checkout(None, REPOSITORY, pin, args)
            check(clone.is_relative_to(args.work_dir) and git(clone, "rev-parse", "HEAD") == pin, f"a clone at {pin}")
        try:
            build_viewer.checkout(None, REPOSITORY, "0" * 40, args)
            check(False, "a commit that the repository does not have stops the build")
        except subprocess.CalledProcessError:
            pass

        check(build_viewer.checkout(source, REPOSITORY, commits[1], args) == source, "a checkout at the commit")
        try:
            build_viewer.checkout(source, REPOSITORY, commits[0], args)
        except SystemExit as error:
            check(commits[0] in str(error) and commits[1] in str(error), f"the message names both commits: {error}")
        else:
            check(False, "a checkout at another commit stops the build")
        args.allow_other_commit = True
        check(build_viewer.checkout(source, REPOSITORY, commits[0], args) == source, "--allow-other-commit")
    print("viewer sources: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
