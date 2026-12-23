#!/usr/bin/env python3
"""Checks that the repository agrees with tools/deps.json, the version list.

- The image libraries (image_deps.packages) each name a version, a source
  and its SHA-512, once; the MDL SDK's Boost archive (mdl_sdk.boost) names
  its release and SHA-512.
- The viewer and the glTF and OBJ plugins name whole commits, and each library
  that the plugins add (usd_fileformats.cpm) its SHA-512.
- The Linux package's CPython and wheels (python.linux_package) name a
  SHA-256 each, and the wheels the versions of python.packages.
- The current docs mention no other version of a dependency than deps.json's.
  A mention is "<Name> <version>", also across a table cell
  ("| OpenUSD | 26.08 |"). Versions match when one is a dot-wise prefix of
  the other (oneTBB "2022.2" matches "2022.2.0"). A line ending in
  "<!-- deps: historical -->" is skipped (measurements made with older builds).

Exit code 1 on any mismatch. Run by CTest (prism_deps_consistency_test) and CI.
"""
import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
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


def check_image_deps(deps, errors):
    seen = set()
    for package in deps["image_deps"]["packages"]:
        name = package.get("name", "?")
        for key in ("name", "version", "repository", "ref", "sha512"):
            if not package.get(key):
                errors.append(f"tools/deps.json: image_deps package {name} has no {key}")
        if not re.fullmatch(r"[0-9a-f]{128}", package.get("sha512", "")):
            errors.append(f"tools/deps.json: image_deps package {name}: sha512 is not 128 hex digits")
        if name in seen:
            errors.append(f"tools/deps.json: image_deps package {name} listed twice")
        seen.add(name)
    for name in ("onetbb", "embree"):
        if not re.fullmatch(r"[0-9a-f]{128}", deps[name].get("windows_sha512", "")):
            errors.append(f"tools/deps.json: {name}.windows_sha512 is not 128 hex digits")
    boost = deps["mdl_sdk"].get("boost", {})
    for key in ("version", "release", "sha512", "sha512_zip"):
        if not boost.get(key):
            errors.append(f"tools/deps.json: mdl_sdk.boost has no {key}")
    for key in ("sha512", "sha512_zip"):
        if not re.fullmatch(r"[0-9a-f]{128}", boost.get(key, "")):
            errors.append(f"tools/deps.json: mdl_sdk.boost: {key} is not 128 hex digits")


def check_viewer_and_plugins(deps, errors):
    viewer, plugins = deps["viewer"], deps["usd_fileformats"]
    for name, commit in (("viewer.commit", viewer["commit"]), ("viewer.host_commit", viewer["host_commit"]),
                         ("usd_fileformats.commit", plugins["commit"])):
        if not re.fullmatch(r"[0-9a-f]{40}", commit):
            errors.append(f"tools/deps.json: {name} is not 40 hex digits")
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
    deps = json.loads((ROOT / "tools/deps.json").read_text(encoding="utf-8"))
    errors = []
    check_image_deps(deps, errors)
    check_viewer_and_plugins(deps, errors)
    check_docs(expected_versions(deps), errors)
    check_minimums(deps, errors)
    check_linux_package(deps, errors)
    # The wheel's PyOpenColorIO and Hdx's OpenColorIO share one process.
    ocio = image_version(deps, "opencolorio")
    if not compatible(deps["python"]["packages"]["opencolorio"], ocio):
        errors.append("tools/deps.json: python.packages.opencolorio "
                      f"{deps['python']['packages']['opencolorio']} differs from image_deps opencolorio {ocio}")
    for error in errors:
        print(error, file=sys.stderr)
    if errors:
        print(f"{len(errors)} difference(s) from tools/deps.json", file=sys.stderr)
        return 1
    print("Repository matches tools/deps.json")
    return 0


if __name__ == "__main__":
    sys.exit(main())
