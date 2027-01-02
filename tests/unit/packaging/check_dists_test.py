#!/usr/bin/env python3
"""Tests tools/ci/check_dists.py's checks of the members on made-up wheels:
- a wheel holding the prism library (libprism.so, prism.dll or libprism.dylib
  in <package>/bin/) must carry the library's licences; a wheel without the
  library needs none;
- each library of a Linux wheel must have its licence file in the same wheel;
- the wheels must hold the files of CI's build options and USD's dome texture, and the
  glTF and OBJ plugins' library only where tools/deps.json ships them.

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
DOME = f"prismrt_core/usd/lib/{check_dists.DEFAULT_DOME_TEXTURE}"
# (distribution, platform, members, files of build options expected missing)
OPTION_CASES = [
    ("prismrt", WINDOWS, ["prismrt/bin/prism.dll", "prismrt/bin/prism_shaders.pack"], 0),
    ("prismrt", LINUX, ["prismrt/bin/libprism.so", "prismrt/bin/prism_shaders.pack.txt"], 1),
    ("prismrt", MACOS, ["prismrt/bin/libprism.dylib"], 0),
    ("prismrt-core", WINDOWS, ["prismrt_core/bin/openvdb.dll", "prismrt_core/bin/fileformatUtils.dll", DOME], 0),
    ("prismrt-core", WINDOWS, ["prismrt_core/bin/openvdb.dll", "prismrt_core/bin/fileformatUtils.dll"], 1),
    ("prismrt-core", LINUX, ["prismrt_core/bin/libopenvdb-prism.so.14.0", "prismrt_core/bin/libfileformatUtils-prism.so",
                             DOME], 0),
    ("prismrt-core", MACOS, ["prismrt_core/bin/libopenvdb.14.0.dylib", "prismrt_core/bin/libfileformatUtils.dylib", DOME], 0),
    ("prismrt-core", LINUX, ["prismrt_core/licenses/OpenVDB-LICENSE", "prismrt_core/bin/libtbb.so.12", DOME], 2),
    ("prismrt-mdl", LINUX, ["prismrt_mdl/mdl/lib/libmdl_sdk.so"], 0),
]
WITHOUT_FILE_FORMATS = ["prismrt_core/bin/openvdb.dll", DOME]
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
    ("OpenVDB and the scene plugins",
     ["bin/libopenvdb-prism.so.14.0", "bin/libfileformatUtils-prism.so", "usd/plugin/usd/libusdGltf.so",
      "usd/plugin/usd/libusdObj.so", "usd/plugin/usd/usdPbrt.so", "usd/plugin/usd/usdMitsuba.so",
      "licenses/OpenVDB-LICENSE", "licenses/usd-fileformats-LICENSE-2.0.txt",
      "licenses/usdPbrt-LICENSE.txt", "licenses/usdMitsuba-LICENSE.txt"], []),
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
    check_dists.ships_file_formats = lambda: False
    missing = check_dists.missing_option_files(WITHOUT_FILE_FORMATS, "prismrt-core", WINDOWS)
    if missing:
        print(f"FAILED: glTF and OBJ plugins that do not ship are missed: {missing}")
        failures += 1
    check_dists.ships_file_formats = lambda: True
    for distribution, platform, members, expected in OPTION_CASES + [("prismrt-core", WINDOWS, WITHOUT_FILE_FORMATS, 1)]:
        missing = check_dists.missing_option_files(members, distribution, platform)
        if len(missing) != expected:
            print(f"FAILED: {distribution} {platform} {members}: missing {missing}, expected {expected}")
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
