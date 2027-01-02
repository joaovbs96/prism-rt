#!/usr/bin/env python3
"""Makes PrismRT Viewer's package from a finished PrismRT package: the files
the viewer needs, with the viewer on top, for people who only want to look at a
file.

    python tools/package_viewer.py --package <folder> [--viewer-root <prefix>] [--out <dir>]
                                   [--package-version V] [--skip-archive]
    python tools/package_viewer.py --check <folder>

--package is the folder that tools/package_windows.ps1, tools/package_linux.py
or tools/package_macos.py makes, and --viewer-root (default PRISM_VIEWER_ROOT)
the prefix of tools/build_viewer.py. The archive goes to --out, else beside the
PrismRT package:

    prismrt-viewer-<version>-windows-x86_64.zip        prismrt-viewer-<version>/PrismRT Viewer.exe
    prismrt-viewer-<version>-windows-x86_64-setup.exe  the same folder in a setup program
    prismrt-viewer-<version>-linux-x86_64.tar.gz       prismrt-viewer-<version>/prism_viewer.sh
    prismrt-viewer-<version>-macos-arm64.dmg           PrismRT Viewer.app

The setup program is made by Inno Setup 6 (tools/package/viewer/setup.iss) and the disk
image by tools/disk_image.py. Both have the pictures of tools/package/viewer/artwork.

<version> is the one that names the PrismRT package (tools/ci/package_version.py);
CI passes it with --package-version. RULES says which files are taken, and
PART_LICENSES and build_wheel.LIBRARY_LICENSES which licences. The viewer's
programs load the package's libraries (tools/wheel_linux.py, tools/wheel_macos.py),
and the macOS app is signed ad hoc.

The finished folder is checked before it is archived, on the CPU and without a
window. --check does only that, for an extracted archive: <folder> is
prismrt-viewer-<version>, the folder that the setup program installed to, or on macOS
the folder with the app in it, such as the attached disk image.
"""

from __future__ import annotations

import argparse
import json
import os
import plistlib
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile
from pathlib import Path, PurePosixPath
from typing import NamedTuple
from xml.etree import ElementTree

sys.path[:0] = [str(Path(__file__).resolve().parent), str(Path(__file__).resolve().parent / "ci")]
import disk_image  # noqa: E402
import fetch_samples  # noqa: E402
import package_version  # noqa: E402
from build_viewer import DESKTOP_ENTRY, FILE_TYPES, ICON, LICENSES  # noqa: E402
from build_wheel import (FILE_FORMAT_FIXTURES, HYDRA_CHECK, LIBRARY_LICENSES, MSVC_RUNTIME,  # noqa: E402
                         SCENE_PLUGIN_FIXTURES, VULKAN_LOADER, check_no_local_paths, libraries_without_licence,
                         library_name, pe_imports, system_directory, write_path_marker)

ROOT = Path(__file__).resolve().parent.parent
TEMPLATES = ROOT / "tools/package/viewer"
NAME = "PrismRT Viewer"
APP = f"{NAME}.app"
SETUP_SCRIPT = TEMPLATES / "setup.iss"
SETUP = "windows-x86_64-setup.exe"  # the end of its name
# The oldest macOS that the app starts on, as PrismRT's own libraries (CMakeLists.txt).
MINIMUM_MACOS = "14.0"
# The files that the viewer offers to open, with the identifiers that macOS has for them. The setup program
# (setup.iss) and the viewer's definitions for Linux (FILE_TYPES) name the same endings.
USD = "com.pixar.universal-scene-description"
MACOS_TYPES = {".usd": USD, ".usda": f"{USD}-utf8", ".usdc": f"{USD}-binary", ".usdz": f"{USD}-mobile",
               ".mtlx": "io.aswf.materialx"}


class System(NamedTuple):
    name: str     # of the templates' folder
    archive: str  # the end of the archive's name
    start: str    # in the package's folder, the file that people start
    viewer: str   # the viewer's program
    tree: str     # the folder with PrismRT's files, laid out as in the PrismRT package
    python: str   # in that folder, the private Python
    lib: str      # the folder of PrismRT's libraries
    dll: str      # their names
    sh: str       # the endings of scripts and programs
    exe: str


WINDOWS = System("windows", "windows-x86_64.zip", "PrismRT Viewer.exe", "PrismRT Viewer.exe", ".",
                 "python/prism_python.exe", "bin", "*.dll", ".bat", ".exe")
LINUX = System("linux", "linux-x86_64.tar.gz", "prism_viewer.sh", "bin/prismrt-viewer", ".",
               "python/bin/python3", "lib", "*.so*", ".sh", "")
