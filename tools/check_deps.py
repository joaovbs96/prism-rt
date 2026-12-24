#!/usr/bin/env python3
"""Checks that the repository agrees with the dependency pins: tools/deps.json (PrismRT's own pins) and
external/prism-rt-deps/pins.json (the library pins, from the deps repository the submodule holds).

- pins.json is consistent (every source has a URL part and a hash of the right length): checked by the
  deps repository's own validator.
- The library sections of tools/deps.json that mirror pins.json (until the old build scripts are removed)
  equal it.
- tools/deps.lock.json names the stack of pins.json and the commit the submodule is at.
- materialx.library_digest was taken for the MaterialX version of pins.json.
- The viewer and the glTF and OBJ plugins name whole commits, and each library that the plugins add
  (usd_fileformats.cpm) its SHA-512.
- The Linux package's wheels (python.linux_package) name a SHA-256 each, at the versions python.packages names.
- The current docs mention no other version of a dependency than the pins. A mention is
  "<Name> <version>", also across a table cell ("| OpenUSD | 26.08 |"). Versions match when one is a
  dot-wise prefix of the other (oneTBB "2022.2" matches "2022.2.0"). A line ending in
  "<!-- deps: historical -->" is skipped (measurements made with older builds).
- minimums are ordered and name known dependencies.

Exit code 1 on any mismatch. Run by CTest (prism_deps_consistency_test) and CI.
"""
import argparse
import importlib.util
import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(Path(__file__).resolve().parent))
import deps as deps_reader  # noqa: E402

LOCK = ROOT / "tools" / "deps.lock.json"
SUBMODULE = "external/prism-rt-deps"
DOCS = ["docs/windows_vulkan.md", "docs/deployment.md", "docs/hydra.md", "docs/python.md",
        "docs/python_build.md", "README.md", "tools/package/README.txt"]
HISTORICAL = "<!-- deps: historical -->"


def expected_versions(deps):
    packages = deps["python"]["packages"]
    return {
        "OpenUSD": deps["openusd"]["version"],
        "MaterialX": deps["materialx"]["version"],
        "OpenSubdiv": deps["opensubdiv"]["version"],
        "oneTBB": deps["onetbb"]["version"],
        "Embree": deps["embree"]["version"],
        "Open Image Denoise": deps["oidn"]["version"],
        "OIDN": deps["oidn"]["version"],
        "ISPC": deps["oidn"]["ispc"],
        "vk_oidn": deps["vk_oidn"]["version"],
        "MDL SDK": deps["mdl_sdk"]["version"],
        "Python": deps["python"]["version"],
        "PySide6": packages["PySide6"],
        "PyOpenGL": packages["PyOpenGL"],
        "numpy": packages["numpy"],
        "PyOpenColorIO": packages["opencolorio"],
        "pytest": packages["pytest"],
        "nanobind": deps["nanobind"]["version"],
        "Vulkan SDK": deps["vulkan_sdk"]["version"],
        "OpenImageIO": image_version(deps, "openimageio"),
        "OpenColorIO": image_version(deps, "opencolorio"),
        "zstd": image_version(deps, "zstd"),
        "OpenVDB": deps["openvdb"]["version"],
        "KTX-Software": image_version(deps, "ktx"),
        "libktx": image_version(deps, "ktx"),
    }


def image_version(deps, name):
    """The version of an image library (image_deps.packages) by name."""
    for package in deps["image_deps"]["packages"]:
        if package["name"] == name:
            return package["version"]
    raise KeyError(f"tools/deps.json: image_deps has no {name}")


