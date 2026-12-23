#!/usr/bin/env python3
"""Tests where a macOS or Linux wheel places its libraries (tools/build_wheel.py,
library_folder): the same folders whether each dependency has its own prefix or
one bundle holds them all in one lib."""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
from build_wheel import library_folder  # noqa: E402
from wheel_macos import MDL_LIBRARIES  # noqa: E402

EXPECTED = {
    "libmdl_sdk.so": "mdl/lib",
    "nv_openimageio.so": "mdl/lib",
    "libusd_plug.dylib": "usd/lib",
    "libtbb.12.16.dylib": "bin",
    "libembree4.4.dylib": "bin",
    "libOpenImageIO.3.1.14.dylib": "bin",
    "libOpenImageDenoise_core.2.5.1.dylib": "bin",
    "libMaterialXCore.1.39.6.dylib": "bin",
    "libosdCPU.3.6.1.dylib": "bin",
    "libprism.dylib": "bin",
}
PREFIXES = {"mdl/lib": Path("/deps/mdl/lib"), "usd/lib": Path("/deps/usd/lib"), "bin": Path("/deps/other/lib")}
BUNDLE = Path("/bundle/lib")

failures = 0
for name, folder in EXPECTED.items():
    separate = library_folder(PREFIXES[folder] / name, PREFIXES["mdl/lib"], PREFIXES["usd/lib"], MDL_LIBRARIES)
    bundled = library_folder(BUNDLE / name, BUNDLE, BUNDLE, MDL_LIBRARIES)
    if separate != folder or bundled != folder:
        print(f"FAILED {name}: expected {folder}, separate prefixes {separate}, one bundle {bundled}")
        failures += 1
# A prefix of its own keeps every library it holds, whatever the name.
for name, folder in (("dds.so", "mdl/lib"), ("libboost_python312.dylib", "usd/lib")):
    placed = library_folder(PREFIXES[folder] / name, PREFIXES["mdl/lib"], PREFIXES["usd/lib"], MDL_LIBRARIES)
    if placed != folder:
        print(f"FAILED {name}: expected {folder} from a prefix of its own, got {placed}")
        failures += 1
if failures:
    sys.exit(1)
print("wheel library folders: ok")