MACOS = System("macos", "macos-arm64.dmg", f"{APP}/Contents/MacOS/prismrt-viewer",
               f"{APP}/Contents/MacOS/prismrt-viewer", f"{APP}/Contents/Resources",
               "python/bin/python3", "lib", "*.dylib", ".sh", "")
SYSTEM = {"win32": WINDOWS, "darwin": MACOS}.get(sys.platform, LINUX)

PRISM_LIBRARY = "{lib}/*prism.*"
# PrismRT reads there how long the path of a package can be on Windows. Each package has its own.
PATH_MARKER = "bin/prism_paths.txt"

# Which files of the PrismRT package the viewer's has: the first pattern that matches a file decides. "+" takes the
# file and has to find one, "?" may find none, "-" leaves it out. A file without a pattern stops the script.
# "*" stays within a folder, "**" does not; {lib}, {dll}, {sh} and {exe} are System's.
RULES = (
    ("-", "**/__pycache__/**"),
    # By these two the viewer finds the package and says what it is.
    ("+", "env_setup{sh}"),
    ("+", "VERSION.txt"),
    ("-", "*"),
    # The viewer converts .mtl files with the command line and shows the scenes as samples.
    ("+", "bin/PrismRT{exe}"),
    ("+", "bin/assets/ATTRIBUTION.md"),
    # Each sample has its credits and licence. Its README repeats them.
    ("+", "bin/assets/scenes/*/LICENSE.md"),
    ("+", "bin/assets/materials/*/LICENSE.md"),
    # What only explains a sample.
    ("-", "bin/assets/scenes/*/README.md"),
    ("-", "bin/assets/scenes/*/*.jpg"),
    ("-", "bin/assets/materials/*/README.md"),
    ("-", "bin/assets/materials/*/*.jpg"),
    ("-", "bin/assets/scenes/*/make_*"),
    ("+", "bin/assets/**"),
    ("+", PRISM_LIBRARY),
    # Open Image Denoise loads it by name.
    ("+", "{lib}/*OpenImageDenoise_device_cpu*"),
    ("?", "{lib}/{dll}"),
    # The light of a scene that has none, and the stage that shows a material.
    ("+", "{lib}/resources/default_dome/default_dome.hdr"),
    ("?", "{lib}/resources/default_dome/**"),
    ("+", "{lib}/resources/material_preview.usda"),
    ("+", "{lib}/resources/shaderball/**"),
    ("?", "{lib}/prism_shaders.pack"),
    ("?", "{lib}/vk_oidn/**"),
    ("-", "bin/*"),
    ("-", "include/**"),
    ("-", "lib/cmake/**"),
    ("-", "lib/*.lib"),
    ("-", "lib/python/**"),
    ("+", "lib/usd/plugins/prism/plugin/**"),
    ("+", "lib/usd/plugins/prism/resources/**"),
    ("-", "lib/usd/plugins/prism/**"),
    ("+", "materialx/libraries/**"),
    # Without the second, materials lose their textures.
    ("+", "mdl/**/*mdl_sdk.*"),
    ("+", "mdl/**/nv_openimageio.*"),
    ("?", "mdl/**"),
    ("+", "dxc/**"),
    ("-", "usd/bin/**"),
    ("+", "usd/lib/{dll}"),
    ("+", "usd/lib/usd/**"),
    # OpenUSD's Python modules import each other as their libraries are loaded. usdview's own needs Qt.
    ("-", "usd/lib/python/usdview.py"),
    ("-", "usd/lib/python/pxr/Usdviewq/**"),
    ("+", "usd/lib/python/pxr/**"),
    ("+", "usd/plugin/**"),
    # The viewer reads a scene with the private Python: its whole standard library, without Qt, NumPy and the like.
    ("?", "python/Lib/site-packages/sitecustomize.py"),
    ("-", "python/**/site-packages/**"),
    ("-", "python/python.exe"),
    ("-", "python/pythonw.exe"),
    ("+", "python/**"),
    # Chosen by content (PART_LICENSES).
    ("-", "licenses/**"),
)

