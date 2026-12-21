#!/usr/bin/env python3
"""Tests what tools/package_linux.py copies from USD's lib folder to usd/lib
on made-up prefixes: all of it when USD has a prefix of its own; only USD's
libraries and its usd and python folders when USD shares one merged prefix
with the other dependencies (as prism-rt-deps installs them).

usage: package_usd_lib_test.py
"""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import package_linux  # noqa: E402

USD = ["libusd_tf.so", "libusd_usd.so", "python", "usd"]
OTHERS = ["cmake", "libMaterialXCore.so.1.39.5", "libOpenImageIO.so.3.1", "libmdl_sdk.so", "nv_openimageio.so",
          "python3.12"]


def make(lib: Path, names: list[str]) -> None:
    lib.mkdir(parents=True)
    for name in names:
        if ".so" in name:
            (lib / name).write_bytes(b"")
        else:
            (lib / name).mkdir()


def main() -> int:
    problems = []
    with tempfile.TemporaryDirectory() as directory:
        base = Path(directory)
        separate, merged, mdl = base / "usd", base / "prefix", base / "mdl"
        make(separate / "lib", USD + ["libextra.so"])
        make(merged / "lib", USD + OTHERS)
        make(mdl / "lib", ["libmdl_sdk.so"])
        cases = (("separate", separate, [mdl], sorted(USD + ["libextra.so"])),
                 ("merged", merged, [merged], sorted(USD)))
        for name, usd_root, others, expected in cases:
            got = sorted(entry.name for entry in package_linux.usd_library_entries(usd_root, others))
            if got != expected:
                problems.append(f"{name}: copies {got}, not {expected}")
    for problem in problems:
        print(problem)
    if problems:
        return 1
    print("package usd lib: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
