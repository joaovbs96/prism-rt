#!/usr/bin/env python3
"""Tests tools/ci/release_assets.py on made-up packages and wheels: the release
assets carry the version first, the wheel zips hold their platform's four
wheels in the folder prismrt-<version>, SHA256SUMS covers every other asset, and
a missing, extra or misnamed file fails, as does a package without a file of
CI's build options. The glTF and OBJ plugins' library counts only where
tools/deps.json ships them.

usage: release_assets_test.py
"""
import hashlib
import io
import sys
import tarfile
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/ci"))
import release_assets  # noqa: E402

VERSION = "1.2.3"
FILES = {
    "windows-x86_64.zip": ["bin/PrismRT.exe", "bin/openvdb.dll", "bin/fileformatUtils.dll", "prism_viewer.bat",
                           "bin/prismrt-viewer.exe", "bin/hydra_viewport_host.exe", "bin/prism_shaders.pack"],
    "linux-x86_64.tar.gz": ["bin/PrismRT", "lib/libopenvdb.so.14.0", "lib/prism_shaders.pack",
                            "lib/libfileformatUtils.so", "prism_viewer.sh", "bin/prismrt-viewer",
                            "bin/hydra_viewport_host",
                            "share/applications/prismrt-viewer.desktop", "share/icons/prismrt-viewer.png"],
    "macos-arm64.tar.gz": ["bin/PrismRT", "lib/libopenvdb.14.0.dylib", "lib/libfileformatUtils.dylib",
                           "prism_viewer.sh", "bin/prismrt-viewer", "bin/hydra_viewport_host"],
}


def write_package(path: Path, files: list[str]) -> None:
    if path.suffix == ".zip":
        with zipfile.ZipFile(path, "w") as archive:
            for name in files:
                archive.writestr(f"prismrt-{VERSION}/{name}", b"x")
        return
    with tarfile.open(path, "w:gz") as archive:
        for name in files:
            info = tarfile.TarInfo(f"prismrt-{VERSION}/{name}")
            info.size = 1
            archive.addfile(info, io.BytesIO(b"x"))


def populate(base: Path) -> tuple[Path, Path]:
    packages, wheels = base / "packages", base / "wheels"
    packages.mkdir()
    wheels.mkdir()
    for name in release_assets.PACKAGES:
        write_package(packages / f"prismrt-{VERSION}-{name}", FILES[name])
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
            expected = sorted([f"prismrt-{VERSION}-{n}" for n in release_assets.PACKAGES]
                              + [f"prismrt-{VERSION}-python-{n}.zip" for n in release_assets.WHEEL_PLATFORMS]
                              + [f"prismrt-{VERSION}-SHA256SUMS.txt"])
            if names != expected:
                failures.append(f"asset names {names}")
            bundle = out / f"prismrt-{VERSION}-python-linux-x86_64.zip"
            members = zipfile.ZipFile(bundle).namelist()
            if len(members) != 4 or any(not m.startswith(f"prismrt-{VERSION}/")
                                        or m.count("/") != 1 for m in members):
                failures.append(f"bundle members {members}")
            sums = (out / f"prismrt-{VERSION}-SHA256SUMS.txt").read_text().splitlines()
            listed = {line.split("  ")[1]: line.split("  ")[0] for line in sums}
            if sorted(listed) != [n for n in expected if not n.endswith("SHA256SUMS.txt")]:
                failures.append(f"SHA256SUMS lists {sorted(listed)}")
            for name, digest in listed.items():
                if hashlib.sha256((out / name).read_bytes()).hexdigest() != digest:
                    failures.append(f"SHA256SUMS: wrong digest for {name}")

        for case, change in (
                ("dev package", lambda p, w: (p / f"prismrt-{VERSION}-macos-arm64.tar.gz").rename(
                    p / f"prismrt-{VERSION}-dev-g1234567-macos-arm64.tar.gz")),
                ("missing wheel", lambda p, w: next(w.glob("prismrt_mdl-*win_amd64.whl")).unlink()),
                ("extra wheel", lambda p, w: (w / f"prismrt-{VERSION}-cp312-abi3-linux_x86_64.whl").write_bytes(b"")),
                ("old package name", lambda p, w: (p / f"prismrt-{VERSION}-windows-x86_64.zip").rename(
                    p / f"PrismRT-windows-x64-{VERSION}.zip")),
                ("Windows package without the shaders", lambda p, w: write_package(
                    p / f"prismrt-{VERSION}-windows-x86_64.zip", FILES["windows-x86_64.zip"][:-1])),
                *((f"{name} without the viewer", lambda p, w, name=name: write_package(
                    p / f"prismrt-{VERSION}-{name}", [file for file in FILES[name] if "view" not in file]))
                  for name in release_assets.PACKAGES),
                ("Linux package without OpenVDB", lambda p, w: write_package(
                    p / f"prismrt-{VERSION}-linux-x86_64.tar.gz", FILES["linux-x86_64.tar.gz"][::2])),
                ("command-line package", lambda p, w: write_package(
                    p / f"prismrt-{VERSION}-linux-x86_64-cli.tar.gz", FILES["linux-x86_64.tar.gz"])),
                ("cut-off package", lambda p, w: (p / f"prismrt-{VERSION}-macos-arm64.tar.gz").write_bytes(b"\x1f\x8b"))):
            case_dir = base / case.replace(" ", "_")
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
            for name in release_assets.PACKAGES:
                write_package(packages / f"prismrt-{VERSION}-{name}", [f for f in FILES[name] if "fileformat" not in f])
            errors = release_assets.make(VERSION, packages, wheels, case_dir / "assets")
            if len(errors) != (len(release_assets.PACKAGES) if ships else 0):
                failures.append(f"packages without the glTF and OBJ plugins, which ship: {ships}: {errors}")

    for failure in failures:
        print(f"FAIL: {failure}")
    if failures:
        return 1
    print("release assets: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
