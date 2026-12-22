#!/usr/bin/env python3
"""Tests tools/build_wheel.py's licences of the bundled dependencies on
made-up prefixes: each prefix holds its licence files where its own install
puts them (OWN_FOLDER, else its top level), or in share/licenses/<name>/ as
prism-rt-deps installs them; both must be found. A component that two of the
split wheels hold must have its licence in both (SPLIT).

usage: wheel_licenses_test.py
"""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import build_wheel  # noqa: E402

# (component, prefix folder, share/licenses name, file, the wheel's licence file)
FILES = [
    ("oneTBB", "onetbb", "onetbb", "LICENSE.txt", "oneTBB-LICENSE.txt"),
    ("oneTBB", "onetbb", "onetbb", "third-party-programs.txt", "oneTBB-third-party-programs.txt"),
    ("MaterialX", "mtlx", "materialx", "LICENSE", "MaterialX-LICENSE"),
    ("MaterialX", "mtlx", "materialx", "THIRD-PARTY.md", "MaterialX-THIRD-PARTY.md"),
    ("OpenSubdiv", "osd", "opensubdiv", "LICENSE.txt", "OpenSubdiv-LICENSE.txt"),
    ("OpenUSD", "usd", "openusd", "LICENSE.txt", "OpenUSD-LICENSE.txt"),
    ("OpenUSD-NOTICE", "usd", "openusd", "NOTICE.txt", "OpenUSD-NOTICE.txt"),
    ("MDL-SDK-LICENSE", "mdl", "mdl-sdk", "LICENSE.md", "MDL-SDK-LICENSE.md"),
    ("MDL-SDK-LICENSE_THIRDPARTY", "mdl", "mdl-sdk", "LICENSE_THIRDPARTY.md", "MDL-SDK-LICENSE_THIRDPARTY.md"),
    ("MDL-SDK-LICENSE_IMAGES", "mdl", "mdl-sdk", "LICENSE_IMAGES.md", "MDL-SDK-LICENSE_IMAGES.md"),
    ("OpenVDB", "vdb", "openvdb", "LICENSE", "OpenVDB-LICENSE"),
    ("OpenVDB", "vdb", "openvdb", "THIRD-PARTY.md", "OpenVDB-THIRD-PARTY.md"),
]
OWN_FOLDER = {"vdb": "share/doc/OpenVDB"}
# Compiled into the prism library, and in the core wheel: OpenVDB's library, OpenUSD's OpenSubdiv.
SPLIT = ("OpenVDB-LICENSE", "OpenVDB-THIRD-PARTY.md", "OpenSubdiv-LICENSE.txt")


def check(layout: str) -> list[str]:
    with tempfile.TemporaryDirectory() as directory:
        base = Path(directory)
        for _, folder, name, file, _ in FILES:
            own = OWN_FOLDER.get(folder, "")
            path = base / folder / (own if layout == "own install" else f"share/licenses/{name}") / file
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(f"{folder} {file}\n", encoding="utf-8")
        runtime = {"tbbRuntime": str(base / "onetbb/redist/lib/libtbb"), "embreeRuntime": str(base / "embree/lib"),
                   "mdlSdkRoot": str(base / "mdl"), "materialXRoot": str(base / "mtlx"),
                   "openSubdivRoot": str(base / "osd"), "usdRoot": str(base / "usd"),
                   "openvdbRuntime": str(base / "vdb/lib")}
        stage = base / "stage"
        absent = build_wheel.licenses(stage, runtime, {}, base / "image/bin", True)
        problems = [f"{layout}: {c} not found" for c in dict.fromkeys(f[0] for f in FILES) if c in absent]
        for _, folder, _, file, wheel_name in FILES:
            copied = stage / "prismrt/licenses" / wheel_name
            if not copied.is_file() or copied.read_text(encoding="utf-8") != f"{folder} {file}\n":
                problems.append(f"{layout}: {wheel_name} is not the prefix's {file}")
        return problems


def main() -> int:
    # No scene plugins in the made-up prefixes.
    build_wheel.scene_plugins = lambda cache, extension: []
    problems = check("own install") + check("share/licenses")
    for name in SPLIT:
        wheels = build_wheel.split_destination(Path("licenses") / name)
        if wheels != ["prismrt", "prismrt_core"]:
            problems.append(f"{name} goes to {wheels}")
    for problem in problems:
        print(problem)
    if problems:
        return 1
    print("wheel licences: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