# What a licence is for that no library of LIBRARY_LICENSES names: the start of its path in licenses/, and a pattern for
# files of the PrismRT package. The viewer's package has it if it has such a file, and must have it for a "+".
PART_LICENSES = (
    ("+", "THIRD_PARTY_NOTICES.md", PRISM_LIBRARY),
    ("+", "PrismRT-NOTICE", PRISM_LIBRARY),
    ("+", "tinygltf-", PRISM_LIBRARY),
    ("+", "nlohmann-json-", PRISM_LIBRARY),
    ("+", "tinyobjloader-", PRISM_LIBRARY),
    ("+", "embree-tinyobj-example-", PRISM_LIBRARY),
    ("+", "NVIDIA-OptiX-samples-", PRISM_LIBRARY),
    ("+", "OpenSubdiv-", PRISM_LIBRARY),
    ("?", "SPIRV-Cross-", PRISM_LIBRARY),
    ("+", "StandardShaderBall-", "{lib}/resources/shaderball/**"),
    ("+", "vk_oidn-", "{lib}/vk_oidn/**"),
    ("+", "oidn-weights-", "{lib}/vk_oidn/**"),
    ("?", "image-libraries/fmt/", "{lib}/*OpenImageIO*"),
    ("?", "image-libraries/robin-map/", "{lib}/*OpenImageIO*"),
    ("?", "image-libraries/minizip-ng/", "{lib}/*OpenColorIO*"),
    ("?", "image-libraries/pystring/", "{lib}/*OpenColorIO*"),
    ("?", "image-libraries/yaml-cpp/", "{lib}/*OpenColorIO*"),
    ("?", "Boost-", "mdl/**"),
    ("?", "VulkanSDK-", "dxc/**"),
    ("?", "VulkanRT-", "bin/vulkan-1.dll"),
    ("+", "Python-LICENSE.txt", "python/**"),
    ("?", "Python-", "python/**"),
    ("?", "libffi-", "python/**"),
    ("?", "bzip2-", "python/**"),
    ("?", "xz-", "python/**"),
    ("?", "libuuid-", "python/**"),
    # The PrismRT package's alone.
    ("+", "nanobind-", "**/_prism*"),
    ("+", "PyOpenGL-", "**/site-packages/OpenGL/**"),
    ("+", "PySide6-", "**/site-packages/PySide6/**"),
    ("+", "Qt-", "**/site-packages/PySide6/**"),
    ("?", "ICU-", "**/site-packages/PySide6/**"),
    ("?", "numpy-", "**/site-packages/numpy/**"),
    ("+", "python/", "**/site-packages/numpy/**"),
)
# The viewer's own licences, from its prefix.
VIEWER_LICENSES = tuple(f"PrismRT-Viewer-{name}" for name in (
    "LICENSE.txt", "NOTICE.txt", "third-party-notices.txt", "Rust-COPYRIGHT-library.html", "host-LICENSE.txt",
    "host-NOTICE.txt"))
# The part of THIRD_PARTY_NOTICES.md that the viewer's copy leaves out.
OTHER_NOTICES = "## Not in PrismRT Viewer's packages"


def pattern(glob: str, system: System) -> re.Pattern:
    escaped = re.escape(glob.format(**system._asdict()))
    return re.compile(escaped.replace(r"\*\*/", "(?:.*/)?").replace(r"\*\*", ".*").replace(r"\*", "[^/]*"))


def matches(glob: str, system: System, files: list[str]) -> bool:
    return any(map(pattern(glob, system).fullmatch, files))


def files_of(folder: Path) -> list[str]:
    """The paths of the files and links in the folder, with /."""
    return sorted(path.relative_to(folder).as_posix() for path in folder.rglob("*")
                  if path.is_symlink() or path.is_file())


def rules_of(files: list[str], system: System) -> dict[str, tuple[str, str] | None]:
    """The rule that decides about each file."""
    rules = [(rule, pattern(rule[1], system)) for rule in RULES]
    return {file: next((rule for rule, regex in rules if regex.fullmatch(file)), None) for file in files}


def absent_parts(files: list[str], system: System) -> list[str]:
    found = {*rules_of(files, system).values()}
    return [glob.format(**system._asdict()) for sign, glob in RULES if sign == "+" and (sign, glob) not in found]


def select(files: list[str], system: System) -> list[str]:
    """The files of the PrismRT package that the viewer's package has."""
    rules = rules_of(files, system)
    problems = [f"{file}: not in RULES" for file, rule in rules.items() if rule is None]
    problems += [f"{part}: not found" for part in absent_parts(files, system)]
    if problems:
        raise SystemExit("the PrismRT package is not laid out as the viewer's needs it:\n  " + "\n  ".join(problems))
    return [file for file, rule in rules.items() if rule[0] != "-"]


def without_python(files: list[str]) -> list[str]:
    """The files but Python's and OpenUSD's modules for it, whose names are not libraries'."""
    return [file for file in files if not file.startswith(("python/", "usd/lib/python/"))]


def licence_parts(files: list[str], system: System) -> dict[str, bool]:
    """Which licences the files need: the start of the path in licenses/, and whether what it is for is there."""
    names = {library_name(file) for file in without_python(files)} - {None}
    parts = {start.split("LICENSE")[0]: any(map(regex.fullmatch, names))
             for regex, starts in LIBRARY_LICENSES for start in starts}
    for _, start, glob in PART_LICENSES:
        parts[start] = parts.get(start, False) or matches(glob, system, files)
    return parts


