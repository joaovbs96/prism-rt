#!/usr/bin/env python3
"""Builds PrismRT Viewer and its Hydra host for the packages, against a
finished PrismRT build.

    python tools/build_viewer.py --prism-build <build folder> --root <deps root>
        --viewer-source <checkout> --host-source <checkout> [--work-dir <dir>]

The package scripts (tools/package_*) copy the prefix it installs, which
PRISM_VIEWER_ROOT names; the layout is the same on every platform, but only
Linux has the desktop entry and its icon:

    <root>/prism-viewer-<viewer commit prefix>-<host commit prefix>
        bin/                          prismrt-viewer and hydra_viewport_host
        share/licenses/prism-viewer/  the licences of both and of what they contain
        share/applications/, share/icons/  prismrt-viewer.desktop and .png

The checkouts must be at the commits of tools/deps.json ("viewer"), which also
has the Rust version. The host is built with the packages of the PrismRT build,
which its CMake package records (cmake/PrismConfig.cmake.in); that OpenUSD
needs GPU imaging. The viewer gets PrismRT's version.

The sources are not public and CI's log is: the output of their builds goes to
<work dir>/output.log, also when one fails.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

from build_scene_plugins import ROOT, git_head, mapped_environment, run
from build_wheel import check_no_local_paths

SUFFIX = ".exe" if sys.platform == "win32" else ""
VIEWER, HOST = "prismrt-viewer" + SUFFIX, "hydra_viewport_host" + SUFFIX
LICENSES = "share/licenses/prism-viewer"
# Linux: the desktop entry and its icon, by their folder in the prefix and in the package.
DESKTOP_FILES = (("share/applications/prismrt-viewer.desktop", "share/icons/prismrt-viewer.png")
                 if sys.platform == "linux" else ())
# macOS: the linker's debug map names the folders of the object files, which no prefix map changes.
NO_DEBUG_MAP = "-Wl,-S"
# The packages of the PrismRT build whose headers the host compiles.
HOST_PACKAGES = "pxr|OpenImageIO|OpenColorIO|Imath|MaterialX|OpenSubdiv|TBB|embree"


def output_of(command: list[str], **kwargs) -> str:
    return subprocess.run(command, check=True, capture_output=True, text=True, **kwargs).stdout


def run_private(what: str, command: list[str], log: Path, **kwargs) -> None:
    """Runs a step on the private sources; prints only its exit status and where its output is."""
    with log.open("ab") as file:
        file.write(f"+ {' '.join(command)}\n".encode())
        file.flush()
        status = subprocess.run(command, stdout=file, stderr=subprocess.STDOUT, **kwargs).returncode
    result = f"{what}: exit {status}, output in {log}"
    if status:
        raise SystemExit(result)
    print(result, flush=True)


def dependency_roots(build: Path) -> list[Path]:
    """The install folders of HOST_PACKAGES, without the system's."""
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace")
    folders = re.findall(rf"^(?:{HOST_PACKAGES})_DIR:PATH=(.+)$", cache, re.MULTILINE)
    roots = {re.split(r"/lib(?:64)?/", folder)[0] for folder in folders if Path(folder).is_dir()}
    return [Path(root) for root in sorted(roots - {"", "/usr", "/usr/local"})]


def python_library(build: Path) -> str:
    """The libpython of the PrismRT build."""
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace")
    found = re.search(r"^_Python3_LIBRARY_RELEASE:INTERNAL=(.+)$", cache, re.MULTILINE)
    if not found or not Path(found[1]).is_file():
        raise SystemExit(f"{build / 'CMakeCache.txt'} names no libpython (_Python3_LIBRARY_RELEASE)")
    return found[1]


def rust_folders() -> list[Path]:
    """Cargo's and rustup's folders: the sources of the crates and, if installed, of the standard library."""
    return [Path(os.environ.get(name) or Path.home() / folder)
            for name, folder in (("CARGO_HOME", ".cargo"), ("RUSTUP_HOME", ".rustup"))]


