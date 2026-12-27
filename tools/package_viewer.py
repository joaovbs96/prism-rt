"""PrismRT Viewer in the Linux and macOS packages (tools/package_linux.py, tools/package_macos.py): its programs,
launcher, licences and, on Linux, its desktop entry with the icon, and their checks, as tools/package_windows.ps1
has them. The viewer comes from the prefix that tools/build_viewer.py installs (--viewer-root, else
PRISM_VIEWER_ROOT); --skip-viewer leaves it out."""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

from build_viewer import DESKTOP_FILES, HOST, LICENSES, VIEWER

LAUNCHER = "prism_viewer.sh"
# On macOS also one that the Finder opens in the Terminal after a double click.
LAUNCHERS = (LAUNCHER, "PrismRT Viewer.command") if sys.platform == "darwin" else (LAUNCHER,)
LICENSE_FILES = tuple(f"PrismRT-Viewer-{name}" for name in (
    "LICENSE.txt", "NOTICE.txt", "third-party-notices.txt", "Rust-COPYRIGHT-library.html", "host-LICENSE.txt",
    "host-NOTICE.txt"))
# The README items that speak of the viewer, each with its indented lines.
README_ITEMS = re.compile(r"^  (- PrismRT Viewer|prism_viewer\.sh) .*\n(    .*\n)*", re.M)


def add_options(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--viewer-root", type=Path, default=os.environ.get("PRISM_VIEWER_ROOT") or None,
                        help="PrismRT Viewer's prefix (tools/build_viewer.py; default PRISM_VIEWER_ROOT)")
    parser.add_argument("--skip-viewer", action="store_true", help="a package without PrismRT Viewer")


def viewer_root(args: argparse.Namespace) -> Path | None:
    """The viewer's prefix, with everything the package takes from it; None for a package without the viewer."""
    if args.skip_viewer:
        return None
    if args.viewer_root is None:
        raise SystemExit("PrismRT Viewer: name its prefix with --viewer-root or PRISM_VIEWER_ROOT "
                         "(tools/build_viewer.py), or leave it out with --skip-viewer")
    root = args.viewer_root.resolve()
    files = [root / "bin" / name for name in (VIEWER, HOST)] + [root / LICENSES / name for name in LICENSE_FILES]
    files += [root / name for name in DESKTOP_FILES]
    missing = [str(file) for file in files if not file.is_file()]
    if missing:
        raise SystemExit("PrismRT Viewer: missing " + ", ".join(missing))
    return root


def copy_licenses(root: Path, out: Path) -> None:
    for name in LICENSE_FILES:
        shutil.copyfile(root / LICENSES / name, out / name)


def copy_desktop_files(root: Path, package: Path) -> None:
    for name in DESKTOP_FILES:
        (package / name).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(root / name, package / name)


def readme_without_viewer(text: str) -> str:
    return README_ITEMS.sub("", text)


def check_viewer(package: Path, version: str) -> None:
    """Without a window: each launcher starts the viewer, which has the package's version, and the
    host, in the launchers' environment, finds the PrismRT delegate. The viewer's About window
    shows every licence file as text."""
    binary = [str(file) for file in (package / "licenses").rglob("*") if file.is_file() and b"\0" in file.read_bytes()]
    if binary:
        raise SystemExit("licences that are not text files: " + ", ".join(binary))
    missing = [name for name in (*DESKTOP_FILES, *LAUNCHERS) if not (package / name).is_file()]
    if missing:
        raise SystemExit("the package lacks " + ", ".join(missing))
    for launcher in LAUNCHERS:
        said = subprocess.run([str(package / launcher), "--version"], capture_output=True, text=True, errors="replace",
                              timeout=120)
        if said.returncode != 0 or said.stdout.strip() != f"PrismRT Viewer {version} (preview)":
            raise SystemExit(f"{launcher}: the packaged viewer does not say version {version} ({said.returncode}):\n"
                             f"{said.stdout}{said.stderr}")
    # Built with an older system's headers, the host can lose this watch, and SIGTERM's orderly end with it.
    if b"parent process exited" not in (package / "bin" / HOST).read_bytes():
        raise SystemExit("the packaged viewer host does not watch its parent process")
    listed = subprocess.run(["/bin/bash", "-c", '. "$1/env_setup.sh" && exec "$1/bin/$2" --list-renderers', "bash",
                             str(package), HOST], capture_output=True, text=True, errors="replace", timeout=300)
    if listed.returncode != 0 or "PrismRT" not in listed.stdout:
        raise SystemExit(f"the packaged viewer host does not list PrismRT ({listed.returncode}):\n"
                         f"{listed.stdout}{listed.stderr}")
    print(said.stdout.strip())
