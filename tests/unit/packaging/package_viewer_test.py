#!/usr/bin/env python3
"""Tests PrismRT Viewer's part of the Linux and macOS packages (tools/package_viewer.py) on a
made-up prefix: what a package takes from it, a package without it, the two launchers and,
except on Windows, the checks of the finished package.

usage: package_viewer_test.py
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import package_viewer  # noqa: E402

VERSION = "1.2.3"
SYSTEMS = ("linux", "macos")
# Prints what the launcher gives it.
PROGRAM = """#!/bin/bash
printf '<%s>' "$@"
echo "${PRISM_PKG_DIR-}${PRISM_BUILD_DIR-}${PRISM_VIEWER_HOST-}"
"""


def check(condition: bool, what: str) -> None:
    if not condition:
        print(f"FAILED: {what}", file=sys.stderr)
        sys.exit(1)


def stops(function, *args) -> str:
    try:
        function(*args)
    except SystemExit as error:
        return str(error)
    return ""


def options(*words: str) -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    package_viewer.add_options(parser)
    return parser.parse_args(words)


def write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8", newline="\n")
    path.chmod(0o755)


def test_prefix(base: Path) -> None:
    prefix, out = base / "prefix", base / "licenses"
    check("--viewer-root" in stops(package_viewer.viewer_root, options()), "no prefix and no --skip-viewer stops")
    check(package_viewer.viewer_root(options("--skip-viewer")) is None, "--skip-viewer")
    for name in (package_viewer.VIEWER, package_viewer.HOST):
        write(prefix / "bin" / name, "program")
    for name in package_viewer.LICENSE_FILES:
        check(name in stops(package_viewer.viewer_root, options("--viewer-root", str(prefix))), f"no {name} stops")
        write(prefix / package_viewer.LICENSES / name, name)
    for name in package_viewer.DESKTOP_FILES:
        check(name in stops(package_viewer.viewer_root, options("--viewer-root", str(prefix))), f"no {name} stops")
        write(prefix / name, name)
    root = package_viewer.viewer_root(options("--viewer-root", str(prefix)))
    check(root == prefix, "a whole prefix")
    out.mkdir()
    package_viewer.copy_licenses(root, out)
    check(sorted(file.name for file in out.iterdir()) == sorted(package_viewer.LICENSE_FILES), "the licences")
    package_viewer.copy_desktop_files(root, base / "desktop files")
    check(all((base / "desktop files" / name).read_text(encoding="utf-8") == name
              for name in package_viewer.DESKTOP_FILES), "the desktop entry and its icon")


def test_readme(system: str) -> None:
    text = (ROOT / "tools/package" / system / "README.txt").read_text(encoding="utf-8")
    without = package_viewer.readme_without_viewer(text)
    check(text.count("PrismRT Viewer") >= 3 and package_viewer.LAUNCHER in text, f"{system}: the README has the viewer")
    left = [line for line in without.splitlines() if "viewer" in line.lower().replace("usdview", "")]
    check(not left, f"{system}: a README without the viewer: {left}")
    removed = set(text.splitlines()) - set(without.splitlines())
    check(without.replace("\n", "") == "".join(line for line in text.splitlines() if line not in removed),
          f"{system}: the other lines are unchanged")


def test_launcher(base: Path, system: str) -> None:
    package = base / f"{system} package"
    write(package / package_viewer.LAUNCHER,
          (ROOT / "tools/package" / system / package_viewer.LAUNCHER).read_text(encoding="utf-8"))
    write(package / "bin/prismrt-viewer", PROGRAM)
    settings = dict.fromkeys(("PRISM_PKG_DIR", "PRISM_BUILD_DIR", "PRISM_VIEWER_HOST"), "other")
    launchers = [package / package_viewer.LAUNCHER]
    for finder in (ROOT / "tools/package" / system).glob("*.command"):
        write(package / finder.name, finder.read_text(encoding="utf-8"))
        launchers.append(package / finder.name)
    check(len(launchers) == (2 if system == "macos" else 1), f"{system}: the launchers {launchers}")
    for launcher in launchers:
        result = subprocess.run([os.environ.get("PRISM_TEST_BASH", "bash"), launcher.as_posix(), "a scene.usd", "--flag"],
                                capture_output=True, text=True, env={**os.environ, **settings})
        check(result.stdout == "<a scene.usd><--flag>\n", f"{launcher}: the arguments and settings: {result}")


def test_package(base: Path) -> None:
    package = base / "a package"
    for name in package_viewer.LAUNCHERS:
        check(name in stops(package_viewer.check_viewer, package, VERSION), f"a package without {name} stops")
        write(package / name, f'#!/bin/bash\necho "PrismRT Viewer {VERSION} (preview)"\n')
    write(package / "env_setup.sh", "export RENDERERS=PrismRT\n")
    host = '#!/bin/bash\n[ "$1" = --list-renderers ] && echo "$RENDERERS"\n'
    write(package / "bin" / package_viewer.HOST, host)
    write(package / "licenses/a/LICENSE", "text")
    for name in package_viewer.DESKTOP_FILES:
        check(name in stops(package_viewer.check_viewer, package, VERSION), f"a package without {name} stops")
        write(package / name, name)
    check("parent process" in stops(package_viewer.check_viewer, package, VERSION), "a host that watches no parent stops")
    write(package / "bin" / package_viewer.HOST, host + "# parent process exited\n")
    package_viewer.check_viewer(package, VERSION)
    write(package / "licenses/a/LICENSE.rtf", "\0")
    check("LICENSE.rtf" in stops(package_viewer.check_viewer, package, VERSION), "a licence that is no text stops")
    (package / "licenses/a/LICENSE.rtf").unlink()
    check("1.2.4" in stops(package_viewer.check_viewer, package, "1.2.4"), "another version stops")
    write(package / "env_setup.sh", "export RENDERERS=Storm\n")
    check("Storm" in stops(package_viewer.check_viewer, package, VERSION), "a host without PrismRT stops")


def main() -> int:
    os.environ.pop("PRISM_VIEWER_ROOT", None)
    with tempfile.TemporaryDirectory() as directory:
        base = Path(directory).resolve()
        test_prefix(base)
        for system in SYSTEMS:
            test_readme(system)
            if sys.platform != "win32" or "PRISM_TEST_BASH" in os.environ:
                test_launcher(base, system)
        if sys.platform != "win32":
            test_package(base)
    print("package viewer: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
