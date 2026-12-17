"""Checks that a test split into one CTest test per case registers every case
the test has, and no case it does not have.

    python check_split_cases.py [--pytest] --parts A B ... -- <command that lists the cases>

The command lists the cases, one per line: a test binary's case names, or,
with --pytest, `pytest --collect-only -q`, whose node ids are reduced to
their test functions (test_<part>, parameters dropped).
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys


def listed_cases(output: str, pytest: bool) -> set[str]:
    cases = set()
    for line in output.splitlines():
        line = line.strip()
        if not line:
            continue
        if pytest:
            if "::" not in line:
                continue  # the summary line
            function = re.sub(r"\[.*\]$", "", line.rsplit("::", 1)[1])
            cases.add(function[len("test_"):] if function.startswith("test_") else function)
        else:
            cases.add(line)
    return cases


def main() -> int:
    if "--" not in sys.argv:
        print(__doc__, file=sys.stderr)
        return 2
    split = sys.argv.index("--")
    parser = argparse.ArgumentParser()
    parser.add_argument("--pytest", action="store_true")
    parser.add_argument("--parts", nargs="+", required=True)
    args = parser.parse_args(sys.argv[1:split])
    listed = subprocess.run(sys.argv[split + 1:], capture_output=True, text=True)
    if listed.returncode != 0:
        print(listed.stdout + listed.stderr, file=sys.stderr)
        return 1
    cases = listed_cases(listed.stdout, args.pytest)
    parts = set(args.parts)
    unregistered, unknown = sorted(cases - parts), sorted(parts - cases)
    if unregistered:
        print(f"cases without a test of their own (add them to the CMake list): {', '.join(unregistered)}")
    if unknown:
        print(f"tests of cases the test no longer has: {', '.join(unknown)}")
    if not cases or unregistered or unknown:
        return 1
    print(f"split cases: ok ({len(cases)} cases)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