def select_licenses(licenses: list[str], files: list[str], system: System) -> list[str]:
    """Those of the PrismRT package's licences that go with the files."""
    parts = licence_parts(files, system)
    needed = {licence: [there for start, there in parts.items() if licence.startswith(start)] for licence in licenses}
    unknown = [licence for licence, found in needed.items() if not found]
    if unknown:
        raise SystemExit("not in PART_LICENSES: licenses/" + ", licenses/".join(unknown))
    return [licence for licence, found in needed.items() if any(found)]


def viewer_notices(text: str) -> str:
    """THIRD_PARTY_NOTICES.md for what the viewer's package has."""
    text, count = re.subn(rf"^{re.escape(OTHER_NOTICES)}\n.*?(?=^## |\Z)", "", text, flags=re.MULTILINE | re.DOTALL)
    if count != 1:
        raise SystemExit(f"THIRD_PARTY_NOTICES.md has {count} parts '{OTHER_NOTICES}'")
    return text


def own_files(system: System, prefix: Path = Path()) -> dict[str, Path]:
    """The files that the PrismRT package does not have: the place in the package's folder, and the source."""
    tree = PurePosixPath(system.tree)
    files = {system.viewer: prefix / f"bin/prismrt-viewer{system.exe}",
             str(tree / f"bin/hydra_viewport_host{system.exe}"): prefix / f"bin/hydra_viewport_host{system.exe}"}
    files.update({str(tree / "licenses" / name): prefix / LICENSES / name for name in VIEWER_LICENSES})
    if system is LINUX:
        files.update({name: prefix / name for name in (DESKTOP_ENTRY, FILE_TYPES, ICON)})
    if system is not MACOS:  # the disk image's window has the text
        files.update({template.name: template for template in (TEMPLATES / system.name).iterdir()})
    return files


def commit_and_version(tree: Path) -> tuple[str, str]:
    """What the PrismRT package's VERSION.txt names."""
    file = tree / "VERSION.txt"
    text = file.read_text(encoding="ascii") if file.is_file() else ""
    match = re.fullmatch(r"([0-9a-f]{7})\s+version (\S+)\s*", text)
    if not match:
        raise SystemExit(f"{tree} is not a PrismRT package: it has no VERSION.txt with a commit and a version")
    return match[1], match[2]


def copy(source: Path, target: Path) -> None:
    """A file with its permissions, or a link as one."""
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, target, follow_symlinks=False)


def write_text(source: Path, target: Path, system: System) -> None:
    """A template with the system's line ends; scripts can be run."""
    with target.open("w", encoding="utf-8", newline="\r\n" if system is WINDOWS else "\n") as file:
        file.write(source.read_text(encoding="utf-8"))
    target.chmod(0o755 if target.suffix == ".sh" else 0o644)


def assemble(package: Path, prefix: Path, folder: Path, system: System) -> None:
    """Copies the viewer's part of the PrismRT package and the viewer into the new folder."""
    tree, files = folder / system.tree, files_of(package)
    own = own_files(system, prefix)
    absent = [str(source) for source in own.values() if not source.is_file()]
    if absent:
        raise SystemExit("PrismRT Viewer's prefix (tools/build_viewer.py) lacks " + ", ".join(absent))
    taken = select(files, system)
    licenses = [file.partition("/")[2] for file in files if file.startswith("licenses/")]
    for file in taken + [f"licenses/{name}" for name in select_licenses(licenses, taken, system)]:
        copy(package / file, tree / file)
    notices = viewer_notices((ROOT / "THIRD_PARTY_NOTICES.md").read_text(encoding="utf-8"))
    (tree / "licenses/THIRD_PARTY_NOTICES.md").write_text(notices, encoding="utf-8", newline="\n")
    for place, source in own.items():
        if source.is_relative_to(TEMPLATES):
            write_text(source, folder / place, system)
        else:
            copy(source, folder / place)


def relocate_linux(folder: Path) -> None:
    """The two programs with run paths to the package's libraries, some of which have names of their own."""
    import package_linux  # noqa: F401  what the system provides, in wheel_linux.SYSTEM
    import wheel_linux
    patchelf = shutil.which("patchelf")
    if patchelf is None:
        raise SystemExit("patchelf not found: pip install patchelf, or the distribution's package")
    libraries = [folder / place for place in ("usd/lib", "lib", "python/lib")]
    walker = wheel_linux.Walker()
    walker.library_path = [str(place) for place in libraries]
    for library in (folder / "lib").glob("*-prism.so*"):
        walker.names[library.resolve()] = {library.name.replace("-prism.so", ".so")}
    for program in (folder / place for place in own_files(LINUX) if place.startswith("bin/")):
        wheel_linux.strip_symbols(program)
        walker.walk(program)
        bundled = {real: real for real in walker.found if real.is_relative_to(folder)}
        wheel_linux.relink(program, program.resolve(), bundled, walker, patchelf)


