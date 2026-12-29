#!/usr/bin/env python3
"""Makes the assets of a GitHub release from the packages and wheels of a CI run.

    release_assets.py --version <version> --packages <dir> --wheels <dir> --out <dir>

The assets:
- PrismRT's three packages as built, already named by the version, each with the top-level folder
  prismrt-<version>:
  prismrt-<version>-windows-x86_64.zip, prismrt-<version>-linux-x86_64.tar.gz and
  prismrt-<version>-macos-arm64.tar.gz;
- PrismRT Viewer's four (tools/package_viewer.py), as built too:
  prismrt-viewer-<version>-windows-x86_64-setup.exe, prismrt-viewer-<version>-windows-x86_64.zip,
  prismrt-viewer-<version>-linux-x86_64.tar.gz and prismrt-viewer-<version>-macos-arm64.dmg;
- the four wheels of each platform in one zip, prismrt-<version>-python-<os>-<arch>.zip, whose
  top-level folder, prismrt-<version> as in the packages, holds the wheels (their PyPI names
  unchanged);
- prismrt-<version>-SHA256SUMS.txt, the SHA-256 of every other asset (sha256sum -c reads it).

Fails when a package is missing, carries another name or lacks one of its files in PACKAGES, when a
platform does not have exactly four wheels of the version, or when the folders hold anything else.
The packages are copied, not changed, so their build provenance still holds.
"""
import argparse
import hashlib
import re
import shutil
import sys
import tarfile
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from build_wheel import ships_file_formats  # noqa: E402

# The library of the glTF and OBJ plugins, in every package where tools/deps.json ships them.
FILE_FORMATS_LIBRARY = r"(bin|lib)/(lib)?fileformatUtils\.[a-z]+"
# The packages, and files that each one has (regular expressions of the paths under its top-level folder): those of
# build options, without which a package is made all the same and works without the feature, and the viewer's programs.
# The setup program and the disk image cannot be read everywhere: CI installs and attaches them where it makes them, and
# here only their form is checked.
PACKAGES = {
    "prismrt-{}-windows-x86_64.zip": (r"bin/openvdb\.dll", r"bin/prism_shaders\.pack"),
    "prismrt-{}-linux-x86_64.tar.gz": (r"lib/libopenvdb\.so[^/]*", r"lib/prism_shaders\.pack"),
    "prismrt-{}-macos-arm64.tar.gz": (r"lib/libopenvdb[^/]*\.dylib",),
    "prismrt-viewer-{}-windows-x86_64.zip": (r"PrismRT Viewer\.exe", r"bin/hydra_viewport_host\.exe"),
    "prismrt-viewer-{}-linux-x86_64.tar.gz": (r"prism_viewer\.sh", r"add_to_menu\.sh", r"bin/prismrt-viewer",
                                              r"bin/hydra_viewport_host"),
    "prismrt-viewer-{}-windows-x86_64-setup.exe": (),
    "prismrt-viewer-{}-macos-arm64.dmg": (),
}
# Bundle name: the wheel platform tag (tools/ci/check_dists.py PLATFORMS).
WHEEL_PLATFORMS = {"windows-x86_64": "win_amd64", "linux-x86_64": "manylinux_2_28_x86_64",
                   "macos-arm64": "macosx_14_0_arm64"}
DISTRIBUTIONS = ("prismrt", "prismrt_core", "prismrt_mdl", "prismrt_denoiser")
# A fixed time for the zip entries, so the same wheels make the same zip.
ZIP_TIME = (1980, 1, 1, 0, 0, 0)


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as file:
        for block in iter(lambda: file.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def is_whole(package: Path) -> bool:
    """Whether a setup program starts as one, and a disk image has the block that ends it."""
    data = package.read_bytes()
    return data[:2] == b"MZ" if package.suffix == ".exe" else data[-512:-508] == b"koly"


def missing_files(package: Path, patterns: tuple[str, ...]) -> list[str]:
    """The patterns that no file of the package matches."""
    if package.suffix == ".zip":
        with zipfile.ZipFile(package) as archive:
            names = archive.namelist()
    else:
        with tarfile.open(package) as archive:
            names = archive.getnames()
    paths = [name.partition("/")[2] for name in names]
    return [pattern for pattern in patterns if not any(re.fullmatch(pattern, path) for path in paths)]


def make(version: str, packages: Path, wheels: Path, out: Path) -> list[str]:
    errors = []
    out.mkdir(parents=True, exist_ok=True)
    expected = {name.format(version): files for name, files in PACKAGES.items()}
    present = {p.name for p in packages.iterdir() if p.is_file()}
    errors += [f"package {name}: not one of the release's packages (expected {', '.join(sorted(expected))})"
               for name in sorted(present - expected.keys())]
    errors += [f"package {name}: missing" for name in sorted(expected.keys() - present)]
    file_formats = (FILE_FORMATS_LIBRARY,) if ships_file_formats() else ()
    for name in sorted(expected.keys() & present):
        try:
            if name.endswith((".exe", ".dmg")):
                errors += [] if is_whole(packages / name) else [f"package {name}: not a whole file of its type"]
            else:
                errors += [f"package {name}: holds no {pattern}"
                           for pattern in missing_files(packages / name, expected[name] + file_formats)]
        except (OSError, EOFError, tarfile.TarError, zipfile.BadZipFile) as error:
            errors.append(f"package {name}: {error}")
        shutil.copyfile(packages / name, out / name)

    used = set()
    for bundle, platform in WHEEL_PLATFORMS.items():
        top = f"prismrt-{version}"
        names = []
        for distribution in DISTRIBUTIONS:
            tag = "cp312-abi3" if distribution == "prismrt" else "py3-none"
            name = f"{distribution}-{version}-{tag}-{platform}.whl"
            if (wheels / name).is_file():
                names.append(name)
            else:
                errors.append(f"wheel {name}: missing")
        used.update(names)
        if len(names) != len(DISTRIBUTIONS):
            continue
        with zipfile.ZipFile(out / f"prismrt-{version}-python-{bundle}.zip", "w", zipfile.ZIP_STORED) as archive:
            for name in names:
                info = zipfile.ZipInfo(f"{top}/{name}", ZIP_TIME)
                info.external_attr = 0o644 << 16
                archive.writestr(info, (wheels / name).read_bytes())
    errors += [f"wheel {p.name}: not one of the release's wheels"
               for p in sorted(wheels.iterdir()) if p.is_file() and p.name not in used]
    if errors:
        return errors

    sums = f"prismrt-{version}-SHA256SUMS.txt"
    lines = [f"{sha256(p)}  {p.name}\n" for p in sorted(out.iterdir()) if p.is_file() and p.name != sums]
    (out / sums).write_text("".join(lines), encoding="ascii", newline="\n")
    return []


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--version", required=True)
    parser.add_argument("--packages", type=Path, required=True)
    parser.add_argument("--wheels", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    if args.out.exists() and any(args.out.iterdir()):
        print(f"error: {args.out} is not empty", file=sys.stderr)
        return 2
    errors = make(args.version, args.packages, args.wheels, args.out)
    for error in errors:
        print(f"error: {error}", file=sys.stderr)
    if errors:
        return 1
    for path in sorted(args.out.iterdir()):
        print(f"{path.stat().st_size:>12}  {path.name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
