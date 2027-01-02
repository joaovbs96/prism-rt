#!/usr/bin/env python3
"""Tests tools/ci/release_assets.py on made-up packages and wheels: the release
has the three packages of PrismRT and the four of PrismRT Viewer, the wheel zips
hold their platform's four wheels in the folder prismrt-<version>, SHA256SUMS
covers every other asset, and a missing, extra or misnamed file fails, as does a
package without a file of CI's build options or without the viewer's programs.
The glTF and OBJ plugins' library counts only where tools/deps.json ships them.
The website's buttons link to the same files (tools/site/hooks.py).

usage: release_assets_test.py
"""
import hashlib
import io
import re
import sys
import tarfile
import tempfile
import types
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tools/ci"), str(ROOT / "tools/site")]
import release_assets  # noqa: E402
# What the site's hooks import of MkDocs; the buttons need none of it.
sys.modules["mkdocs.structure.files"] = types.ModuleType("mkdocs.structure.files")
sys.modules["mkdocs.structure.files"].File = None
import hooks  # noqa: E402

VERSION = "1.2.3"
# Each package's name, and the paths in it.
FILES = {
    "prismrt-1.2.3-windows-x86_64.zip": [
        "prismrt-1.2.3/bin/PrismRT.exe", "prismrt-1.2.3/bin/openvdb.dll", "prismrt-1.2.3/bin/fileformatUtils.dll",
        "prismrt-1.2.3/bin/prism_shaders.pack"],
    "prismrt-1.2.3-linux-x86_64.tar.gz": [
        "prismrt-1.2.3/bin/PrismRT", "prismrt-1.2.3/lib/libopenvdb.so.14.0", "prismrt-1.2.3/lib/libfileformatUtils.so",
        "prismrt-1.2.3/lib/prism_shaders.pack"],
    "prismrt-1.2.3-macos-arm64.tar.gz": [
        "prismrt-1.2.3/bin/PrismRT", "prismrt-1.2.3/lib/libopenvdb.14.0.dylib",
        "prismrt-1.2.3/lib/libfileformatUtils.dylib"],
    "prismrt-viewer-1.2.3-windows-x86_64.zip": [
        "prismrt-viewer-1.2.3/PrismRT Viewer.exe", "prismrt-viewer-1.2.3/bin/hydra_viewport_host.exe",
        "prismrt-viewer-1.2.3/bin/fileformatUtils.dll"],
    "prismrt-viewer-1.2.3-linux-x86_64.tar.gz": [
        "prismrt-viewer-1.2.3/prism_viewer.sh", "prismrt-viewer-1.2.3/add_to_menu.sh",
        "prismrt-viewer-1.2.3/bin/prismrt-viewer", "prismrt-viewer-1.2.3/bin/hydra_viewport_host",
        "prismrt-viewer-1.2.3/lib/libfileformatUtils.so"],
}
# The files of other types, as short as they can be.
WHOLE = {"prismrt-viewer-1.2.3-windows-x86_64-setup.exe": b"MZ and the rest",
         "prismrt-viewer-1.2.3-macos-arm64.dmg": b"the app" + b"koly".ljust(512, b"\0")}
ASSETS = [*FILES, *WHOLE, "prismrt-1.2.3-python-windows-x86_64.zip", "prismrt-1.2.3-python-linux-x86_64.zip",
          "prismrt-1.2.3-python-macos-arm64.zip", "prismrt-1.2.3-SHA256SUMS.txt"]
VIEWER = [name for name in ASSETS if "viewer" in name]
# A file that a package has to have, by a part of its name.
NEEDED = ("openvdb", "prism_shaders.pack", "PrismRT Viewer.exe", "bin/prismrt-viewer",
          "hydra_viewport_host", "prism_viewer.sh", "add_to_menu.sh")


def write_package(path: Path, files: list[str]) -> None:
    if path.suffix == ".zip":
        with zipfile.ZipFile(path, "w") as archive:
            for name in files:
                archive.writestr(name, b"x")
        return
    with tarfile.open(path, "w:gz") as archive:
        for name in files:
            info = tarfile.TarInfo(name)
            info.size = 1
            archive.addfile(info, io.BytesIO(b"x"))


def populate(base: Path) -> tuple[Path, Path]:
    packages, wheels = base / "packages", base / "wheels"
    packages.mkdir()
    wheels.mkdir()
    for name, files in FILES.items():
        write_package(packages / name, files)
    for name, content in WHOLE.items():
        (packages / name).write_bytes(content)
    for platform in release_assets.WHEEL_PLATFORMS.values():
        for distribution in release_assets.DISTRIBUTIONS:
            tag = "cp312-abi3" if distribution == "prismrt" else "py3-none"
            (wheels / f"{distribution}-{VERSION}-{tag}-{platform}.whl").write_bytes(platform.encode())
    return packages, wheels


