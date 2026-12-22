#!/usr/bin/env python3
"""Tests tools/ci/check_dists.py's licence checks on made-up wheels:
- a wheel holding the prism library (libprism.so, prism.dll or libprism.dylib
  in <package>/bin/) must carry the library's licences; a wheel without the
  library needs none;
- each library of a Linux wheel must have its licence file in the same wheel.

usage: check_dists_test.py
"""
import sys
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/ci"))
import check_dists  # noqa: E402

LICENCES = [f"licenses/{name}" for name in check_dists.PRISM_LIBRARY_LICENSES]
# (name, files under the package folder, licences expected missing)
CASES = [
    ("Linux library with its licences", ["bin/libprism.so", *LICENCES], 0),
    ("Windows library with its licences", ["bin/prism.dll", *LICENCES], 0),
    ("macOS library without licences", ["bin/libprism.dylib"], len(LICENCES)),
    ("library with one licence", ["bin/libprism.so", LICENCES[0]], len(LICENCES) - 1),
    ("no library", ["bin/libtbb.so.12", "licenses/oneTBB-LICENSE.txt"], 0),
    ("library-like names", ["bin/libprism_usd.so", "bin/libprism.so.bak", "resources/libprism.so"], 0),
]
# (name, files under the package folder, the libraries expected to be reported)
BUNDLED = [
    ("a library with its licence", ["bin/libosdCPU-prism.so.3.6.1", "licenses/OpenSubdiv-LICENSE.txt"], []),
    ("a library without its licence", ["bin/libosdCPU-prism.so.3.6.1", "bin/libtbb-prism.so.12",
                                       "licenses/oneTBB-LICENSE.txt"], ["bin/libosdCPU-prism.so.3.6.1"]),
    ("image libraries", ["bin/libpng16-prism.so.16", "bin/libIex-3_4-prism.so.33", "bin/libz-prism.so.1",
                         "licenses/image-libraries/libpng/LICENSE", "licenses/image-libraries/openexr/LICENSE.md"],
     ["bin/libz-prism.so.1"]),
    ("a library from the system", ["bin/libzstd-prism.so.1", "licenses/zstd-LICENSE"], []),
    ("a library the list does not know", ["bin/libnew-prism.so.1", "licenses/new-LICENSE.txt"],
     ["bin/libnew-prism.so.1"]),
    ("the extension modules and DXC", ["_prism.abi3.so", "bin/dxc", "bin/libdxcompiler.so",
                                       "licenses/PrismRT-LICENSE.txt", "licenses/DXC-LICENSE.txt"], []),
    ("Windows and macOS libraries", ["bin/osdCPU.dll", "bin/libosdCPU.dylib"], []),
]


def main() -> int:
    failures = 0
    with tempfile.TemporaryDirectory() as folder:
        for index, (name, files, expected) in enumerate(CASES):
            wheel = Path(folder) / f"case{index}.whl"
            with zipfile.ZipFile(wheel, "w") as archive:
                for member in files:
                    archive.writestr(f"prismrt/{member}", b"x")
                archive.writestr("prismrt-1.0.0.dist-info/METADATA", "Name: prismrt\n")
            with zipfile.ZipFile(wheel) as archive:
                missing = check_dists.missing_library_licenses(archive.namelist())
            if len(missing) != expected:
                print(f"FAILED: {name}: {len(missing)} licence(s) missing, expected {expected}: {missing}")
                failures += 1
    for name, files, expected in BUNDLED:
        members = [f"prismrt_core/{file}" for file in files] + ["prismrt_core-1.0.0.dist-info/METADATA"]
        problems = check_dists.unlicensed_libraries(members)
        if [problem.split(":")[0] for problem in problems] != [f"prismrt_core/{file}" for file in expected]:
            print(f"FAILED: {name}: reported {problems}, expected {expected}")
            failures += 1
    if failures:
        return 1
    print(f"check_dists licence check: ok ({len(CASES) + len(BUNDLED)} cases)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