def relocate_macos(folder: Path) -> None:
    """The two programs with run paths to the package's libraries, and signed."""
    import wheel_macos
    tree = folder / MACOS.tree
    walker = wheel_macos.Walker([str(tree / place) for place in ("usd/lib", "lib", "python/lib")])
    for program in (folder / MACOS.viewer, tree / "bin/hydra_viewport_host"):
        walker.walk(program, executable=True)
        bundled = {real: real for real in walker.found if real.is_relative_to(folder)}
        wheel_macos.relink(program, program.resolve(), bundled, walker)


def numbers(version: str) -> str:
    """The version without a suffix."""
    return re.match(r"\d+(\.\d+)*", version)[0]


def write_app(app: Path, version: str) -> None:
    """What makes a folder a macOS app: the property list and the icon."""
    shutil.copyfile(disk_image.ARTWORK / "prismrt-viewer.icns", app / "Contents/Resources/prismrt-viewer.icns")
    # macOS shows the reason when it asks for the first file of a scene in such a folder.
    reason = "PrismRT Viewer reads the scene that you open and the files that it uses."
    with (app / "Contents/Info.plist").open("wb") as file:
        plistlib.dump({
            "CFBundleDevelopmentRegion": "en",
            "CFBundleDisplayName": "PrismRT Viewer",
            # Alternate: the program that opens such a file by default stays the same.
            "CFBundleDocumentTypes": [
                {"CFBundleTypeName": name, "CFBundleTypeRole": "Viewer", "LSHandlerRank": "Alternate",
                 "LSItemContentTypes": types}
                for name, types in (("USD scene", [kind for kind in MACOS_TYPES.values() if kind.startswith(USD)]),
                                    ("MaterialX document", [MACOS_TYPES[".mtlx"]]))],
            "CFBundleExecutable": "prismrt-viewer",
            "CFBundleIconFile": "prismrt-viewer",
            "CFBundleIdentifier": "io.github.joaovbs96.prismrt-viewer",
            "CFBundleInfoDictionaryVersion": "6.0",
            "CFBundleName": "PrismRT Viewer",
            "CFBundlePackageType": "APPL",
            "CFBundleShortVersionString": numbers(version),
            "CFBundleVersion": numbers(version),
            "LSApplicationCategoryType": "public.app-category.graphics-design",
            "LSMinimumSystemVersion": MINIMUM_MACOS,
            "NSHighResolutionCapable": True,
            **{f"NS{place}UsageDescription": reason for place in (
                "DesktopFolder", "DocumentsFolder", "DownloadsFolder", "NetworkVolumes", "RemovableVolumes")},
            # For a macOS that does not know MaterialX; its own declaration goes first.
            "UTImportedTypeDeclarations": [{
                "UTTypeIdentifier": MACOS_TYPES[".mtlx"],
                "UTTypeDescription": "MaterialX document",
                "UTTypeConformsTo": ["public.3d-content", "public.data", "public.xml"],
                "UTTypeTagSpecification": {"public.filename-extension": ["mtlx"]}}],
        }, file)


def absent_plugin_libraries(info: Path) -> list[str]:
    """The libraries that one of OpenUSD's plugInfo.json files names and that are not there."""
    lines = info.read_text(encoding="utf-8").splitlines()
    plugins = json.loads("\n".join(line for line in lines if not line.lstrip().startswith("#"))).get("Plugins", [])
    libraries = [info.parent / plugin.get("Root", ".") / plugin["LibraryPath"] for plugin in plugins
                 if plugin.get("LibraryPath") and "@" not in plugin["LibraryPath"]]
    return [library.name for library in libraries if not library.is_file()]


def linux_endings(folder: Path) -> set[str]:
    """The endings of the files that the desktop entry opens and that the package defines."""
    entry = (folder / DESKTOP_ENTRY).read_text(encoding="utf-8")
    opened = set(re.search(r"^MimeType=(.*)$", entry, re.MULTILINE)[1].split(";"))
    space = "{http://www.freedesktop.org/standards/shared-mime-info}"
    return {glob.get("pattern").removeprefix("*") for kind in ElementTree.parse(folder / FILE_TYPES).iter(f"{space}mime-type")
            if kind.get("type") in opened for glob in kind.iter(f"{space}glob")}