def check_pins_file(errors):
    """Runs the deps repository's own validator on pins.json."""
    module_path = ROOT / SUBMODULE / "deps_lib" / "pins.py"
    spec = importlib.util.spec_from_file_location("prism_rt_deps_pins", module_path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    pins = module.load_pins(ROOT / SUBMODULE / "pins.json")
    for problem in module.validate_pins(pins):
        errors.append(f"{SUBMODULE}/pins.json: {problem}")
    return pins


def without_comments(value):
    """The value with the "_comment" style keys removed at every level."""
    if isinstance(value, dict):
        return {k: without_comments(v) for k, v in value.items() if not k.startswith("_")}
    if isinstance(value, list):
        return [without_comments(v) for v in value]
    return value


def check_section(name, section, pinned, errors):
    """Every key of a mirrored section equals the pinned one, which may hold more keys. A source hash
    is "sha512" here where pins.json says "source_sha512"."""
    pinned = without_comments(pinned)
    for key, value in without_comments(section).items():
        if not key.startswith("library_digest") and pinned.get(key, pinned.get(f"source_{key}")) != value:
            errors.append(f"tools/deps.json: {name}.{key} differs from {SUBMODULE}/pins.json")


def check_mirror(deps, pins, errors):
    """The library sections that tools/deps.json still carries equal pins.json."""
    for name in deps_reader.LIBRARY_SECTIONS:
        check_section(name, deps.get(name, {}), pins[name], errors)
    python = deps["python"]
    check_section("python", {key: python.get(key) for key in ("version", "packages")}, pins["python"], errors)
    for key in ("linux_package", "macos_package"):
        check_section(f"python.{key}", python.get(key, {}), pins["python"][key], errors)


def gitlink_commit():
    """The commit the submodule is pinned at: its checkout, or the gitlink of HEAD for a tree without one."""
    sub = ROOT / SUBMODULE
    for cmd in (["git", "-C", str(sub), "rev-parse", "HEAD"], ["git", "-C", str(ROOT), "rev-parse", f"HEAD:{SUBMODULE}"]):
        if cmd[2] == str(sub) and not (sub / ".git").exists():
            continue
        try:
            return subprocess.run(cmd, capture_output=True, text=True, check=True).stdout.strip()
        except (OSError, subprocess.CalledProcessError):
            continue
    return None


def check_lock(pins, errors):
    """tools/deps.lock.json (written by tools/fetch_deps.py --update-lock) matches the submodule."""
    if not LOCK.exists():
        errors.append("tools/deps.lock.json is missing: run python tools/fetch_deps.py --profile full --update-lock")
        return
    lock = json.loads(LOCK.read_text(encoding="utf-8"))
    if lock.get("stack") != f"stack-{pins['stack']}":
        errors.append(f"tools/deps.lock.json is for {lock.get('stack')}, pins.json is stack-{pins['stack']}")
    if lock.get("repository") != pins["repository"]:
        errors.append("tools/deps.lock.json names another repository than pins.json")
    commit = gitlink_commit()
    if commit is None:
        print("notice: the submodule commit is unknown here (a source archive); lock commit not compared", file=sys.stderr)
    elif lock.get("commit") != commit:
        errors.append(f"tools/deps.lock.json commit {lock.get('commit')} differs from the submodule at {commit}: "
                      "run python tools/fetch_deps.py --profile full --update-lock")
    if not re.fullmatch(r"[0-9a-f]{64}", lock.get("manifest_sha256", "")) or set(lock.get("manifest_sha256", "")) == {"0"}:
        errors.append("tools/deps.lock.json manifest_sha256 is not set")


def check_library_digest(deps, pins, errors):
    expected = pins["materialx"]["version"]
    if deps["materialx"].get("library_digest_version") != expected:
        errors.append(f"tools/deps.json: materialx.library_digest is for {deps['materialx'].get('library_digest_version')}, "
                      f"pins.json has MaterialX {expected}: take the digest again (prism_repair_probe_library_pin)")


def check_viewer_and_plugins(deps, errors):
    viewer, plugins = deps["viewer"], deps["usd_fileformats"]
    for name, commit in (("viewer.commit", viewer["commit"]), ("viewer.host_commit", viewer["host_commit"]),
                         ("usd_fileformats.commit", plugins["commit"])):
        if not re.fullmatch(r"[0-9a-f]{40}", commit):
            errors.append(f"tools/deps.json: {name} is not 40 hex digits")
    if not isinstance(plugins["ship"], bool):
        errors.append("tools/deps.json: usd_fileformats.ship is not true or false")
    for package in ({"name": "cpm_cmake", **plugins["cpm"]["cpm_cmake"]}, *plugins["cpm"]["packages"]):
        if not re.fullmatch(r"[0-9a-f]{128}", package["sha512"]):
            errors.append(f"tools/deps.json: usd_fileformats.cpm {package['name']}: sha512 is not 128 hex digits")


def check_linux_package(deps, errors):
    """The Linux package's private Python (python.linux_package): a CPython
    release of python.version with a SHA-256, and wheels of the versions
    python.packages names (PySide6's parts at PySide6's), each with a SHA-256."""
    python = deps["python"]
    linux = python.get("linux_package", {})
    cpython = linux.get("cpython", {})
    if not str(cpython.get("version", "")).startswith(python["version"] + "."):
        errors.append(f"tools/deps.json: python.linux_package.cpython is not a {python['version']} release")
    if not re.fullmatch(r"[0-9a-f]{64}", cpython.get("sha256", "")):
        errors.append("tools/deps.json: python.linux_package.cpython: sha256 is not 64 hex digits")
    packages = python["packages"]
    for wheel in linux.get("wheels", []):
        name = wheel.get("name", "?")
        expected = packages.get(name) or (packages["PySide6"] if name in ("PySide6_Essentials", "shiboken6") else None)
        if wheel.get("version") != expected:
            errors.append(f"tools/deps.json: python.linux_package wheel {name} {wheel.get('version')}, "
                          f"python.packages says {expected}")
        if not str(wheel.get("file", "")).startswith(f"{name}-{wheel.get('version')}-"):
            errors.append(f"tools/deps.json: python.linux_package wheel {name}: file does not name its version")
        if not re.fullmatch(r"[0-9a-f]{64}", wheel.get("sha256", "")):
            errors.append(f"tools/deps.json: python.linux_package wheel {name}: sha256 is not 64 hex digits")


def compatible(found, expected):
    a, b = found.split("."), expected.split(".")
    n = min(len(a), len(b))
    return n > 0 and all(int(x) == int(y) for x, y in zip(a[:n], b[:n]))


def check_docs(versions, errors):
    for rel in DOCS:
        path = ROOT / rel
        if not path.exists():
            continue
        for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            if line.rstrip().endswith(HISTORICAL):
                continue
            for name, expected in versions.items():
                pattern = r"(?<![\w-])" + re.escape(name) + r"(?:\s*\|)?\s+v?(\d+(?:\.\d+)+)\b"
                for match in re.finditer(pattern, line):
                    found = match.group(1)
                    if not compatible(found, expected):
                        errors.append(f"{rel}:{number}: {name} {found}, tools/deps.json says {expected}")


def check_minimums(deps, errors):
    """The minimums (deps.json "minimums": hard, the oldest that builds, and tested, the oldest
    tested) are ordered hard <= tested <= the pinned version, every dependency has a tested
    one, and CMake's cmake_minimum_required names the CMake hard minimum."""
    pinned = expected_versions(deps)
    pinned["CMake"] = None
    pinned["OpenEXR"] = image_version(deps, "openexr")
    keys = {"openusd": "OpenUSD", "materialx": "MaterialX", "mdl_sdk": "MDL SDK",
            "opensubdiv": "OpenSubdiv", "onetbb": "oneTBB", "embree": "Embree", "oidn": "OIDN",
            "openimageio": "OpenImageIO", "openexr": "OpenEXR", "opencolorio": "OpenColorIO", "nanobind": "nanobind",
            "vulkan_sdk": "Vulkan SDK", "cmake": "CMake"}
    minimums = deps.get("minimums", {})
    for key, name in keys.items():
        entry = minimums.get(key)
        if not isinstance(entry, dict) or "tested" not in entry:
            errors.append(f"tools/deps.json: minimums.{key} has no tested version")
            continue
        for field in entry:
            if field not in ("hard", "relaxed", "tested"):
                errors.append(f"tools/deps.json: minimums.{key}.{field} is not hard, relaxed or tested")
        tested = entry["tested"]
        if "hard" in entry and version_tuple(entry["hard"]) > version_tuple(tested):
            errors.append(f"tools/deps.json: minimums.{key}.hard {entry['hard']} is above tested {tested}")
        if "relaxed" in entry and ("hard" not in entry or version_tuple(entry["relaxed"]) >= version_tuple(entry["hard"])):
            errors.append(f"tools/deps.json: minimums.{key}.relaxed {entry['relaxed']} is not below hard")
        if pinned[name] is not None and version_tuple(tested) > version_tuple(pinned[name]):
            errors.append(f"tools/deps.json: minimums.{key}.tested {tested} is above the pinned {pinned[name]}")
    for key in minimums:
        if key not in keys and not key.startswith("_"):
            errors.append(f"tools/deps.json: minimums.{key} is not a known dependency")
    text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    match = re.search(r"cmake_minimum_required\(VERSION ([0-9.]+)", text)
    cmake_hard = minimums.get("cmake", {}).get("hard", "0")
    if not match or version_tuple(match.group(1)) != version_tuple(cmake_hard):
        errors.append(f"CMakeLists.txt: cmake_minimum_required is {match.group(1) if match else 'missing'}, "
                      f"tools/deps.json minimums.cmake.hard says {cmake_hard}")


def version_tuple(version):
    return tuple(int(part) for part in version.split("."))


def main():
    argparse.ArgumentParser(description=__doc__.splitlines()[0]).parse_args()
    if not (ROOT / SUBMODULE / "pins.json").exists():
        print(deps_reader.MISSING, file=sys.stderr)
        return 1
    errors = []
    pins = check_pins_file(errors)
    raw = json.loads((ROOT / "tools/deps.json").read_text(encoding="utf-8"))
    check_mirror(raw, pins, errors)
    check_lock(pins, errors)
    check_library_digest(raw, pins, errors)
    check_viewer_and_plugins(raw, errors)
    deps = deps_reader.load()
    check_docs(expected_versions(deps), errors)
    check_minimums(deps, errors)
    check_linux_package(deps, errors)
    # The wheel's PyOpenColorIO and Hdx's OpenColorIO share one process.
    ocio = image_version(deps, "opencolorio")
    if not compatible(deps["python"]["packages"]["opencolorio"], ocio):
        errors.append("python.packages.opencolorio "
                      f"{deps['python']['packages']['opencolorio']} differs from image_deps opencolorio {ocio}")
    for error in errors:
        print(error, file=sys.stderr)
    if errors:
        print(f"{len(errors)} difference(s) from the dependency pins", file=sys.stderr)
        return 1
    print("Repository matches the dependency pins")
    return 0


if __name__ == "__main__":
    sys.exit(main())
