#!/usr/bin/env python3
"""Builds and installs the glTF and OBJ file format plugins (usdGltf, usdObj)
against PrismRT's OpenUSD, on macOS, Linux and Windows.

    python tools/build_usd_fileformats.py --root <deps root> [--work-dir <dir>]
        [--source <checkout>] [--for-wheel]

With them OpenUSD opens .gltf, .glb and .obj files as stages, in usdview and in
PrismRT alike. PRISM_USD_FILEFORMATS_ROOT names the prefix that this script
installs. The wheel and package scripts (tools/build_wheel.py, tools/package_*)
copy it if "ship" in tools/deps.json is true:

    <root>/usd-fileformats-<version>-<commit prefix>
        plugin/usd/      usdGltf and usdObj with their resources (USD's plug-in layout)
        bin/ or lib/     fileformatUtils, the library that both link
        share/licenses/  usd-fileformats, and usd-fileformats-<name> for each library in them

tools/deps.json ("usd_fileformats") has the repository, the commit and the
libraries that the plugins' CMake adds. Those are downloaded, checked and handed
to CMake, which then downloads nothing. Without --source the repository is cloned
at its commit. The dependency roots are those of tools/build_scene_plugins.py.

A wheel needs a prefix of its own, built with --for-wheel against the OpenUSD
without Python that the wheel carries.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import subprocess
import sys
import urllib.request
from pathlib import Path

from build_scene_plugins import (ROOT, add_build_options, cmake_arguments, dependency_folders, fetch, git_head,
                                 mapped_environment, prefix_name, run)
from build_wheel import check_no_local_paths, file_format_components

NAME = "usd-fileformats"
PLUGINS = ("usdGltf", "usdObj")
LIBRARY = {"win32": "{}.dll", "darwin": "lib{}.dylib"}.get(sys.platform, "lib{}.so")
UTILITIES = ("bin/" if sys.platform == "win32" else "lib/") + LIBRARY.format("fileformatUtils")
OTHER_FORMATS = ("FBX", "PLY", "SBSAR", "SPZ", "STL")


def download(package: dict, folder: Path) -> Path:
    """The package's file from GitHub, checked against its SHA-512: the release file `file` of
    `tag`, else the archive of `commit`."""
    source = (f"releases/download/{package['tag']}/{package['file']}" if "file" in package
              else f"archive/{package['commit']}.tar.gz")
    file = folder / f"{package['name']}-{Path(source).name}"
    if not file.is_file():
        folder.mkdir(parents=True, exist_ok=True)
        with urllib.request.urlopen(f"https://github.com/{package['repository']}/{source}", timeout=120) as response:
            file.write_bytes(response.read())
    digest = hashlib.sha512(file.read_bytes()).hexdigest()
    if digest != package["sha512"]:
        file.unlink()   # the next run downloads it again
        raise SystemExit(f"{file} has SHA-512 {digest}; tools/deps.json pins {package['sha512']}")
    return file


def unpack(archive: Path, folder: Path) -> Path:
    """Unpacks into a new `folder`; returns the source folder (GitHub's archives have one top folder)."""
    if folder.exists():
        shutil.rmtree(folder)
    folder.mkdir(parents=True)
    run(["cmake", "-E", "tar", "xf", str(archive)], cwd=folder)
    entries = list(folder.iterdir())
    return entries[0] if len(entries) == 1 else folder


def build(source: Path, packages: dict[str, Path], cpm: dict, args) -> Path:
    """Builds the plugins; returns a full install, with the headers and static libraries too."""
    tree, installed, cache = (args.work_dir / name for name in ("build", "install", "cpm"))
    (cache / "cpm").mkdir(parents=True, exist_ok=True)
    shutil.copyfile(download({"name": "CPM", **cpm}, args.work_dir / "downloads"),
                    cache / "cpm" / f"CPM_{cpm['version']}.cmake")
    command = ["cmake", "-S", str(source), "-B", str(tree), *cmake_arguments(args), f"-Dpxr_ROOT={args.usd_root}",
               "-DCMAKE_INSTALL_LIBDIR=lib", "-DUSD_FILEFORMATS_BUILD_TESTS=OFF",
               "-DUSD_FILEFORMATS_ENABLE_CXX11_ABI=ON", "-DUSD_FILEFORMATS_ENABLE_DRACO=OFF",
               # glTF materials become MaterialX gltf_pbr networks, as in PrismRT's own loader.
               "-DUSD_FILEFORMATS_DEFAULT_WRITE_GLTFPBR=ON",
               f"-DCPM_SOURCE_CACHE={cache}", "-DFETCHCONTENT_FULLY_DISCONNECTED=ON"]
    command += [f"-DUSD_FILEFORMATS_ENABLE_{name}=OFF" for name in OTHER_FORMATS]
    command += [f"-DCPM_{name}_SOURCE={folder}" for name, folder in packages.items()]
    if sys.platform == "win32":
        # Without the headers and libraries of a user-wide vcpkg.
        command.append("-DCMAKE_VS_GLOBALS=VcpkgEnabled=false")
    else:
        # The plug-ins find fileformatUtils in the prefix.
        origin = "@loader_path" if sys.platform == "darwin" else "$ORIGIN"
        command += ["-DCMAKE_SKIP_INSTALL_RPATH=OFF", f"-DCMAKE_INSTALL_RPATH={origin}/../../lib"]
    environment = mapped_environment([(source, f"src/{NAME}"), (args.work_dir, NAME), *dependency_folders(args)],
                                     args.jobs)
    if sys.platform == "win32" and args.for_wheel:
        # OpenUSD loads a plug-in with LoadLibrary, which searches PATH for what the plug-in links. A
        # Python process has its DLL folders in os.add_dll_directory: LOAD_LIBRARY_SEARCH_DEFAULT_DIRS.
        environment["LINK"] = "/DEPENDENTLOADFLAG:0x1000 " + environment["LINK"]
    elif sys.platform == "darwin":
        # Without the debug map, which names the object files' folder.
        environment["LDFLAGS"] = ("-Wl,-S " + environment.get("LDFLAGS", "")).strip()
    run(command, env=environment)
    run(["cmake", "--build", str(tree), "--config", args.config, "--parallel", str(args.jobs)], env=environment)
    if installed.exists():
        shutil.rmtree(installed)
    run(["cmake", "--install", str(tree), "--config", args.config, "--prefix", str(installed)],
        stdout=subprocess.DEVNULL)
    return installed


def install(built: Path, licenses: list[tuple[str, Path, list[str]]], prefix: Path) -> None:
    if prefix.exists():
        shutil.rmtree(prefix)
    plugins, utilities = Path("plugin/usd"), Path(UTILITIES)
    for folder in (plugins, utilities.parent):
        (prefix / folder).mkdir(parents=True)
    # plugInfo.json includes the plug-ins' own: the folder also works on PXR_PLUGINPATH_NAME.
    for file in (utilities, plugins / "plugInfo.json", *(plugins / LIBRARY.format(name) for name in PLUGINS)):
        shutil.copy2(built / file, prefix / file)
    for name in PLUGINS:
        shutil.copytree(built / plugins / name, prefix / plugins / name)
    for name, source, files in licenses:
        out = prefix / "share/licenses" / name
        out.mkdir(parents=True)
        for file in files:
            shutil.copyfile(source / file, out / file)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", type=Path, required=True, help="where the prefix goes")
    parser.add_argument("--work-dir", type=Path, help=f"downloads and build tree (default <root>/build/{NAME})")
    parser.add_argument("--source", type=Path, help="checkout of the plugins (default: clone the pinned commit)")
    parser.add_argument("--for-wheel", action="store_true",
                        help="on Windows, look for fileformatUtils in os.add_dll_directory's folders, not on PATH")
    add_build_options(parser)
    args = parser.parse_args()
    if not args.usd_root:
        raise SystemExit("pass --usd-root or set PRISM_OPENUSD_ROOT")
    args.root = args.root.resolve()
    args.work_dir = (args.work_dir or args.root / "build" / NAME).resolve()
    pin = json.loads((ROOT / "tools/deps.json").read_text(encoding="utf-8"))["usd_fileformats"]
    source = args.source.resolve() if args.source else fetch(NAME, pin, args.work_dir)
    head = git_head(source)
    if head != pin["commit"] and not args.allow_other_commit:
        raise SystemExit(f"{source} is at {head}; tools/deps.json pins usd_fileformats at {pin['commit']}")
    components = file_format_components()
    packages, licenses = {}, [(components[0], source, pin["licences"])]
    for component, package in zip(components[1:], pin["cpm"]["packages"], strict=True):
        name = package["name"]
        packages[name] = unpack(download(package, args.work_dir / "downloads"), args.work_dir / "packages" / name)
        licenses.append((component, packages[name], package["licences"]))
    prefix = args.root / prefix_name(NAME, pin, head)
    install(build(source, packages, pin["cpm"]["cpm_cmake"], args), licenses, prefix)
    check_no_local_paths(prefix, (source, args.work_dir, *(folder for folder, _ in dependency_folders(args))), NAME)
    print(f"PRISM_USD_FILEFORMATS_ROOT={prefix}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