def check_sample_cards(source: Path, scenes: Path) -> None:
    """Every sample scene the packages ship has a name and a picture in the viewer (src/main.rs, KNOWN_SAMPLES)."""
    code = (source / "src/main.rs").read_text(encoding="utf-8")
    cards = re.findall(r'\("([^"]+\.usda)",\s*"[^"]+",\s*include_bytes!\("\.\./([^"]+)"\)\)', code)
    known = {scene for scene, picture in cards if (source / picture).is_file()}
    missing = sorted(path.name for path in scenes.glob("*.usda") if path.name not in known)
    if missing:
        raise SystemExit(f"Check that every sample scene has a card: the viewer lacks {', '.join(missing)}")


def build_viewer(source: Path, host: Path, rust: str, args) -> Path:
    tree = args.work_dir / "build/viewer"
    compiler = dict(line.split(": ", 1) for line in output_of(["rustc", "-vV"], cwd=source).splitlines() if ": " in line)
    if compiler["release"] != rust:
        raise SystemExit(f"rustc is {compiler['release']}; tools/deps.json pins {rust}")
    version = output_of([sys.executable, "-I", str(ROOT / "tools/ci/package_version.py"), "--version-only"]).strip()
    # No build machine paths in panic messages and debug information. The host's checkout may have a viewer crate.
    names = {**{folder: folder.name for folder in rust_folders()}, source: "viewer", host: "viewer-host", tree: "build"}
    flags = [f"--remap-path-prefix={folder}={name}" for folder, name in names.items()]
    if sys.platform == "win32":
        flags += ["-C", "link-arg=/PDBALTPATH:%_PDB%"]
    elif sys.platform == "darwin":
        flags += ["-C", f"link-arg={NO_DEBUG_MAP}"]
    environment = dict(os.environ, PRISM_VERSION=version, CARGO_ENCODED_RUSTFLAGS="\x1f".join(flags))
    run_private("viewer build", ["cargo", "build", "--release", "--locked", "--target-dir", str(tree),
                                 "--jobs", str(args.jobs)], args.log, cwd=source, env=environment)
    # Rust strings have no separators, so any occurrence counts (check_no_local_paths looks for whole paths).
    program = (tree / "release" / VIEWER).read_bytes()
    left = [str(folder) for folder in names
            if any(os.fsencode(form) in program for form in (str(folder), folder.as_posix()))]
    if left:
        raise SystemExit(f"{VIEWER} names folders of the build machine: {', '.join(left)}")
    run_private("viewer licences", [sys.executable, "tools/third_party_notices.py", "--target", compiler["host"],
                                    "--output", str(tree / "notices")], args.log, cwd=source)
    return tree


def build_host(source: Path, args) -> Path:
    tree, sdk = args.work_dir / "build/host", args.work_dir / "prism-sdk"
    if sdk.exists():
        shutil.rmtree(sdk)
    run(["cmake", "--install", str(args.prism_build), "--config", args.config, "--prefix", str(sdk)],
        stdout=subprocess.DEVNULL)
    # lib64 on the systems whose CMAKE_INSTALL_LIBDIR is that.
    package = next(sdk.glob("lib*/cmake/Prism/PrismConfig.cmake"), None)
    if package is None:
        raise SystemExit(f"{args.prism_build} installs no PrismConfig.cmake: build PrismRT with its SDK")
    command = ["cmake", "-S", str(source / "hydra-host"), "-B", str(tree), f"-DCMAKE_BUILD_TYPE={args.config}",
               f"-DPrism_DIR={package.parent.as_posix()}"]
    if sys.platform == "win32":
        command += ["-G", "Visual Studio 17 2022", "-A", "x64"]
    else:
        # No run path into the build machine: the package scripts set the package's.
        command += ["-DCMAKE_SKIP_RPATH=ON"] + (["-G", "Ninja"] if shutil.which("ninja") else [])
    if sys.platform == "darwin":
        # OpenUSD's libraries leave Python's symbols to the program (CMakeLists.txt, PRISM_LINK_PYTHON_IN_EXECUTABLES).
        command.append(f'-DCMAKE_EXE_LINKER_FLAGS={NO_DEBUG_MAP} "{python_library(args.prism_build)}"')
    mapped = [(folder, folder.name) for folder in dependency_roots(args.prism_build)]
    mapped += [(source, "viewer-host"), (tree, "build"), (sdk, "prism-sdk")]
    environment = mapped_environment(mapped, args.jobs)
    run_private("host configure", command, args.log, env=environment)
    run_private("host build", ["cmake", "--build", str(tree), "--config", args.config, "--target",
                               "hydra_viewport_host", "--parallel", str(args.jobs)], args.log, env=environment)
    return next(path for path in (tree / args.config / HOST, tree / HOST) if path.is_file())


