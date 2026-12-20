#!/usr/bin/env python3
"""Tests tools/ci/retry.py: the backoff, the cap on the delay and the step
summary note of a retried command, and the status of the last attempt.

usage: ci_retry_test.py
"""
import sys
import tempfile
import textwrap
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/ci"))
import retry  # noqa: E402


def check(condition: bool, what: str) -> None:
    if not condition:
        print(f"FAILED: {what}")
        sys.exit(1)


def test_retry(base: Path) -> None:
    counter = base / "count"
    script = base / "flaky.py"
    script.write_text(textwrap.dedent(f"""
        import sys
        from pathlib import Path
        c = Path({str(counter)!r})
        n = int(c.read_text()) + 1 if c.exists() else 1
        c.write_text(str(n))
        sys.exit(0 if n >= int(sys.argv[1]) else 3)
    """), encoding="utf-8")
    waits: list[float] = []
    summary = base / "summary.md"
    status = retry.run([sys.executable, str(script), "3"], 4, 5, 60, "Build X", waits.append, str(summary))
    check(status == 0 and waits == [5, 10], f"succeeds on the third try with backoff 5, 10 (got {status}, {waits})")
    check(summary.read_text().count("Build X") == 2, "each retry is noted in the step summary")
    counter.unlink()
    waits.clear()
    status = retry.run([sys.executable, str(script), "9"], 3, 5, 8, "", waits.append, None)
    check(status == 3 and waits == [5, 8], f"gives up with the last status and a capped delay (got {status}, {waits})")


def main() -> int:
    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        (base / "r").mkdir()
        test_retry(base / "r")
    print("ci retry: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
