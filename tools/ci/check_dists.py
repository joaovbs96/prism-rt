#!/usr/bin/env python3
"""Checks the split prismrt wheels of a release before they are uploaded.

    python3 tools/ci/check_dists.py <wheel dir> [--platform TAG ...] [--tag vX.Y.Z]

The directory must hold, for each platform tag given (default: the three
release platforms), exactly the four split wheels of the version
CMakeLists.txt states (tools/build_wheel.py --split): prismrt (cp312-abi3)
and its companions prismrt-core, prismrt-mdl and prismrt-denoiser
(py3-none), each under PyPI's 100 MiB file limit, with metadata of that name
and version; prismrt requires each companion at exactly that version. No
other file may be there (the single wheel and local linux_x86_64 wheels are
not uploaded). The wheel holding the prism library carries that library's
licences (build_wheel.PRISM_LIBRARY_LICENSES), each Linux wheel the licence of
every library in it (build_wheel.LIBRARY_LICENSES), and the wheels hold the
files of the options CI builds with and USD's default dome texture
(OPTION_FILES). --tag also checks that the
version is the tag's (vX.Y.Z).
Standard library only; `twine check --strict` covers the rendering of the
description.
"""
from __future__ import annotations

import argparse
import email.parser
import re
import sys
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from build_wheel import (DEFAULT_DOME_TEXTURE, PRISM_LIBRARY, PRISM_LIBRARY_LICENSES,  # noqa: E402
                         libraries_without_licence, read_version, ships_file_formats)

PLATFORMS = ("win_amd64", "manylinux_2_28_x86_64", "macosx_14_0_arm64")
COMPANIONS = ("prismrt_core", "prismrt_mdl", "prismrt_denoiser")
SIZE_LIMIT = 100 * 2**20
# The library of the glTF and OBJ plugins, in the wheels where tools/deps.json ships them.
FILE_FORMATS_LIBRARY = r"prismrt_core/bin/(lib)?fileformatUtils(-prism)?\.[a-z]+"
# Files of build options, as (distribution, platforms, regular expression): with
# the option off, a wheel is built all the same and works without the feature.
# The dome texture: without it, scenes without lights get another sky.
OPTION_FILES = (
    ("prismrt-core", PLATFORMS, r"prismrt_core/bin/(lib)?openvdb[^/]*"),
    ("prismrt-core", PLATFORMS, FILE_FORMATS_LIBRARY),
    ("prismrt", ("win_amd64", "manylinux_2_28_x86_64"), r"prismrt/bin/prism_shaders\.pack"),
    ("prismrt-core", PLATFORMS, "prismrt_core/usd/lib/" + re.escape(DEFAULT_DOME_TEXTURE)),
)


def metadata(wheel: Path) -> email.message.Message:
    with zipfile.ZipFile(wheel) as archive:
        name = next((n for n in archive.namelist() if re.fullmatch(r"[^/]+\.dist-info/METADATA", n)), None)
        if name is None:
            raise ValueError("no .dist-info/METADATA")
        return email.parser.Parser().parsestr(archive.read(name).decode("utf-8"))


def missing_library_licenses(names: list[str]) -> list[str]:
    """The licences of the prism library (PRISM_LIBRARY_LICENSES) that a wheel
    with these member names lacks, if it holds the library in <package>/bin/."""
    packages = {name.split("/")[0] for name in names
                if name.count("/") == 2 and name.split("/")[1] == "bin" and PRISM_LIBRARY.match(name.split("/")[2])}
    return [f"{package}/licenses/{licence}" for package in sorted(packages) for licence in PRISM_LIBRARY_LICENSES
            if f"{package}/licenses/{licence}" not in names]


def missing_option_files(names: list[str], distribution: str, platform: str) -> list[str]:
    """The OPTION_FILES of this wheel that no member name matches."""
    return [pattern for wheel, platforms, pattern in OPTION_FILES
            if wheel == distribution and platform in platforms and not any(re.fullmatch(pattern, n) for n in names)
            and (pattern != FILE_FORMATS_LIBRARY or ships_file_formats())]