def install(viewer: Path, host: Path, viewer_tree: Path, host_program: Path, prefix: Path) -> None:
    if prefix.exists():
        shutil.rmtree(prefix)
    licenses = prefix / LICENSES
    licenses.mkdir(parents=True)
    (prefix / "bin").mkdir()
    shutil.copy2(viewer_tree / "release" / VIEWER, prefix / "bin")
    shutil.copy2(host_program, prefix / "bin")
    for source, name in ((viewer, "PrismRT-Viewer"), (host, "PrismRT-Viewer-host")):
        for file in ("LICENSE", "NOTICE"):
            shutil.copyfile(source / file, licenses / f"{name}-{file}.txt")
    for path in (viewer_tree / "notices").iterdir():
        shutil.copyfile(path, licenses / f"PrismRT-Viewer-{path.name}")
    for name in DESKTOP_FILES:
        (prefix / name).parent.mkdir(parents=True)
        shutil.copyfile(viewer / "packaging/linux" / Path(name).name, prefix / name)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--prism-build", type=Path, required=True, help="the finished PrismRT build")
    parser.add_argument("--root", type=Path, required=True, help="where the prefix goes")
    parser.add_argument("--viewer-source", type=Path, required=True, help="checkout of the viewer")
    parser.add_argument("--host-source", type=Path, required=True, help="checkout of its Hydra host")
    parser.add_argument("--work-dir", type=Path, help="build trees (default <root>/build/viewer)")
    parser.add_argument("--config", default="RelWithDebInfo")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 8)
    parser.add_argument("--allow-other-commit", action="store_true", help="skip the pinned commit check")
    args = parser.parse_args()
    args.prism_build, args.root = args.prism_build.resolve(), args.root.resolve()
    args.work_dir = (args.work_dir or args.root / "build/viewer").resolve()
    args.work_dir.mkdir(parents=True, exist_ok=True)
    args.log = args.work_dir / "output.log"
    args.log.write_bytes(b"")
    pins = json.loads((ROOT / "tools/deps.json").read_text(encoding="utf-8"))["viewer"]
    os.environ["RUSTUP_TOOLCHAIN"] = pins["rust"]
    if sys.platform == "darwin":
        # The deployment target of PrismRT's own libraries (CMakeLists.txt), for both compilers.
        os.environ.setdefault("MACOSX_DEPLOYMENT_TARGET", "14.0")
    viewer, host = args.viewer_source.resolve(), args.host_source.resolve()
    commits = []
    for source, key in ((viewer, "commit"), (host, "host_commit")):
        head = git_head(source)
        if head != pins[key] and not args.allow_other_commit:
            raise SystemExit(f"{source} is at {head}; tools/deps.json pins the viewer's {key} {pins[key]}")
        commits.append(head[:7])
    check_sample_cards(viewer, ROOT / "assets/scenes")
    prefix = args.root / "-".join(["prism-viewer", *commits])
    install(viewer, host, build_viewer(viewer, host, pins["rust"], args), build_host(host, args), prefix)
    check_no_local_paths(prefix, (viewer, host, args.work_dir, args.prism_build, *rust_folders(),
                                  *dependency_roots(args.prism_build)), "viewer")
    print(f"PRISM_VIEWER_ROOT={prefix}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
