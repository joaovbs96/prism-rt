#!/usr/bin/env python3
"""Tests tools/build_wheel.py's licences of the bundled dependencies on
made-up prefixes: each prefix holds its licence files where its own install
puts them (OWN_FOLDER, else its top level), or in share/licenses/<name>/ as
prism-rt-deps installs them; both must be found. A component that two of the
split wheels hold must have its licence in both (SPLIT). The scene plugins are
found with and without a "lib" before their names, with every licence.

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


def check_scene_plugins() -> list[str]:
    components = build_wheel.file_format_components()
    problems = [] if len(components) > 1 else ["the glTF and OBJ plugins have no licences but their own"]
    with tempfile.TemporaryDirectory() as directory:
        base = Path(directory).resolve()
        cache = {}
        for variable, name in build_wheel.SCENE_PLUGINS:
            prefix = base / variable
            cache[variable] = str(prefix)
            ours = name in build_wheel.FILE_FORMAT_PLUGINS
            for file in (f"plugin/usd/{'lib' if ours else ''}{name}.so", f"plugin/usd/{name}/resources/plugInfo.json",
                         *(["lib/libfileformatUtils.so"] if ours else []),
                         *(f"share/licenses/{c}/LICENSE.txt" for c in (components if ours else [name]))):
                (prefix / file).parent.mkdir(parents=True, exist_ok=True)
                (prefix / file).write_text(name, encoding="utf-8")
        plugins = build_wheel.scene_plugins(cache, ".so")
        names = [library.name for _, library in plugins]
        if names != ["usdPbrt.so", "usdMitsuba.so", "libusdGltf.so", "libusdObj.so"]:
            problems.append(f"scene plugins: found {names}")
        folders = build_wheel.scene_plugin_library_folders(plugins)
        if folders != [base / "PRISM_USD_FILEFORMATS_ROOT/lib"]:
            problems.append(f"scene plugins: their libraries are searched in {folders}")
        absent = build_wheel.scene_plugin_licenses(plugins, base / "licenses")
        copied = sorted(file.name for file in (base / "licenses").iterdir())
        if absent or copied != sorted(f"{c}-LICENSE.txt" for c in ["usdPbrt", "usdMitsuba", *components]):
            problems.append(f"scene plugins: absent licences {absent}, copied {copied}")
        for component in components:
            licence = base / "PRISM_USD_FILEFORMATS_ROOT/share/licenses" / component / "LICENSE.txt"
            licence.unlink()
            absent = build_wheel.scene_plugin_licenses(plugins, base / "licenses")
            if absent != [component]:
                problems.append(f"scene plugins: without {component}'s licence, absent is {absent}")
            licence.write_text("", encoding="utf-8")
    return problems


def main() -> int:
    problems = check_scene_plugins()
    # No scene plugins in the prefixes below.
    build_wheel.scene_plugins = lambda cache, extension: []
    problems += check("own install") + check("share/licenses")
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
