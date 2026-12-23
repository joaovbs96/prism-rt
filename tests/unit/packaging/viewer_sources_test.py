#!/usr/bin/env python3
"""Tests that CI's public log shows nothing of the viewer's private sources:
tools/build_viewer.py writes the output of their builds to its log file only, and
tools/ci/fetch_viewer.py gets a commit without showing what Git says and deletes the
key, also when it fails.

usage: viewer_sources_test.py
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
PRIVATE = "private words"
# Each runs in a process of its own, so that the output of its children counts too.
BUILD = """
import sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
import build_viewer
code = "import sys; print(sys.argv[1]); print(sys.argv[1], file=sys.stderr); sys.exit(int(sys.argv[2]))"
build_viewer.run_private("step", [sys.executable, "-c", code, *sys.argv[3:]], Path(sys.argv[2]))
"""
FETCH = """
import sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
import fetch_viewer
fetch_viewer.fetch("VIEWER", sys.argv[2], Path(sys.argv[3]))
"""


def check(condition: bool, what: str) -> None:
    if not condition:
        print(f"FAILED: {what}", file=sys.stderr)
        sys.exit(1)


def python(code: str, *args, **environment: str) -> subprocess.CompletedProcess:
    return subprocess.run([sys.executable, "-B", "-c", code, *map(str, args)], stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, text=True, env={**os.environ, **environment})


def git(folder: Path, *args: str) -> str:
    options = ("user.name=test", "user.email=test@example.com", "commit.gpgsign=false")
    return subprocess.run(["git", "-C", str(folder), *(word for option in options for word in ("-c", option)), *args],
                          check=True, capture_output=True, text=True).stdout.strip()


def test_build(base: Path) -> None:
    log = base / "output.log"
    for status in (0, 3):
        result = python(BUILD, ROOT / "tools", log, PRIVATE, status)
        check(result.returncode == (1 if status else 0), f"a build with exit {status}: {result}")
        check(result.stdout.strip() == f"step: exit {status}, output in {log}", f"only the exit status is shown: {result}")
    check(log.read_text().splitlines().count(PRIVATE) == 4, "the log file holds the output of both builds")


def test_fetch(base: Path) -> None:
    source, temporary = base / "sources/owner/viewer.git", base / "temporary"
    source.mkdir(parents=True)
    temporary.mkdir()
    git(source, "init", "--quiet")
    (source / "file").write_text("content\n")
    git(source, "add", "file")
    git(source, "commit", "--quiet", "-m", PRIVATE)
    commit = git(source, "rev-parse", "HEAD")
    # The repositories of this folder in place of GitHub's.
    environment = {"GIT_CONFIG_COUNT": "1", "GIT_CONFIG_KEY_0": f"url.{(base / 'sources').as_uri()}/.insteadOf",
                   "GIT_CONFIG_VALUE_0": "git@github.com:", "VIEWER_REPOSITORY": "owner/viewer", "VIEWER_KEY": "key",
                   **{name: str(temporary) for name in ("TEMP", "TMP", "TMPDIR")}}
    for attempt in range(2):
        result = python(FETCH, ROOT / "tools/ci", commit, base / "viewer", **environment)
        check(result.returncode == 0 and not result.stdout, f"attempt {attempt} says nothing: {result}")
        check(git(base / "viewer", "rev-parse", "HEAD") == commit and (base / "viewer/file").is_file(), "the commit")
    result = python(FETCH, ROOT / "tools/ci", "0" * 40, base / "viewer", **environment)
    check(result.returncode == 1 and result.stdout.startswith("Git could not get 0000"), f"no such commit: {result}")
    check("owner/viewer" not in result.stdout, f"the repository's name is not shown: {result}")
    check(not list(temporary.iterdir()), "no key stays on the disk")
    result = python(FETCH, ROOT / "tools/ci", commit, base / "viewer", **{**environment, "VIEWER_KEY": ""})
    check(result.returncode == 1 and "VIEWER_KEY" in result.stdout, f"no key: {result}")


def main() -> int:
    with tempfile.TemporaryDirectory() as directory:
        base = Path(directory).resolve()
        test_build(base)
        test_fetch(base)
    print("viewer sources: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
