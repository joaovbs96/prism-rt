#!/usr/bin/env python3
"""Fetches the prebuilt dependency stack the submodule pins (external/prism-rt-deps), checked against
tools/deps.lock.json. Arguments go to external/prism-rt-deps/consume/fetch_deps.py.

  python tools/fetch_deps.py --profile full             download, verify, extract; prints the prefix
  python tools/fetch_deps.py --profile full --update-lock   write the lock after moving the submodule
"""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SUBMODULE = ROOT / "external" / "prism-rt-deps"
LOCK = ROOT / "tools" / "deps.lock.json"


def main():
    script = SUBMODULE / "consume" / "fetch_deps.py"
    if not script.exists():
        print("external/prism-rt-deps is empty: run `git submodule update --init --recursive`", file=sys.stderr)
        return 1
    args = sys.argv[1:]
    if "--update-lock" in args:
        i = args.index("--update-lock")
        if i + 1 >= len(args) or args[i + 1].startswith("--"):
            args.insert(i + 1, str(LOCK))
    elif "--run" in args:
        args.append("--no-lock")  # a candidate run is not in the lock
    elif "--lock" not in args and "--print-env" not in args and LOCK.exists():
        args += ["--lock", str(LOCK)]
    return subprocess.run([sys.executable, str(script), "--repo-root", str(SUBMODULE), *args]).returncode


if __name__ == "__main__":
    sys.exit(main())
