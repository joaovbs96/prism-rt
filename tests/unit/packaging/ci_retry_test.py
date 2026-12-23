#!/usr/bin/env python3
"""Tests tools/ci/retry.py: the backoff and its cap, the step summary's lines,
the status of the last attempt, and the install prefix of a failed attempt,
which is deleted before the next one and kept after the last.

usage: ci_retry_test.py
"""
import contextlib
import io
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/ci"))
import retry  # noqa: E402

# Counts its runs in argv[1] and succeeds from run argv[2] on.
FLAKY = """
import sys
from pathlib import Path
counter = Path(sys.argv[1])
runs = int(counter.read_text()) + 1 if counter.exists() else 1
counter.write_text(str(runs))
sys.exit(0 if runs >= int(sys.argv[2]) else 3)
"""
# Like the dependency scripts: refuses a prefix that exists, and fails its first run half-way.
INSTALL = """
import sys
from pathlib import Path
prefix, first = Path(sys.argv[1]), Path(sys.argv[2])
if prefix.exists():
    sys.exit(4)
prefix.mkdir()
(prefix / "part").write_text("")
if not first.exists():
    first.write_text("")
    sys.exit(3)
(prefix / "done").write_text("")
"""


def check(condition: bool, what: str) -> None:
    if not condition:
        print(f"FAILED: {what}", file=sys.stderr)
        sys.exit(1)


def test_backoff(base: Path) -> None:
    counter, summary = base / "runs", base / "summary.md"
    waits: list[float] = []
    flaky = [sys.executable, "-c", FLAKY, str(counter)]
    status = retry.run(flaky + ["3"], 4, 5, 60, "Build X", sleep=waits.append, summary_file=str(summary))
    check(status == 0 and waits == [5, 10], f"succeeds on the third run after 5 and 10 s (got {status}, {waits})")
    check(summary.read_text().count("**Build X**") == 2, "each retry is a line of the step summary")
    counter.unlink()
    waits.clear()
    status = retry.run(flaky + ["9"], 3, 5, 8, sleep=waits.append)
    check(status == 3 and waits == [5, 8], f"ends with the last status and a capped delay (got {status}, {waits})")


def test_leftovers(base: Path) -> None:
    def install(name: str, *options: str) -> tuple[int, Path]:
        prefix = base / name / "tool-1.2"
        prefix.parent.mkdir()
        (prefix.parent / "other-1.2").mkdir()
        command = [sys.executable, str(ROOT / "tools/ci/retry.py"), "--attempts", "2", "--delay", "0", *options, "--",
                   sys.executable, "-c", INSTALL, str(prefix), str(base / f"{name}.first")]
        environment = {**os.environ, "GITHUB_STEP_SUMMARY": str(base / f"{name}.md")}
        return subprocess.run(command, env=environment, stdout=subprocess.DEVNULL).returncode, prefix

    status, prefix = install("kept")
    check(status == 4, f"a prefix left by the first run stops the second (got {status})")
    status, prefix = install("removed", "--remove", str(base / "removed/tool-*"), "--summary", "Tool")
    check(status == 0 and (prefix / "done").is_file(), f"--remove deletes the prefix first (got {status})")
    check((prefix.parent / "other-1.2").is_dir(), "--remove deletes only what matches")
    check("**Tool**" in (base / "removed.md").read_text(), "the summary file comes from GITHUB_STEP_SUMMARY")


def main() -> int:
    with tempfile.TemporaryDirectory() as directory:
        with contextlib.redirect_stdout(io.StringIO()):  # its workflow warnings
            test_backoff(Path(directory))
        test_leftovers(Path(directory))
    print("ci retry: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