def content_problems(folder: Path, system: System) -> list[str]:
    """What a package's folder lacks, without starting any of it."""
    tree = folder / system.tree
    files = files_of(tree)
    own = [*own_files(system)] + ([PATH_MARKER] if system is WINDOWS else [])
    problems = [f"{part}: not found" for part in absent_parts(files, system)]
    problems += [f"{place}: not found" for place in own if not (folder / place).is_file()]
    problems += [f"{place}: cannot be run" for place in {*own, system.start}
                 if place.endswith(".sh") and (folder / place).is_file() and not os.access(folder / place, os.X_OK)]
    if system is LINUX and all((folder / file).is_file() for file in (DESKTOP_ENTRY, FILE_TYPES)):
        endings = linux_endings(folder)
        if endings != {*MACOS_TYPES}:
            problems.append(f"{DESKTOP_ENTRY} and {FILE_TYPES}: file types {sorted(endings)}, expected {sorted(MACOS_TYPES)}")
    problems += libraries_without_licence(without_python(files))
    parts = licence_parts(files, system)
    problems += [f"licenses/{start}*: not found" for sign, start, _ in PART_LICENSES
                 if sign == "+" and parts[start] and not any(file.startswith(f"licenses/{start}") for file in files)]
    for file in files:
        path = tree / file
        if path.is_symlink() and not (path.exists() and path.resolve().is_relative_to(tree.resolve())):
            problems.append(f"{file}: a link to {os.readlink(path)}")
        elif file.startswith("licenses/") and b"\0" in path.read_bytes():
            problems.append(f"{file}: not a text")
        elif path.name == "plugInfo.json":
            problems += [f"{file}: {library} not found" for library in absent_plugin_libraries(path)]
    return problems


def absent_dlls(folder: Path, system_folder: Path) -> list[str]:
    """What the package's programs and libraries import that neither the package nor Windows has. The viewer finds only
    Windows' own, and no PC has to have the C runtime or the Vulkan loader."""
    # Inno Setup's uninstaller is no file of the package.
    files = [folder / file for file in files_of(folder) if not re.fullmatch(r"unins\d{3}\.exe", file)]
    package = {file.name.lower() for file in files}
    problems = []
    for file in (file for file in files if file.suffix.lower() in (".exe", ".dll", ".pyd")):
        for name in pe_imports(file):
            windows = name.lower().startswith(("api-ms-win-", "ext-ms-")) or (system_folder / name).is_file()
            if MSVC_RUNTIME.match(name) or name.lower() == VULKAN_LOADER:
                windows = False
            if not windows and (name.lower() not in package or file == folder / WINDOWS.viewer):
                problems.append(f"{file.relative_to(folder).as_posix()}: {name} not found")
    return problems


def library_problems(folder: Path, system: System) -> list[str]:
    """The programs and libraries that do not find each other in the package, or do not run on the systems it is for."""
    if system is WINDOWS:
        return absent_dlls(folder, system_directory())
    if system is LINUX:
        import package_linux  # noqa: F401  what the system provides, in wheel_linux.SYSTEM
        import wheel_linux
        return wheel_linux.check(folder)
    import wheel_macos
    app = folder / APP
    problems = wheel_macos.check(app, wheel_macos.macos_version(MINIMUM_MACOS))
    signed = subprocess.run(["codesign", "--verify", "--deep", "--strict", str(app)], capture_output=True, text=True)
    return problems + ([f"signature: {signed.stderr.strip()}"] if signed.returncode else [])


def user_environment(home: Path) -> dict[str, str]:
    """The environment of a user who has nothing of PrismRT, OpenUSD or Python, and an empty home folder."""
    environment = {name: value for name, value in os.environ.items()
                   if not name.upper().startswith(("PRISM_", "PXR_", "PYTHON", "MDL_", "LD_", "DYLD_", "XDG_", "OCIO"))}
    windows = os.environ.get("SystemRoot", "")
    environment["PATH"] = f"{windows}\\System32;{windows}" if sys.platform == "win32" else "/usr/bin:/bin"
    for name in ("HOME", "USERPROFILE", "APPDATA", "LOCALAPPDATA", "TEMP", "TMP", "TMPDIR"):
        environment[name] = str(home)
    return {**environment, "PRISM_DEVICE": "cpu", "PRISM_DISABLE_VULKAN": "1", "PRISM_CACHE_DIR": str(home / "cache")}


def run(command: list | str, environment: dict[str, str], expected: str = "") -> str:
    """What a program of the package says. It has to succeed and to say `expected`."""
    # Windows' cmd gets its command line as it is.
    command = command if isinstance(command, str) else [str(part) for part in command]
    try:
        result = subprocess.run(command, env=environment, cwd=environment["HOME"], capture_output=True, text=True,
                                encoding="utf-8", errors="replace", timeout=600)
    except subprocess.TimeoutExpired:
        raise SystemExit(f"{command}\nnot finished after 10 minutes") from None
    said = result.stdout + result.stderr
    if result.returncode or expected not in said:
        raise SystemExit(f"{command}\nexit code {result.returncode}, expected 0 and '{expected}':\n{said}")
    return said


