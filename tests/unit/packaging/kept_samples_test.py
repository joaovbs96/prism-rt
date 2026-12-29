#!/usr/bin/env python3
"""The scenes that assets/scenes keeps for the tests and examples, and the car paint of assets/materials, are the same
files as in the sample scenes (tools/fetch_samples.py). Skipped (exit code 77) when these are not fetched.

usage: kept_samples_test.py
"""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
SCENES = ROOT / "external/samples/scenes"
KEPT = [*(ROOT / "assets/scenes").iterdir()]
if (SCENES / "ShaderballCarPaint").is_dir():  # not in a trial build (tools/ci/local_samples.py)
    KEPT.append(ROOT / "assets/materials/open_pbr_car_paint.mtlx")


def content(path: Path) -> bytes:
    # Git can write the text files of a checkout with the line ends of the system.
    data = path.read_bytes()
    return data if path.suffix == ".exr" else data.replace(b"\r\n", b"\n")


def main() -> int:
    if not list(SCENES.glob("*/*.usda")):
        print("skipped: the sample scenes are not fetched (tools/fetch_samples.py)")
        return 77
    problems = []
    for kept in sorted(KEPT):
        found = list(SCENES.glob(f"*/{kept.name}"))
        if len(found) != 1:
            problems.append(f"{len(found)} sample scenes have {kept.name}")
        elif content(found[0]) != content(kept):
            problems.append(f"{kept.relative_to(ROOT)} differs from {found[0].relative_to(ROOT)}")
    if problems:
        print("FAILED: " + "; ".join(problems), file=sys.stderr)
        return 1
    print("kept samples: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
