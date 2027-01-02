#!/usr/bin/env python3
"""Tests what the Linux and macOS packages copy from USD's lib folder to
usd/lib, and from the private Python's bin and lib folders, on made-up
prefixes (tools/build_wheel.py): all of it when the component has a prefix of
its own; only its own files when it shares one merged prefix with the other
dependencies (as prism-rt-deps installs them).

usage: package_usd_lib_test.py
"""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import build_wheel  # noqa: E402

USD = ["libusd_tf.so", "libusd_usd.so", "python", "usd"]
PYTHON = ["libpython3.12.so.1.0", "libpython3.so", "python3.12"]
OTHERS = ["cmake", "libMaterialXCore.so.1.39.5", "libOpenImageIO.so.3.1", "libmdl_sdk.so", "nv_openimageio.so",
          "tcl8.6"]
PROGRAMS = ["python3", "python3.12"]
OTHER_PROGRAMS = ["pip3", "python3-config", "usdcat"]


def make(lib: Path, names: list[str]) -> None:
    lib.mkdir(parents=True)
    for name in names:
        if ".so" in name or lib.name == "bin":
            (lib / name).write_bytes(b"")
        else:
            (lib / name).mkdir()


def main() -> int:
    problems = []
    with tempfile.TemporaryDirectory() as directory:
        base = Path(directory)
        separate, merged, mdl = base / "usd", base / "prefix", base / "mdl"
        make(separate / "lib", USD + ["libextra.so"])
        make(merged / "lib", USD + OTHERS + PYTHON)
        make(merged / "bin", PROGRAMS + OTHER_PROGRAMS)
        make(base / "python/lib", PYTHON + ["tcl8.6"])
        make(base / "python/bin", PROGRAMS + OTHER_PROGRAMS)
        make(mdl / "lib", ["libmdl_sdk.so"])
        cases = (("separate", separate, [mdl], sorted(USD + ["libextra.so"])),
                 ("merged", merged, [merged], sorted(USD)))
        for name, usd_root, others, expected in cases:
            got = sorted(entry.name for entry in build_wheel.usd_library_entries(usd_root, others))
            if got != expected:
                problems.append(f"{name}: copies {got}, not {expected}")
        cases = (("separate", base / "python", PROGRAMS + OTHER_PROGRAMS + PYTHON + ["tcl8.6"]),
                 ("merged", merged, PROGRAMS + PYTHON))
        for name, python_root, expected in cases:
            got = sorted(entry.name for entry in build_wheel.python_entries(python_root, [merged]))
            if got != sorted(expected):
                problems.append(f"{name}: copies {got} of Python, not {sorted(expected)}")
    for problem in problems:
        print(problem)
    if problems:
        return 1
    print("package usd lib: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