# OpenUSD finds every file that the samples name.
SAMPLES_CHECK = """
import sys
from pxr import UsdUtils
for sample in sys.argv[1:]:
    layers, _, absent = UsdUtils.ComputeAllDependencies(sample)
    assert layers and not absent, f"{sample}: {absent} not found"
"""


def check_programs(folder: Path, system: System) -> None:
    """Starts everything that the viewer starts, on the CPU and without a window: it opens every sample and a file of
    each type, and its renderer draws a picture through Hydra."""
    tree, start = folder / system.tree, folder / system.start
    _, version = commit_and_version(tree)
    # Built with an older system's headers, the host can lose this watch, and SIGTERM's orderly end with it.
    if system is not WINDOWS and b"parent process exited" not in (tree / "bin/hydra_viewport_host").read_bytes():
        raise SystemExit("the viewer's host does not watch its parent process")
    assets = tree / "bin/assets"
    # Also the repository's samples, so that one that the package lacks is noticed.
    names = {scene.stem for scene in (*fetch_samples.scenes(ROOT), *assets.glob("scenes/*/*.usda"))}
    samples = [assets / "scenes" / name / f"{name}.usda" for name in sorted(names)]
    names = {material.stem for material in (*fetch_samples.materials(ROOT), *assets.glob("materials/*/*.mtlx"))}
    samples += [assets / "materials" / name / f"{name}.mtlx" for name in sorted(names)]
    others = [ROOT / "tests/hydra/fixtures/scene_plugins" / name for name, _ in SCENE_PLUGIN_FIXTURES]
    others += [ROOT / "tests/obj/textured.mtl"]
    if (tree / "usd/plugin/usd/usdObj").is_dir():
        others += [ROOT / name for name in FILE_FORMAT_FIXTURES]
    before = files_of(folder)
    with tempfile.TemporaryDirectory() as directory:
        home = Path(directory).resolve()
        environment = user_environment(home)
        run([start, "--version"], environment, f"PrismRT Viewer {version} (preview)")
        run([tree / f"dxc/dxc{system.exe}", "--version"], environment)
        said = "".join(run([start, "--check", scene], environment) for scene in samples)
        if "warning:" in said.lower():
            raise SystemExit(f"the package's own scenes give warnings:\n{said}")
        for scene in others:
            run([start, "--check", scene], environment)
        shaderball = [tree / system.lib / "resources/material_preview.usda", "/standard_shader_ball_scene/camera"]
        scripts = ((SAMPLES_CHECK, samples, ""), (HYDRA_CHECK, shaderball, "converged"))
        for text, words, expected in scripts:
            script = home / "check.py"
            script.write_text(text, encoding="utf-8")
            python = [tree / system.python, "-B", script, *words]
            if system is WINDOWS:
                python = " ".join(f'"{part}"' for part in python)
                command = f'cmd /d /s /c "call "{tree / "env_setup.bat"}" && {python}"'
            else:
                command = ["/bin/bash", "-c", '. "$1/env_setup.sh" && exec "${@:2}"', "bash", tree, *python]
            said = run(command, environment, expected)
            # Without MDL or the MaterialX libraries, the picture gets ready all the same, in magenta.
            if "error material" in said:
                raise SystemExit(f"the package's materials do not compile:\n{said}")
    if files_of(folder) != before:
        raise SystemExit("the checks changed the package: " + ", ".join(sorted({*files_of(folder)} ^ {*before})))


def check(folder: Path, system: System) -> None:
    problems = content_problems(folder, system) or library_problems(folder, system)
    if problems:
        raise SystemExit("PrismRT Viewer's package is not complete:\n  " + "\n  ".join(problems))
    check_programs(folder, system)


def write_archive(folder: Path, archive: Path, system: System) -> None:
    """The folder as an archive with links and permissions, or the app as a disk image."""
    names = {folder / file: Path(folder.name) / file for file in files_of(folder)}
    part = archive.with_name(archive.name + ".part")
    try:
        if system is MACOS:
            disk_image.write(folder / APP, part, NAME)
        else:
            write_entries(names, part, system)
        part.replace(archive)
    finally:
        part.unlink(missing_ok=True)


