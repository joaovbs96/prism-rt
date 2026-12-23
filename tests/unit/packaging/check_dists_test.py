#!/usr/bin/env python3
"""Tests tools/ci/check_dists.py's checks of the members on made-up wheels: a
wheel holding the prism library (libprism.so, prism.dll or libprism.dylib in
<package>/bin/) must carry the library's licences, a wheel without the library
needs none; and the wheels must hold the files of CI's build options.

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
WINDOWS, LINUX, MACOS = check_dists.PLATFORMS
# (distribution, platform, members, files of build options expected missing)
OPTION_CASES = [
    ("prismrt", WINDOWS, ["prismrt/bin/prism.dll", "prismrt/bin/prism_shaders.pack"], 0),
    ("prismrt", LINUX, ["prismrt/bin/libprism.so", "prismrt/bin/prism_shaders.pack.txt"], 1),
    ("prismrt", MACOS, ["prismrt/bin/libprism.dylib"], 0),
    ("prismrt-core", WINDOWS, ["prismrt_core/bin/openvdb.dll", "prismrt_core/bin/fileformatUtils.dll"], 0),
    ("prismrt-core", LINUX, ["prismrt_core/bin/libopenvdb.so.14.0", "prismrt_core/bin/libfileformatUtils.so"], 0),
    ("prismrt-core", MACOS, ["prismrt_core/bin/libopenvdb.14.0.dylib", "prismrt_core/bin/libfileformatUtils.dylib"], 0),
    ("prismrt-core", LINUX, ["prismrt_core/licenses/OpenVDB-LICENSE", "prismrt_core/bin/libtbb.so.12"], 2),
    ("prismrt-mdl", LINUX, ["prismrt_mdl/mdl/lib/libmdl_sdk.so"], 0),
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
    for distribution, platform, members, expected in OPTION_CASES:
        missing = check_dists.missing_option_files(members, distribution, platform)
        if len(missing) != expected:
            print(f"FAILED: {distribution} {platform} {members}: missing {missing}, expected {expected}")
            failures += 1
    if failures:
        return 1
    print(f"check_dists licence check: ok ({len(CASES)} cases)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
