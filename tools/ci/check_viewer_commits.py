#!/usr/bin/env python3
"""Checks that anybody can fetch the two commits of PrismRT Viewer that tools/deps.json pins.

The package builds clone them near their end; this check runs at their start.

usage: check_viewer_commits.py [--attempts N]
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/ci"))
import retry  # noqa: E402


def missing_commits(viewer: dict, attempts: int) -> list[str]:
    """The pinned commits that a visitor without an account cannot fetch from GitHub."""
    missing = []
    os.environ["GIT_TERMINAL_PROMPT"] = "0"
    with tempfile.TemporaryDirectory() as folder:
        subprocess.run(["git", "init", "--quiet", "--bare", folder], check=True)
        for repository, commit in ((viewer["repository"], viewer["commit"]),
                                   (viewer["host_repository"], viewer["host_commit"])):
            command = ["git", "-C", folder, "-c", "credential.helper=", "fetch", "--quiet", "--depth", "1",
                       f"https://github.com/{repository}.git", commit]
            if retry.run(command, attempts, delay=5, max_delay=60):
                missing.append(f"{repository} {commit}")
    return missing


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--attempts", type=int, default=4)
    args = parser.parse_args()
    pins = json.loads((ROOT / "tools/deps.json").read_text(encoding="utf-8"))["viewer"]
    missing = missing_commits(pins, args.attempts)
    for name in missing:
        print(f"::error::cannot fetch the commit of tools/deps.json: {name}")
    if not missing:
        print("GitHub has the viewer's commits")
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main())
