#!/usr/bin/env python3
"""Checks that the wheel test's renders are bit-identical on every CPython.

    python compare_wheel_renders.py <version>=<render dir> <version>=<render dir>...

Each <render dir> is the out_wheel folder of one CPython's wheel test
(tests/python/wheel_install_test.py --wheel-dir): one <name>.npy per render.
Every folder must hold the renders of the first one, each with the same shape,
dtype and bytes. Used by tools/ci/test_wheels_macos.sh,
tools/ci/manylinux/test_wheels.sh and the Windows workflow's wheel-renders
job. Needs NumPy.
"""
from __future__ import annotations

import sys
from pathlib import Path

import numpy as np


def main(argv: list[str]) -> int:
    runs = []
    for arg in argv:
        version, sep, folder = arg.partition("=")
        if not sep or not version or not folder:
            print(__doc__.strip().splitlines()[2].strip(), file=sys.stderr)
            return 2
        runs.append((version, Path(folder)))
    if not runs:
        print("error: no renders given", file=sys.stderr)
        return 2
    (first, first_dir), others = runs[0], runs[1:]
    reference = sorted(first_dir.glob("*.npy"))
    if not reference:
        print(f"error: no renders in {first_dir}", file=sys.stderr)
        return 1
    names = [path.name for path in reference]
    problems = []
    for version, folder in others:
        found = sorted(path.name for path in folder.glob("*.npy"))
        if found != names:
            problems.append(f"{version}: renders {found}, expected {names}")
            continue
        for path in reference:
            a, b = np.load(path), np.load(folder / path.name)
            if a.shape != b.shape or a.dtype != b.dtype or a.tobytes() != b.tobytes():
                problems.append(f"{path.stem}: {version} differs from {first}")
    for problem in problems:
        print(f"error: {problem}", file=sys.stderr)
    if problems:
        return 1
    print(f"{len(reference)} renders bit-identical on {', '.join(version for version, _ in runs)}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