def main() -> int:
    failures = []
    release_assets.ships_file_formats = lambda: True
    with tempfile.TemporaryDirectory() as directory:
        base = Path(directory)
        packages, wheels = populate(base)
        out = base / "assets"
        errors = release_assets.make(VERSION, packages, wheels, out)
        if errors:
            failures.append(f"valid input: {errors}")
        else:
            names = sorted(p.name for p in out.iterdir())
            if names != sorted(ASSETS):
                failures.append(f"asset names {names}")
            bundle = out / f"prismrt-{VERSION}-python-linux-x86_64.zip"
            members = zipfile.ZipFile(bundle).namelist()
            if len(members) != 4 or any(not m.startswith(f"prismrt-{VERSION}/")
                                        or m.count("/") != 1 for m in members):
                failures.append(f"bundle members {members}")
            sums = (out / f"prismrt-{VERSION}-SHA256SUMS.txt").read_text().splitlines()
            listed = {line.split("  ")[1]: line.split("  ")[0] for line in sums}
            if sorted(listed) != sorted(ASSETS[:-1]):
                failures.append(f"SHA256SUMS lists {sorted(listed)}")
            for name, digest in listed.items():
                if hashlib.sha256((out / name).read_bytes()).hexdigest() != digest:
                    failures.append(f"SHA256SUMS: wrong digest for {name}")

        cases = [
            ("dev package", lambda p, w: (p / f"prismrt-{VERSION}-macos-arm64.tar.gz").rename(
                p / f"prismrt-{VERSION}-dev-g1234567-macos-arm64.tar.gz")),
            ("missing wheel", lambda p, w: next(w.glob("prismrt_mdl-*win_amd64.whl")).unlink()),
            ("extra wheel", lambda p, w: (w / f"prismrt-{VERSION}-cp312-abi3-linux_x86_64.whl").write_bytes(b"")),
            ("old package name", lambda p, w: (p / f"prismrt-{VERSION}-windows-x86_64.zip").rename(
                p / f"PrismRT-windows-x64-{VERSION}.zip")),
            ("command-line package", lambda p, w: write_package(
                p / f"prismrt-{VERSION}-linux-x86_64-cli.tar.gz", FILES[f"prismrt-{VERSION}-linux-x86_64.tar.gz"])),
            ("cut-off package", lambda p, w: (p / f"prismrt-{VERSION}-macos-arm64.tar.gz").write_bytes(b"\x1f\x8b"))]
        cases += [(f"no {name}", lambda p, w, name=name: (p / name).unlink()) for name in [*FILES, *WHOLE]]
        cases += [(f"cut-off {name}", lambda p, w, name=name: (p / name).write_bytes(WHOLE[name][1:-1])) for name in WHOLE]
        cases += [(f"{name} without {file}", lambda p, w, name=name, file=file: write_package(
                      p / name, [other for other in FILES[name] if other != file]))
                  for name, files in FILES.items() for file in files if any(part in file for part in NEEDED)]
        for number, (case, change) in enumerate(cases):
            case_dir = base / f"case {number}"
            case_dir.mkdir()
            packages, wheels = populate(case_dir)
            change(packages, wheels)
            if not release_assets.make(VERSION, packages, wheels, case_dir / "assets"):
                failures.append(f"{case}: accepted")

        for ships in (True, False):
            release_assets.ships_file_formats = lambda ships=ships: ships
            case_dir = base / f"file_formats_{ships}"
            case_dir.mkdir()
            packages, wheels = populate(case_dir)
            for name, files in FILES.items():
                write_package(packages / name, [file for file in files if "fileformat" not in file])
            errors = release_assets.make(VERSION, packages, wheels, case_dir / "assets")
            if len(errors) != (len(FILES) if ships else 0):
                failures.append(f"packages without the glTF and OBJ plugins, which ship: {ships}: {errors}")

    pages = {"install": (hooks.downloads_html(VERSION, ROOT), ASSETS),
             "viewer's": (hooks.downloads_html(VERSION, ROOT, viewer_only=True), [*VIEWER, ASSETS[-1]]),
             "home": (hooks.download_button_html(VERSION, ROOT, "install", "viewer")
                      + hooks.buttons_html(VERSION, ROOT, hooks._VIEWER), [*ASSETS[:3], *VIEWER])}
    for page, (html, files) in pages.items():
        links = re.findall(rf'"https://github\.com/joaovbs96/prism-rt/releases/download/v{VERSION}/([^"]*)"', html)
        if sorted(links) != sorted(files):
            failures.append(f"the {page} page links to {sorted(links)}")

    for failure in failures:
        print(f"FAIL: {failure}")
    if failures:
        return 1
    print("release assets: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