def write_entries(names: dict[Path, Path], part: Path, system: System) -> None:
    """Every file under its name in the archive."""
    if system is LINUX:
        with tarfile.open(part, "w:gz", compresslevel=6) as tar:
            for file, name in names.items():
                tar.add(file, arcname=name.as_posix())
    else:
        with zipfile.ZipFile(part, "w", zipfile.ZIP_DEFLATED, compresslevel=6, strict_timestamps=False) as packed:
            for file, name in names.items():
                packed.write(file, name.as_posix())


def inno_setup() -> str:
    """Inno Setup's compiler, which its installer does not put on PATH."""
    folders = [Path(os.environ[name]) / place for name, place in (
        ("ProgramFiles(x86)", "Inno Setup 6"), ("ProgramFiles", "Inno Setup 6"), ("LOCALAPPDATA", "Programs/Inno Setup 6"))
        if name in os.environ]
    found = next((str(folder / "ISCC.exe") for folder in folders if (folder / "ISCC.exe").is_file()), None)
    if found is None:
        raise SystemExit("Inno Setup 6 (ISCC.exe) not found: install it from https://jrsoftware.org/isdl.php, "
                         "or make only the folder with --skip-archive")
    return found


def write_setup(folder: Path, setup: Path, label: str) -> None:
    """The folder as a setup program for Windows."""
    # The version in the program's own properties has numbers only.
    result = subprocess.run([inno_setup(), "/Qp", f"/DPackage={folder}", f"/DLabel={label}", f"/DNumbers={numbers(label)}",
                             f"/O{setup.parent}", f"/F{setup.stem}", str(SETUP_SCRIPT)],
                            capture_output=True, text=True, errors="replace")
    if result.returncode or not setup.is_file():
        setup.unlink(missing_ok=True)
        raise SystemExit(f"Inno Setup did not make {setup}, exit code {result.returncode}:\n{result.stdout}{result.stderr}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0].replace("\n", " "))
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--package", type=Path, help="the finished PrismRT package's folder")
    action.add_argument("--check", type=Path, metavar="FOLDER", help="check an extracted package of the viewer")
    parser.add_argument("--viewer-root", type=Path, default=os.environ.get("PRISM_VIEWER_ROOT") or None,
                        help="the viewer's prefix (tools/build_viewer.py; default PRISM_VIEWER_ROOT)")
    parser.add_argument("--out", type=Path, help="where the package goes (default: beside the PrismRT package)")
    parser.add_argument("--package-version", help="the version in the archive's name (tools/ci/package_version.py; "
                        "default: from the commit's tags)")
    parser.add_argument("--skip-archive", action="store_true", help="only the folder")
    args = parser.parse_args()
    if args.check:
        check(args.check.resolve(), SYSTEM)
        return 0
    if args.viewer_root is None:
        parser.error("name the viewer's prefix with --viewer-root or PRISM_VIEWER_ROOT (tools/build_viewer.py)")
    package, prefix = args.package.resolve(), args.viewer_root.resolve()
    commit, version = commit_and_version(package)
    try:
        label = args.package_version or package_version.label(commit, None)
    except subprocess.CalledProcessError:
        raise SystemExit(f"this checkout lacks commit {commit}: name the version with --package-version") from None
    package_version.check_label(label, version, commit)
    out = (args.out or package.parent).resolve()
    folder, archive = out / f"prismrt-viewer-{label}", out / f"prismrt-viewer-{label}-{SYSTEM.archive}"
    if folder.is_relative_to(package):
        raise SystemExit(f"--out {out} is in the PrismRT package")
    setup = out / f"prismrt-viewer-{label}-{SETUP}"
    for old in (archive, setup):
        old.unlink(missing_ok=True)
    if SYSTEM is WINDOWS and not args.skip_archive:
        inno_setup()
    if folder.exists():
        shutil.rmtree(folder)
    assemble(package, prefix, folder, SYSTEM)
    if SYSTEM is WINDOWS:
        write_path_marker([folder], folder / PATH_MARKER, root="..")
    elif SYSTEM is LINUX:
        relocate_linux(folder)
    else:
        relocate_macos(folder)
        write_app(folder / APP, version)
        # The programs and libraries in it are signed already; this signature covers every file.
        subprocess.run(["codesign", "--force", "--sign", "-", str(folder / APP)], check=True)
    check(folder, SYSTEM)
    check_no_local_paths(folder, (folder, package, prefix), "viewer's package")
    size = sum(path.lstat().st_size for path in folder.rglob("*") if not path.is_dir())
    print(f"package: {folder} ({size / 2**20:.0f} MiB)")
    if not args.skip_archive:
        write_archive(folder, archive, SYSTEM)
        made = [archive]
        if SYSTEM is WINDOWS:
            write_setup(folder, setup, label)
            made.append(setup)
        for file in made:
            print(f"archive: {file} ({file.stat().st_size / 2**20:.0f} MiB)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