def unlicensed_libraries(names: list[str]) -> list[str]:
    """The Linux libraries among a wheel's member names whose licence file the
    same package folder lacks."""
    packages: dict[str, list[str]] = {}
    for name in names:
        package, _, file = name.partition("/")
        if not package.endswith(".dist-info") and not file.endswith((".dll", ".dylib", ".exe", ".pyd")):
            packages.setdefault(package, []).append(file)
    return [f"{package}/{problem}" for package, files in sorted(packages.items())
            for problem in libraries_without_licence(files)]


def expected_files(version: str, platforms: list[str]) -> dict[str, tuple[str, str]]:
    """File name: (distribution as METADATA names it, platform)."""
    files = {}
    for platform in platforms:
        files[f"prismrt-{version}-cp312-abi3-{platform}.whl"] = ("prismrt", platform)
        for companion in COMPANIONS:
            files[f"{companion}-{version}-py3-none-{platform}.whl"] = (companion.replace("_", "-"), platform)
    return files


def check(directory: Path, version: str, platforms: list[str]) -> list[str]:
    errors = []
    expected = expected_files(version, platforms)
    present = {p.name: p for p in directory.iterdir() if p.is_file()}
    for name in sorted(set(present) - set(expected)):
        errors.append(f"{name}: not one of the release's wheels")
    for name in sorted(set(expected) - set(present)):
        errors.append(f"{name}: missing")
    for name, (distribution, platform) in sorted(expected.items()):
        wheel = present.get(name)
        if wheel is None:
            continue
        size = wheel.stat().st_size
        if size >= SIZE_LIMIT:
            errors.append(f"{name}: {size / 2**20:.1f} MiB, over PyPI's 100 MiB limit")
        try:
            meta = metadata(wheel)
            with zipfile.ZipFile(wheel) as archive:
                members = archive.namelist()
        except (ValueError, zipfile.BadZipFile) as error:
            errors.append(f"{name}: {error}")
            continue
        for licence in missing_library_licenses(members):
            errors.append(f"{name}: holds the prism library but not {licence}")
        for pattern in missing_option_files(members, distribution, platform):
            errors.append(f"{name}: holds no {pattern}, which CI builds with")
        errors += [f"{name}: {problem}" for problem in unlicensed_libraries(members)]
        if (meta["Name"] or "").replace("_", "-").lower() != distribution:
            errors.append(f"{name}: METADATA names {meta['Name']}")
        if meta["Version"] != version:
            errors.append(f"{name}: METADATA version {meta['Version']}, expected {version}")
        if distribution == "prismrt":
            requires = {re.sub(r"\s+", "", r.split(";")[0]).replace("_", "-").lower()
                        for r in meta.get_all("Requires-Dist") or []}
            for companion in COMPANIONS:
                pin = f"{companion.replace('_', '-')}=={version}"
                if pin not in requires:
                    errors.append(f"{name}: does not require {pin}")
        print(f"{name}: {size / 2**20:.1f} MiB")
    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("directory", type=Path)
    parser.add_argument("--platform", action="append", choices=PLATFORMS,
                        help="a platform tag whose wheels must be there (default: all three)")
    parser.add_argument("--tag", help="the release tag, vX.Y.Z, which must name the version")
    args = parser.parse_args()
    version = read_version()
    errors = []
    if args.tag is not None and args.tag != f"v{version}":
        errors.append(f"tag {args.tag} does not name version {version} (CMakeLists.txt)")
    errors += check(args.directory, version, args.platform or list(PLATFORMS))
    for error in errors:
        print(f"error: {error}", file=sys.stderr)
    if not errors:
        print(f"{len(args.platform or PLATFORMS) * 4} wheels of prismrt {version}: OK")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
