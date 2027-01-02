#!/usr/bin/env python3
"""Prints the PRISM_* dependency roots of an extracted dependency bundle
(tools/fetch_deps.py), one NAME=value per line, for GITHUB_ENV or a step's
environment.

    python tools/bundle_env.py <prefix>

The dependencies share one prefix, so every root is that prefix; the folders
below it are those the bundle's description (share/prism-rt-deps/*.json)
gives for a file of each component. What a bundle does not hold (vk_oidn,
nanobind, the Vulkan SDK, the scene plugins) keeps its own variables.
"""

from __future__ import annotations

import json
import sys
from pathlib import Path

DESCRIPTION = "share/prism-rt-deps"
# (variables, a file of the component); the root is the prefix.
ROOTS = (
    (("PRISM_OPENUSD_ROOT", "PRISM_USD_ROOT"), "pxrConfig.cmake"),
    (("PRISM_OPENSUBDIV_ROOT",), "lib/cmake/OpenSubdiv/OpenSubdivConfig.cmake"),
    (("PRISM_MATERIALX_ROOT",), "lib/cmake/MaterialX/MaterialXConfig.cmake"),
    (("PRISM_TBB_ROOT",), "include/tbb/tbb.h"),
    (("PRISM_EMBREE_ROOT",), "include/embree4/rtcore.h"),
    (("PRISM_MDL_SDK_ROOT",), "include/mi/mdl_sdk.h"),
    (("PRISM_OIDN_ROOT",), "include/OpenImageDenoise/oidn.h"),
    (("PRISM_OPENVDB_ROOT",), "include/openvdb/openvdb.h"),
    (("PRISM_IMAGE_DEPS_PREFIX",), "include/OpenImageIO/imageio.h"),
)
# Of some platforms or profiles only: (variable, a file, what the variable names).
OPTIONAL = (
    ("PRISM_TBB_REDIST", "bin/tbb12.dll", "bin"),
    ("PRISM_EMBREE_RUNTIME_DIR", "bin/embree4.dll", "bin"),
    ("PRISM_OIDN_RUNTIME", "bin/OpenImageDenoise.dll", "bin"),
    ("PRISM_OPENVDB_RUNTIME", "bin/openvdb.dll", "bin"),
    ("PRISM_PYTHON_ROOT", "python/python.exe", "python"),
    ("PRISM_PYTHON_PREFIX", "bin/python3", ""),
    ("PRISM_USDVIEW", "lib/python/usdview.py", "lib/python/usdview.py"),
    ("PRISM_DXC", "bin/dxc", "bin/dxc"),
    ("PRISM_SPIRV_CROSS_ROOT", "lib/libspirv-cross-msl.a", ""),
)


def bundle_files(prefix: Path) -> set[str]:
    """Every file the bundle's description names, relative to the prefix."""
    groups = [path for path in (prefix / DESCRIPTION).glob("*.json") if path.name != "manifest.json"]
    if not groups or not (prefix / DESCRIPTION / "manifest.json").is_file():
        raise SystemExit(f"{prefix}: not a dependency bundle (no {DESCRIPTION})")
    return {file for path in groups for file in json.loads(path.read_text(encoding="utf-8"))["files"]}


def environment(prefix: Path) -> dict[str, str]:
    files = bundle_files(prefix)
    root = prefix.resolve().as_posix()
    missing = [file for _, file in ROOTS if file not in files]
    if missing:
        raise SystemExit(f"{prefix}: the description names no {', '.join(missing)}")
    values = {"PRISM_DEPS_PREFIX": root}
    values.update({name: root for names, _ in ROOTS for name in names})
    values["PRISM_IMAGE_DEPS_BIN"] = f"{root}/bin"
    values.update({name: f"{root}/{path}" if path else root for name, file, path in OPTIONAL if file in files})
    return values


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    for name, value in environment(Path(sys.argv[1])).items():
        print(f"{name}={value}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
