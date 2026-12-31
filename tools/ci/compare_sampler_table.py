#!/usr/bin/env python3
"""Compares the texture sampler's pinned table with this build's OpenImageIO.

    python3 tools/ci/compare_sampler_table.py BUILD_DIR [--config RelWithDebInfo]

prism_native_sampler_test leaves its table out, and ends as skipped, with an
OpenImageIO version the table was not checked with. This runs the test as CTest
registers it, with --compare: the exit status is that run's. The test then
writes the table of this build to a temporary file, and the script prints how
far its values are from the pinned ones, in units in the last place, and the
rows that differ.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

TEST = "prism_native_sampler_test"


def registered(build_dir: Path, config: str) -> tuple[list[str], dict[str, str]]:
    """The test's command and environment, from CTest."""
    ctest = shutil.which("ctest")
    if not ctest:
        raise SystemExit("error: ctest is not on the PATH")
    listing = subprocess.run([ctest, "--test-dir", str(build_dir), "-C", config, "-R", f"^{TEST}$", "--show-only=json-v1"],
                             check=True, capture_output=True, text=True).stdout
    tests = json.loads(listing)["tests"]
    if len(tests) != 1 or len(tests[0].get("command", [])) != 3:
        raise SystemExit(f"error: {TEST} is not registered in {build_dir} with its two files, or not built")
    environment = dict(os.environ)
    for entry in tests[0].get("properties", []):
        if entry["name"] == "ENVIRONMENT":
            environment.update(value.split("=", 1) for value in entry["value"])
    return tests[0]["command"], environment


def rows(table: Path) -> dict[str, list[str]]:
    """The hex floats of each lookup ("<texture> <query>")."""
    lines = [line.split() for line in table.read_text(encoding="utf-8").splitlines() if line and not line.startswith("#")]
    return {" ".join(words[:2]): words[2:] for words in lines}


def ordered(value: str) -> int:
    """A float's bits as a number that grows with the float; both zeros are 0."""
    bits = int(value, 16)
    return -(bits & 0x7FFFFFFF) if bits >> 31 else bits


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("build_dir", type=Path)
    parser.add_argument("--config", default="RelWithDebInfo")
    args = parser.parse_args()

    (program, fixtures, table), environment = registered(args.build_dir.resolve(), args.config)
    status = subprocess.run([program, fixtures, table, "--compare"], env=environment).returncode
    print(f"sampler table: {TEST} --compare ended with {status} ({'the table holds' if status == 0 else 'FAILED'})", flush=True)

    with tempfile.TemporaryDirectory() as folder:
        written = Path(folder) / "lookups.txt"
        if subprocess.run([program, fixtures, str(written), "--write"], env=environment).returncode != 0:
            print("sampler table: the test cannot write the table of this build")
            return status or 1
        pinned, here = rows(Path(table)), rows(written)
    if pinned.keys() != here.keys():
        print(f"sampler table: the pinned table has {len(pinned)} rows, this build's {len(here)}, not of the same lookups")
        return status or 1
    distances = {name: max(abs(ordered(a) - ordered(b)) for a, b in zip(pinned[name], here[name], strict=True))
                 for name in pinned}
    different = [name for name, distance in distances.items() if distance]
    print(f"sampler table: {len(different)} of {len(pinned)} rows differ, by at most {max(distances.values())} units in the "
          "last place (the test allows 4)")
    for name in different:
        print(f"  {name}: {distances[name]} units, pinned {' '.join(pinned[name])}, here {' '.join(here[name])}")
    return status


if __name__ == "__main__":
    sys.exit(main())
