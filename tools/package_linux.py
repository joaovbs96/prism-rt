#!/usr/bin/env python3
"""Builds the relocatable PrismRT Linux package (a folder and a tarball).

    python3 tools/package_linux.py [--build-dir build-linux] [--out <dir>] [--commit HEAD] [--package-version V]
                                   [--python <python prefix>] [--viewer-root <dir> | --skip-viewer]
                                   [--no-usdview] [--skip-archive]

The Linux counterpart of tools/package_macos.py and tools/package_windows.ps1,
with the same layout and launchers (tools/package/linux): installs PrismRT
from an existing build (the PrismRT command line, libprism, libprism_usd, the
Hydra delegate and its usdview plug-in, and the Python package prismrt with
its extension modules), copies OpenUSD with usdview and the pbrt-v4, Mitsuba 3,
glTF and OBJ plugins (build_wheel.SCENE_PLUGINS), the MaterialX libraries,
the MDL SDK, DXC, PrismRT Viewer (tools/package_viewer.py), a private CPython
with PySide6, PyOpenGL, NumPy and
OpenColorIO (``--python``, default the build's: a CPython
with a shared libpython whose site-packages hold the distributions
tools/deps.json names), writes the launchers, README,
VERSION.txt and the licences, and archives the folder as
``prismrt-<version>-linux-x86_64.tar.gz``, whose top-level folder is
``prismrt-<version>`` (the version as tools/ci/package_version.py gives it).

``--no-usdview`` writes the command-line package instead, archived as
``prismrt-<version>-linux-x86_64-cli.tar.gz``: no usdview, no viewer, no Hydra delegate
(a delegate without a Hydra application to load it) and no private Python.
Its prismrt runs on a CPython 3.12 or later of the system (the extension
modules use the stable ABI and link no libpython), through
prism_python.sh; the OpenUSD it copies must be built without Python
bindings, whose libraries would link a libpython the package does not ship.

Every ELF file outside the private Python's site-packages is made relocatable
as in the wheel (tools/wheel_linux.py): the libraries they need are found by
walking their dynamic sections, copied into lib/ when not already in the
package, stripped of debug information and symbol tables, and loaded through ``DT_RUNPATH``
entries relative to ``$ORIGIN``; the package is checked to load nothing
from outside itself except the libraries every Linux system provides. The
tool needs patchelf, readelf and strip.

Not bundled: the C and C++ runtimes and the Vulkan loader (the system's; the
renderer falls back to the CPU without a Vulkan driver) and the graphics and
windowing libraries Qt loads (libGL, libxcb and others). Dependency
locations come from the build's prism-runtime.json and CMake cache.
"""

from __future__ import annotations

import argparse
import ast
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build_wheel import (SCENE_PLUGIN_FIXTURES, SHADER_PACK, check_file_formats, check_no_embedded_build_paths,  # noqa: E402
                         check_no_local_paths, check_scene_plugins, installed_license, license_name,
                         openvdb_licenses, remove_bytecode, scene_plugin_library_folders, scene_plugin_licenses,
                         scene_plugins, usdview_licenses)
import wheel_linux  # noqa: E402
from wheel_linux import (MDL_LIBRARIES, SYSTEM_LICENSES, Dynamic, Walker, check, dxc_library, file_name,  # noqa: E402
                         is_elf, private_name, relink, run, strip_symbols)
import package_viewer  # noqa: E402

# Licences of the system libraries the package bundles besides the wheel's.
SYSTEM_LICENSES = SYSTEM_LICENSES + (
    ("libffi", "libffi", ("/usr/share/licenses/libffi/LICENSE", "/usr/share/doc/libffi8/copyright")),
    # The private Python's _bz2 and _lzma modules link libbz2 and liblzma.
    ("libbz2", "bzip2", ("/usr/share/licenses/bzip2/LICENSE", "/usr/share/licenses/bzip2-libs/LICENSE",
                         "/usr/share/doc/libbz2-1.0/copyright")),
    # xz's COPYING names liblzma's licence: public domain up to xz 5.4, 0BSD
    # since (its text in COPYING.0BSD, below).
    ("liblzma", "xz", ("/usr/share/licenses/xz/COPYING", "/usr/share/doc/xz/COPYING",
                       "/usr/share/doc/liblzma5/copyright")),)
# Shipped when the system has them: the 0BSD text of a newer liblzma.
SYSTEM_LICENSES_OPTIONAL = (
    ("liblzma", "xz", ("/usr/share/doc/xz/COPYING.0BSD", "/usr/share/licenses/xz/COPYING.0BSD")),)
# The LGPL-2.1 text NumPy's libquadmath (LGPL-2.1-or-later) needs: the
# system's copy (GCC's, glibc's or the SPDX text). Qt's licence texts are in
# tools/licenses (build_wheel.usdview_licenses).
LGPL21_TEXTS = ("/usr/share/licenses/gcc/COPYING.LIB", "/usr/share/licenses/glibc/COPYING.LIB",
                "/usr/share/licenses/spdx/LGPL-2.1-or-later.txt", "/usr/share/common-licenses/LGPL-2.1")

# The libraries the system provides besides the wheel's: the OpenGL and X11
# stack Qt and USD's GL libraries load (they belong to the graphics driver
# and the desktop) and libuuid.
# libpython is the package's own Python's, not the system's (the wheel uses
# the interpreter's).
wheel_linux.SYSTEM = re.compile(
    wheel_linux.SYSTEM.pattern.replace(r"|^libpython3\.\d+\.so(\.\d+)*$", "") + r"|^(libGL|libGLX|libGLdispatch|libOpenGL|libEGL|libX\w+|libxcb[\w-]*|libSM|libICE"
    r"|libuuid)\.so(\.\d+)*$")
assert "libpython" not in wheel_linux.SYSTEM.pattern

ROOT = Path(__file__).resolve().parent.parent


def package_label(commit: str, given: str | None) -> tuple[str, str]:
    """(version, label). The label names the archive and its top-level folder: the version for a
    release build, else <version>-dev-g<sha> (tools/ci/package_version.py). CI passes it
    (--package-version, from the workflow's ref: a shallow clone or a container cannot see the
    tags); a local build takes it from the tags. VERSION.txt names the version only."""
    sys.path.insert(0, str(ROOT / "tools/ci"))
    import package_version
    version = package_version.version_at(commit)
    if given is None:
        return version, package_version.label(commit, None)
    sha = package_version.git("rev-parse", "--short=7", f"{commit}^{{commit}}").strip()
    if given not in (version, f"{version}-dev-g{sha}"):
        raise SystemExit(f"--package-version {given} is neither {version} nor {version}-dev-g{sha}")
    return version, given
TEMPLATES = ROOT / "tools/package/linux"
LAUNCHERS = ("env_setup.sh", "usdview.sh", "prism_render.sh", "list_devices.sh", "prism_python.sh", "README.txt")
# The command-line package's launchers: (template, name in the package).
CLI_LAUNCHERS = (("env_setup.sh", "env_setup.sh"), ("prism_render.sh", "prism_render.sh"),
                 ("list_devices.sh", "list_devices.sh"), ("prism_python_system.sh", "prism_python.sh"),
                 ("README-cli.txt", "README.txt"))
# The site-packages distributions usdview needs (PySide6's Essentials only),
# and the ones it uses when present: without OpenColorIO's Python bindings
# usdview's OCIO menu stays empty, and its view still goes through
# OpenColorIO (OpenUSD's plugin) with the config's default view.
DISTRIBUTIONS = ("PySide6", "PySide6_Essentials", "shiboken6", "PyOpenGL", "numpy")
OPTIONAL_DISTRIBUTIONS = ("opencolorio",)
# Kept byte for byte as their wheels install them (LGPL-3.0: replaceable,
# unmodified shared libraries; checked against each wheel's RECORD).
UNMODIFIED_DISTRIBUTIONS = ("PySide6", "PySide6_Essentials", "shiboken6")
# Of PySide6, only what usdview loads: the modules it imports, the Qt
# libraries they and the plug-ins link, and the plug-in kinds a widget
# application loads on Linux. QML, the Qt tools (Designer, Linguist, qmlls
# and the rest), the other modules, translations and metadata stay out.
QT_MODULES = ("QtCore", "QtGui", "QtWidgets", "QtOpenGL", "QtOpenGLWidgets")
QT_PLUGINS = ("platforms", "xcbglintegrations", "platforminputcontexts", "platformthemes", "styles", "iconengines",
              "imageformats", "wayland-decoration-client", "wayland-graphics-integration-client",
              "wayland-shell-integration", "egldeviceintegrations")
QT_OWN_LIBRARY = re.compile(r"^(libQt6|libicu|libpyside6|libshiboken6)")
# Standard library extension modules left out: usdview needs none of them,
# and they link libraries (readline, gdbm, ncurses, sqlite, krb5) the package
# would have to redistribute.
PYTHON_UNUSED_MODULES = ("readline", "_gdbm", "_dbm", "_curses", "_curses_panel", "nis", "_sqlite3", "_crypt")
# hashlib's BLAKE2 module stays (hashlib logs an error without it) unless it
# links the system's libb2.
PYTHON_LIBB2_MODULE = "_blake2"
OIDN_MODULE = "libOpenImageDenoise_device_*.so*"
# The bundled image libraries the process may also load from the system
# (through the freetype, fontconfig and image plug-ins of Qt or Tk): they get
# names of their own (wheel_linux.private_name). The others keep theirs, which
# programs built with the SDK's components and run with the package link.
PRIVATE_LIBRARY = re.compile(r"^(libpng16|libz|libexpat|libjpeg|libturbojpeg|libtiff|libwebp|libwebpmux|libwebpdemux"
                             r"|libsharpyuv|libzstd|libdeflate|libfreetype|libharfbuzz)\.so")
SKIP_FILES = re.compile(r"(\.a|\.o|\.pyc|\.pdb|\.cmake)$")
# In data trees a directory name says nothing: MaterialX's libraries keep shader
# sources in stdlib/genosl/include.
SKIP_DIRS = {"__pycache__", "cmake", "pkgconfig"}
PYTHON_SKIP_DIRS = SKIP_DIRS | {"include", "test", "tests", "idlelib", "tkinter", "turtledemo", "ensurepip", "lib2to3",
                                "config-3.12-x86_64-linux-gnu", "site-packages"}


def copy_tree(source: Path, destination: Path, copied: dict[Path, Path], skip_dirs=SKIP_DIRS) -> None:
    """Copies a tree (symlinks kept), recording each regular file's real
    source path -> its copy."""
    for path in sorted(source.rglob("*")):
        relative = path.relative_to(source)
        if any(part in skip_dirs for part in relative.parts[:-1]) or path.name in skip_dirs and path.is_dir():
            continue
        if path.is_dir() and not path.is_symlink():
            continue
        copy_tree_entry(path, destination / relative, copied)


def copy_tree_entry(path: Path, target: Path, copied: dict[Path, Path]) -> None:
    """One file or symlink of a tree, as copy_tree copies it."""
    if SKIP_FILES.search(path.name):
        return
    target.parent.mkdir(parents=True, exist_ok=True)
    if path.is_symlink():
        if target.is_symlink() or target.exists():
            target.unlink()
        target.symlink_to(path.readlink())
        return
    shutil.copy2(path, target)
    copied[path.resolve()] = target


def copy_file(source: Path, target: Path, copied: dict[Path, Path]) -> None:
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, target)
    copied[source.resolve()] = target


def distribution_records(python: Path, names: tuple[str, ...]) -> list[tuple[Path, str, str | None, str]]:
    """(absolute source, path relative to site-packages, RECORD hash
    "sha256=<urlsafe base64>" or None, distribution) of the installed
    distributions' files."""
    script = (
        "import importlib.metadata as m, json, sys\n"
        "out = []\n"
        "for name in sys.argv[1:]:\n"
        "    d = m.distribution(name)\n"
        "    out += [(str(d.locate_file(f)), str(f), f'{f.hash.mode}={f.hash.value}' if f.hash else None, name)\n"
        "            for f in d.files or []]\n"
        "print(json.dumps(out))\n")
    result = subprocess.run([str(python), "-I", "-c", script, *names], check=True, capture_output=True, text=True)
    return [(Path(a), r, h, n) for a, r, h, n in json.loads(result.stdout)]


def installed_distributions(python: Path, names: tuple[str, ...]) -> tuple[str, ...]:
    """The distributions of `names` installed in `python`."""
    script = ("import importlib.metadata as m, sys\n"
              "for name in sys.argv[1:]:\n"
              "    try: m.distribution(name); print(name)\n"
              "    except m.PackageNotFoundError: pass\n")
    return tuple(run(str(python), "-I", "-c", script, *names).split())


def record_hash(path: Path) -> str:
    """A file's hash as a wheel's RECORD writes it."""
    import base64
    import hashlib
    digest = hashlib.sha256(path.read_bytes()).digest()
    return "sha256=" + base64.urlsafe_b64encode(digest).rstrip(b"=").decode("ascii")


def distribution_version(python: Path, name: str) -> str:
    return run(str(python), "-I", "-c", f"import importlib.metadata as m; print(m.version({name!r}))").strip()


def qt_selection(files: list[tuple[Path, str]]) -> tuple[set[str], list[str]]:
    """The PySide6 files (paths relative to site-packages) the package keeps,
    and the plug-ins left out because they link a Qt library the
    distributions do not install."""
    present = {relative: source for source, relative in files if source.is_file()}
    pyside = [relative for relative in present if Path(relative).parts[:1] == ("PySide6",)]
    providers = {Path(r).name: r for r in present
                 if Path(r).parts[:3] == ("PySide6", "Qt", "lib") or Path(r).parts[:1] == ("shiboken6",)
                 or (Path(r).parts[:1] == ("PySide6",) and len(Path(r).parts) == 2 and QT_OWN_LIBRARY.match(Path(r).name))}
    keep: set[str] = set()
    roots: list[str] = []
    plugins: list[str] = []
    for relative in pyside:
        parts = Path(relative).parts
        name = parts[-1]
        if len(parts) == 2:
            module = name.split(".", 1)[0]
            if name.endswith((".abi3.so", ".pyi")):
                if module in QT_MODULES:
                    keep.add(relative)
                    if name.endswith(".so"):
                        roots.append(relative)
            elif name.startswith("libpyside6.abi3.so"):
                keep.add(relative)
                roots.append(relative)
            elif name.endswith((".py", ".typed")):
                keep.add(relative)
        elif parts[1] in ("support", "scripts", "QtAsyncio"):
            keep.add(relative)
        elif parts[1:3] == ("Qt", "plugins") and len(parts) == 5 and parts[3] in QT_PLUGINS:
            plugins.append(relative)

    def own_libraries(relative: str) -> list[str | None]:
        """The package files of the Qt-family libraries `relative` needs
        (None for one the distributions lack)."""
        return [providers.get(n) for n in Dynamic(present[relative]).needed if QT_OWN_LIBRARY.match(n)]

    skipped: list[str] = []
    for plugin in plugins:
        if all(own_libraries(plugin)):
            keep.add(plugin)
            roots.append(plugin)
        else:
            skipped.append(plugin)
    pending = list(roots)
    seen: set[str] = set()
    while pending:
        relative = pending.pop()
        if relative in seen:
            continue
        seen.add(relative)
        for dependency in own_libraries(relative):
            if dependency is None:
                raise SystemExit(f"PySide6 lacks a library {relative} links")
            keep.add(dependency)
            pending.append(dependency)
    return keep, skipped


def check_render(package: Path) -> None:
    """Renders the bundled Cornell box on the CPU with the package's launcher
    and an empty cache: it must succeed without the warning that the MaterialX
    libraries differ from the ones the build's repairs were checked against."""
    with tempfile.TemporaryDirectory() as directory:
        image = Path(directory) / "check.exr"
        result = subprocess.run(
            [str(package / "prism_render.sh"), "--scene", str(package / "bin/assets/scenes/CornellBox.usda"),
             "--camera", "/World/Camera", "--device", "cpu", "--width", "32", "--height", "32", "--spp", "1",
             "--denoise", "none", "--output", str(image)],
            env={**os.environ, "PRISM_CACHE_DIR": str(Path(directory) / "cache")},
            capture_output=True, text=True, errors="replace", timeout=300)
        log = result.stdout + result.stderr
        if result.returncode != 0 or not image.is_file():
            raise SystemExit(f"the packaged command line failed ({result.returncode}):\n{log}")
        warnings = [line for line in log.splitlines() if "MaterialX libraries" in line]
        if warnings:
            raise SystemExit("the packaged command line warns:\n  " + "\n  ".join(warnings))


# The scene plugin check of the command-line package, whose USD has no Python
# bindings: prismrt.usd opens the fixtures through the scene plugins (geometry,
# the camera and a CPU render that is not black).
SCENE_PLUGIN_CHECK_NO_PXR = """
import sys
import numpy
import prismrt
import prismrt.usd
renderer = prismrt.Renderer(disable_vulkan=True, cache_directory=sys.argv[1])
for path, camera in zip(sys.argv[2::2], sys.argv[3::2]):
    scene = renderer.create_scene()
    loaded = prismrt.usd.load(scene, path)
    assert loaded.renderable_placements > 0 and camera in loaded.cameras, path
    scene.commit()
    session = renderer.create_session(scene, device="cpu", allow_fallback=False, width=16, height=16,
                                      camera=camera, samples=4, adaptive_threshold=0.0, seed=1)
    pixels = numpy.asarray(session.render().aovs["color"])
    assert numpy.isfinite(pixels).all() and pixels.max() > 0, path
    print(path, loaded.renderable_placements, "placements")
"""


def check_scene_plugins_no_pxr(python: Path, render: Path) -> None:
    """build_wheel.check_scene_plugins without pxr: the fixtures through
    prismrt.usd with the package's prism_python.sh, then the command line."""
    fixtures = ROOT / "tests/hydra/fixtures/scene_plugins"
    with tempfile.TemporaryDirectory() as directory:
        script = Path(directory) / "scene_plugin_check.py"
        script.write_text(SCENE_PLUGIN_CHECK_NO_PXR, encoding="utf-8")
        arguments = [str(python), str(script), str(Path(directory) / "cache")]
        for file, camera in SCENE_PLUGIN_FIXTURES:
            arguments += [str(fixtures / file), camera]
        result = subprocess.run(arguments, capture_output=True, text=True, errors="replace", timeout=600)
        if result.returncode != 0:
            raise SystemExit(f"the package's prismrt does not open the scene plugin fixtures:\n"
                             f"{result.stdout}{result.stderr}")
        print(result.stdout.strip())
        for file, camera in SCENE_PLUGIN_FIXTURES:
            image = Path(directory) / f"{file}.exr"
            run = subprocess.run(
                [str(render), "--scene", str(fixtures / file), "--camera", camera,
                 "--device", "cpu", "--width", "16", "--height", "16", "--spp", "1", "--denoise", "none",
                 "--output", str(image)],
                env={**os.environ, "PRISM_CACHE_DIR": str(Path(directory) / "cache")},
                capture_output=True, text=True, errors="replace", timeout=300)
            if run.returncode != 0 or not image.is_file():
                raise SystemExit(f"the packaged command line failed on {file} ({run.returncode}):\n"
                                 f"{run.stdout}{run.stderr}")


# The usdview check of the package with usdview, on Qt's offscreen platform (no
# display needed): usdview's modules and the Qt modules it imports load, a
# QApplication starts, OpenUSD lists the PrismRT delegate, and the delegate
# renders the Cornell box through UsdImagingGL on the CPU without a GL context
# until it converges.
USDVIEW_CHECK = """
import sys, time
from pxr import Gf, Sdf, Usd, UsdImagingGL
import pxr.Usdviewq.appController
from PySide6 import QtCore, QtGui, QtOpenGL, QtOpenGLWidgets, QtWidgets
app = QtWidgets.QApplication(["usdview-check", "-platform", "offscreen"])
print("Qt", QtCore.qVersion(), "platform", app.platformName())
plugins = UsdImagingGL.Engine.GetRendererPlugins()
assert "HdPrismRendererPlugin" in plugins, plugins
parameters = UsdImagingGL.Engine.Parameters()
parameters.gpuEnabled = False
parameters.rendererPluginId = "HdPrismRendererPlugin"
engine = UsdImagingGL.Engine(parameters)
assert engine.GetCurrentRendererId() == "HdPrismRendererPlugin", engine.GetCurrentRendererId()
stage = Usd.Stage.Open(sys.argv[1])
engine.SetCameraPath(Sdf.Path(sys.argv[2]))
engine.SetRenderViewport(Gf.Vec4d(0, 0, 32, 32))
engine.SetRendererSetting("prism:sampling:samples", 2)
params = UsdImagingGL.RenderParams()
deadline = time.monotonic() + 240
while True:
    engine.Render(stage.GetPseudoRoot(), params)
    if engine.IsConverged():
        break
    assert time.monotonic() < deadline, "the delegate did not converge"
    time.sleep(0.05)
print("delegate", engine.GetRendererDisplayName("HdPrismRendererPlugin"), "converged")
"""


def check_usdview(package: Path) -> None:
    """usdview.sh --help, then USDVIEW_CHECK with the package's Python."""
    environment = {**os.environ, "PRISM_DEVICE": "cpu"}
    with tempfile.TemporaryDirectory() as directory:
        environment["PRISM_CACHE_DIR"] = str(Path(directory) / "cache")
        result = subprocess.run([str(package / "usdview.sh"), "--help"], env=environment, capture_output=True,
                                text=True, errors="replace", timeout=300)
        if result.returncode != 0 or "usage" not in result.stdout.lower():
            raise SystemExit(f"usdview.sh --help failed ({result.returncode}):\n{result.stdout}{result.stderr}")
        script = Path(directory) / "usdview_check.py"
        script.write_text(USDVIEW_CHECK, encoding="utf-8")
        result = subprocess.run([str(package / "prism_python.sh"), str(script),
                                 str(package / "bin/assets/scenes/CornellBox.usda"), "/World/Camera"],
                                env=environment, capture_output=True, text=True, errors="replace", timeout=600)
        if result.returncode != 0:
            raise SystemExit(f"the package's usdview modules, Qt or delegate failed ({result.returncode}):\n"
                             f"{result.stdout}{result.stderr}")
        print(result.stdout.strip())


def nlohmann_json_license(header: Path) -> str | None:
    """The MIT notice at the top of nlohmann/json's single header (tinygltf
    bundles it and libprism compiles it in), which ships no licence file."""
    if not header.is_file():
        return None
    text = header.read_text(encoding="utf-8", errors="replace")
    match = re.search(r"Licensed under the MIT License.*?SOFTWARE\.\n", text, re.S)
    return match.group(0) if match else None


def usd_library_entries(usd_root: Path, other_roots: list[Path]) -> list[Path]:
    """The entries of USD's lib folder the package copies to usd/lib: all of
    them in a prefix of its own; in one merged prefix (USD's root is another
    component's too), USD's libraries and its usd and python folders only,
    the rest placed in lib like any other dependency."""
    lib = usd_root / "lib"
    entries = sorted(lib.iterdir())
    if usd_root.resolve() not in {root.resolve() for root in other_roots}:
        return entries
    return [entry for entry in entries if entry.name.startswith("libusd_") or entry.name in ("usd", "python")]


def prefix_licenses(usd_root: Path, materialx: Path, mdl_root: Path, tbb_root: Path
                    ) -> list[tuple[str, tuple[Path, ...], str | None, bool]]:
    """The licences of the dependencies installed in prefixes, at a prefix's
    top level or in share/licenses/<name>/ (the prism-rt-deps layout): each
    (component, candidates, the package's file name or None, required)."""
    mdl_extra = tuple((f"MDL-SDK-{Path(name).stem}", installed_license(mdl_root, "mdl-sdk", name), None, False)
                      for name in ("LICENSE_THIRDPARTY.md", "LICENSE_IMAGES.md"))
    tbb = tuple(tbb_root / name for name in ("LICENSE.txt", "licensing/LICENSE.txt", "share/doc/TBB/LICENSE.txt",
                                            "share/doc/tbb/LICENSE.txt", "share/licenses/onetbb/LICENSE.txt"))
    tbb_programs = tuple(tbb_root / name for name in ("third-party-programs.txt", "doc/third-party-programs.txt",
                                                     "share/licenses/onetbb/third-party-programs.txt"))
    return [("OpenUSD", installed_license(usd_root, "openusd", "LICENSE.txt"), None, True),
            ("OpenUSD-NOTICE", installed_license(usd_root, "openusd", "NOTICE.txt"), None, True),
            ("MaterialX", installed_license(materialx, "materialx", "LICENSE"), None, True),
            ("MaterialX", installed_license(materialx, "materialx", "THIRD-PARTY.md"), "MaterialX-THIRD-PARTY.md",
             False),
            ("MDL-SDK", (*installed_license(mdl_root, "mdl-sdk", "LICENSE.md"), mdl_root / "LICENSE.txt",
                         mdl_root / "LICENSE"), None, True),
            *mdl_extra,
            ("oneTBB", tbb, None, True),
            ("oneTBB", tbb_programs, "oneTBB-third-party-programs.txt", False)]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build-linux")
    parser.add_argument("--out", type=Path, help="output directory (default <build>/package)")
    parser.add_argument("--commit", default="HEAD", help="the commit the archive and VERSION.txt name")
    parser.add_argument("--package-version", help="the version in the archive's name (tools/ci/package_version.py; "
                        "default: from the commit's tags)")
    parser.add_argument("--python", type=Path, help="the private Python's prefix (default: the build's)")
    package_viewer.add_options(parser)
    parser.add_argument("--no-usdview", action="store_true",
                        help="the command-line package: no usdview, Hydra delegate or private Python")
    parser.add_argument("--skip-archive", action="store_true")
    args = parser.parse_args()
    check_no_embedded_build_paths(args.build_dir.resolve(), "package")
    if not sys.platform.startswith("linux"):
        raise SystemExit("package_linux.py builds the Linux package")
    for tool in ("patchelf", "readelf", "strip"):
        if not shutil.which(tool):
            raise SystemExit(f"{tool} not found: pip install patchelf (or the distribution's package), binutils")
    patchelf = shutil.which("patchelf")

    build = args.build_dir.resolve()
    out = (args.out or build / "package").resolve()
    runtime = json.loads((build / "prism-runtime.json").read_text(encoding="utf-8"))
    cache = {}
    for line in (build / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace").splitlines():
        match = re.match(r"^([A-Za-z0-9_.\-]+):[A-Z]+=(.*)$", line)
        if match:
            cache[match.group(1)] = match.group(2)
    deps = json.loads((ROOT / "tools/deps.json").read_text(encoding="utf-8"))
    # Seven characters, as the build information has (cmake/PrismBuildInfoGenerate.cmake): git's
    # default length grows with the clone's objects, so a shallow clone would name it differently.
    sha = run("git", "-C", str(ROOT), "rev-parse", "--short=7", f"{args.commit}^{{commit}}").strip()
    version, label = package_label(args.commit, args.package_version)
    usdview = not args.no_usdview
    viewer = package_viewer.viewer_root(args) if usdview else None
    if usdview:
        python_root = (args.python or Path(runtime["pythonRoot"]).parent).resolve()
        python = python_root / "bin/python3"
    elif args.python:
        raise SystemExit("--python names the private Python, which --no-usdview leaves out")
    usd_root = Path(runtime["usdRoot"]).resolve()
    mdl_root = Path(runtime["mdlSdkRoot"]).resolve()
    oidn = Path(runtime["oidnRuntime"]).resolve() if runtime.get("oidnRuntime") else None
    dxc = Path(cache.get("PRISM_DXC_EXECUTABLE", ""))
    if not dxc.is_file():
        raise SystemExit("the build names no DXC (PRISM_DXC_EXECUTABLE)")
    dxc = dxc.resolve()
    extensions = sorted((build / "python/prismrt").glob("_prism*.so"))
    usd_version = re.search(r"^USD_VERSION = (.*)$", (build / "python/prismrt/_build_config.py").read_text(), re.M)
    usd_version = tuple(ast.literal_eval(usd_version.group(1))) if usd_version else ()
    if not extensions:
        raise SystemExit(f"no extension modules in {build / 'python/prismrt'}: build the prismrt_python target")

    stage = out / "stage"
    package = out / "PrismRT"
    for directory in (stage, package):
        if directory.exists():
            shutil.rmtree(directory)
    print(f"Packaging PrismRT {sha} into {package}")
    run("cmake", "--install", str(build), "--prefix", str(stage))
    # GNUInstallDirs installs the libraries to lib64 on RHEL and its rebuilds
    # (the manylinux image); the package keeps them in lib.
    stage_lib = stage / "lib64" if (stage / "lib64/libprism.so").is_file() else stage / "lib"
    copied: dict[Path, Path] = {}

    # 1. PrismRT: the command line, its libraries, resources and assets, the
    #    Hydra delegate and its usdview plug-in.
    copy_file(stage / "bin/PrismRT", package / "bin/PrismRT", copied)
    copy_tree(stage / "bin/assets", package / "bin/assets", copied)
    for name in ("libprism.so", "libprism_usd.so"):
        copy_file(stage_lib / name, package / "lib" / name, copied)
    copy_tree(stage_lib / "resources", package / "lib/resources", copied)
    if usdview:
        copy_tree(stage_lib / "usd/plugins", package / "lib/usd/plugins", copied)
    for optional in ("vk_oidn",):
        if (stage_lib / optional).is_dir():
            copy_tree(stage_lib / optional, package / "lib" / optional, copied)
    shader_pack = stage_lib / SHADER_PACK
    if shader_pack.is_file():
        copy_file(shader_pack, package / "lib" / SHADER_PACK, copied)

    # 1a. The C++ SDK (docs/sdk.md): the public headers and the CMake package (find_package(Prism
    #     CONFIG)) of libprism and libprism_usd, which name the libraries in lib. A distribution that
    #     installs to lib64 has the package's files there, and its targets name lib64: both move to lib.
    run("cmake", "--install", str(build), "--component", "prism_sdk", "--prefix", str(package))
    if (package / "lib64").is_dir():
        shutil.copytree(package / "lib64", package / "lib", dirs_exist_ok=True)
        shutil.rmtree(package / "lib64")
        for cmake_file in (package / "lib/cmake/Prism").glob("*.cmake"):
            text = cmake_file.read_text(encoding="utf-8")
            cmake_file.write_text(text.replace("/lib64", "/lib"), encoding="utf-8")
    for sdk_file in ("include/prism/renderer.h", "lib/cmake/Prism/PrismConfig.cmake", "lib/cmake/Prism/PrismTargets.cmake"):
        if not (package / sdk_file).is_file():
            raise SystemExit(f"the SDK install has no {sdk_file}")

    # 1b. The Python package prismrt: its modules and extension modules in
    #     lib/python/prismrt, found beside the libraries they load.
    module = package / "lib/python/prismrt"
    for path in sorted((build / "python/prismrt").iterdir()):
        if path.name in ("_build_config.py", "__pycache__") or not path.is_file():
            continue
        copy_file(path, module / path.name, copied)
    (module / "_build_config.py").write_text(
        '"""Written by tools/package_linux.py: paths relative to the package (prismrt/_dll.py)."""\n'
        "PACKAGED = True\n"
        "COMPANIONS = {}\n"
        "DLL_DIRECTORIES = []\n"
        "ENVIRONMENT = {\n"
        "    'PRISM_MATERIALX_LIBRARY_PATH': '../../../materialx/libraries',\n"
        "    'PXR_MTLX_STDLIB_SEARCH_PATHS': '../../../materialx/libraries',\n"
        "    'PRISM_MATERIALX_MDL': '../../../materialx/libraries/mdl',\n"
        "    'MDL_SDK_ROOT': '../../../mdl',\n"
        "    'PRISM_DXC_DEFAULT': '../../../dxc/dxc',\n"
        "}\n"
        "PRELOAD = []\n"
        "USD_DLL_DIRECTORIES = []\n"
        f"USD_VERSION = {usd_version!r}\n"
        "USD_LIBRARY = '../../../usd/lib/libusd_usd.so'\n"
        "MSVC_RUNTIME_MINIMUM = None\n", encoding="utf-8")

    # 2. OpenUSD (libraries, Python modules, plug-in resources, usdview),
    #    with the scene plugins beside USD's own plug-ins (USD's
    #    plugin/usd/plugInfo.json includes */resources/).
    for entry in usd_library_entries(usd_root, [mdl_root, Path(runtime["materialXRoot"])]):
        if entry.is_dir() and not entry.is_symlink():
            if entry.name not in SKIP_DIRS:
                copy_tree(entry, package / "usd/lib" / entry.name, copied)
        else:
            copy_tree_entry(entry, package / "usd/lib" / entry.name, copied)
    if (usd_root / "plugin").is_dir():
        copy_tree(usd_root / "plugin", package / "usd/plugin", copied)
    scene = scene_plugins(cache, ".so")
    for name, library in scene:
        copy_file(library, package / "usd/plugin/usd" / library.name, copied)
        copy_tree(library.parent / name, package / "usd/plugin/usd" / name, copied)
    if usdview:
        copy_file(usd_root / "bin/usdview", package / "usd/bin/usdview", copied)
        # The script's interpreter line names the build's Python; the launchers run
        # it with the package's.
        script = package / "usd/bin/usdview"
        lines = script.read_text(encoding="utf-8").splitlines(keepends=True)
        if lines and lines[0].startswith("#!"):
            lines[0] = "#!/usr/bin/env python3\n"
            script.write_text("".join(lines), encoding="utf-8")
    elif (usd_root / "lib/python").is_dir():
        raise SystemExit(f"{usd_root} has Python bindings: --no-usdview needs an OpenUSD built without them "
                         "(tools/build_usd_linux.sh --no-python)")

    # 3. MaterialX data, the MDL SDK (MDL_SDK_ROOT layout), DXC.
    copy_tree(Path(runtime["materialXLibraries"]), package / "materialx/libraries", copied)
    for name in MDL_LIBRARIES:
        if not (mdl_root / "lib" / name).is_file():
            raise SystemExit(f"missing {mdl_root / 'lib' / name}")
        copy_file(mdl_root / "lib" / name, package / "mdl/lib" / name, copied)
    copy_file(dxc, package / "dxc/dxc", copied)
    # DXC loads libdxcompiler.so by name at run time: beside it, on its run path.
    dxc_compiler = dxc_library(dxc, Walker())
    if dxc_compiler is None:
        raise SystemExit(f"libdxcompiler.so, which {dxc} loads, not found")
    copy_file(dxc_compiler, package / "dxc/libdxcompiler.so", copied)

    # 4. The private Python and the packages usdview needs (none in the
    #    command-line package).
    target_site = python_dir = None
    if usdview:
        for name in ("bin", "lib"):
            copy_tree(python_root / name, package / "python" / name, copied,
                      skip_dirs=PYTHON_SKIP_DIRS)
        for name in sorted((package / "python/bin").iterdir()):
            if not re.fullmatch(r"python3?(\.\d+)?", name.name):
                name.unlink()
        for name in PYTHON_UNUSED_MODULES + (PYTHON_LIBB2_MODULE,):
            for module_file in (package / "python/lib").glob(f"python3.*/lib-dynload/{name}.*.so"):
                if name == PYTHON_LIBB2_MODULE and not any(n.startswith("libb2.") for n in Dynamic(module_file).needed):
                    continue
                module_file.unlink()
                copied = {real: target for real, target in copied.items() if target != module_file}
        python_dirs = sorted((package / "python/lib").glob("python3.*"))
        if len(python_dirs) != 1:
            raise SystemExit(f"expected one python3.x library directory in {python_root / 'lib'}")
        python_dir = python_dirs[0].name
        target_site = python_dirs[0] / "site-packages"
        distributions = DISTRIBUTIONS + installed_distributions(python, OPTIONAL_DISTRIBUTIONS)
        for name in OPTIONAL_DISTRIBUTIONS:
            if name not in distributions:
                print(f"note: {name} is not installed in {python_root}: the package goes without it")
        records = distribution_records(python, distributions)
        files = [(source, relative) for source, relative, _, _ in records]
        qt_files, qt_skipped = qt_selection(files)
        for plugin in qt_skipped:
            print(f"note: left out {plugin} (links a Qt library PySide6 Essentials does not install)")
        for source, relative in files:
            parts = Path(relative).parts
            if parts[:1] == ("PySide6",) and relative not in qt_files:
                continue
            if source.is_file() and not SKIP_FILES.search(source.name) and "__pycache__" not in parts \
                    and not relative.startswith(".."):
                copy_file(source, target_site / relative, copied)
        # Some distributions install a .pth file (none of these do): it would
        # need its target in the package.
        if any(Path(r).suffix == ".pth" for _, r in files):
            raise SystemExit("a distribution installs a .pth file: add its target to the package")

    # 5. Relocation: walk every ELF file outside the private Python's
    #    site-packages from its source, place the libraries the package lacks
    #    in lib/ (OIDN's device modules too, which OIDN loads from its own
    #    directory), strip and rewrite them all.
    walker = Walker()
    walker.library_path += [str(folder) for folder in scene_plugin_library_folders(scene)]
    site_package = target_site
    roots = [source for source, target in copied.items()
             if (site_package is None or not target.is_relative_to(site_package)) and is_elf(target)]
    for source in roots:
        walker.walk(source)
    if viewer:
        # Its host has no run path (tools/build_viewer.py): its libraries are those of the build.
        walker.library_path += [folder for folder in runtime["libraryDirs"].split(":") if folder]
        for name in (package_viewer.VIEWER, package_viewer.HOST):
            copy_file(viewer / "bin" / name, package / "bin" / name, copied)
            walker.walk(viewer / "bin" / name)
    if oidn:
        for modulefile in sorted(oidn.glob(OIDN_MODULE)):
            if not modulefile.is_symlink():
                walker.walk(modulefile)
    if walker.missing:
        details = ", ".join(f"{name} (loaded by {loader})" for name, loader in sorted(walker.missing.items()))
        raise SystemExit(f"unresolved dependencies: {details}")
    final = {real: target for real, target in copied.items() if real in walker.inherited}
    placed = {}
    for real in walker.found:
        if real in final:
            continue
        name = file_name(walker, real)
        if PRIVATE_LIBRARY.match(name):
            name = private_name(name)
        target = package / "lib" / name
        clash = next((other for other, t in {**final, **placed}.items() if t == target), None)
        if clash:
            raise SystemExit(f"two libraries named {target.name}: {real} and {clash}")
        placed[real] = target
    for real, target in placed.items():
        shutil.copy2(real, target)
    final.update(placed)
    if not usdview:
        python_libraries = sorted(target.name for target in final.values() if target.name.startswith("libpython"))
        if python_libraries:
            raise SystemExit(f"the package has no Python, but its libraries link {python_libraries}")
    tbb = sorted({p.name for p in final.values() if p.name.startswith("libtbb.")})
    if len(tbb) != 1:
        raise SystemExit(f"expected one oneTBB library, found {tbb}")
    prism_copies = sorted(p.relative_to(package).as_posix() for p in package.rglob("libprism.so*"))
    if prism_copies != ["lib/libprism.so"]:
        raise SystemExit(f"expected one libprism.so, found {prism_copies}")
    for real, target in sorted(final.items()):
        target.chmod(target.stat().st_mode | 0o200)
        strip_symbols(target)
    # The private Python's packages are kept as their wheels install them
    # (run paths, symbols): PySide6's and shiboken6's files must stay the
    # wheels' (checked below).
    for real, target in sorted(final.items()):
        relink(target, real, final, walker, patchelf, (dxc_compiler,) if real == dxc else ())
    problems = check(package)
    # The private Python's packages are checked for information only: pip's
    # PySide6 ships Qt plug-ins that load libraries it does not install (SQL
    # drivers, WebEngine); usdview loads none of them.
    upstream = [p for p in problems if python_dir and p.startswith(f"python/lib/{python_dir}/site-packages/")]
    problems = [p for p in problems if p not in upstream]
    if problems:
        raise SystemExit("package check failed:\n  " + "\n  ".join(problems))
    if upstream:
        print(f"note: {len(upstream)} findings in the private Python's packages (as pip installs them)")
    if usdview:
        changed = []
        kept = 0
        for source, relative, digest, distribution in records:
            target = target_site / relative
            # Files without a hash are the installer's (RECORD, INSTALLER, REQUESTED).
            if distribution not in UNMODIFIED_DISTRIBUTIONS or digest is None or not target.is_file():
                continue
            kept += 1
            if record_hash(target) != digest:
                changed.append(relative)
        if changed:
            raise SystemExit("files of PySide6 or shiboken6 differ from their wheels:\n  " + "\n  ".join(changed))
        print(f"{kept} files of PySide6 and shiboken6 match their wheels' RECORD")

    # 6. Launchers, README, VERSION.txt.
    def version_of(name):
        # deps.json entries are objects; the README names only their version.
        entry = deps.get(name)
        value = entry.get("version") if isinstance(entry, dict) else None
        if not isinstance(value, str) or not re.fullmatch(r"[0-9][0-9A-Za-z.+-]*", value):
            raise SystemExit(f"tools/deps.json: {name}.version is not a plain version string: {value!r}")
        return value

    versions = "\n".join((
        f"  OpenUSD {version_of('openusd')}, MaterialX {version_of('materialx')}, "
        f"OpenSubdiv {version_of('opensubdiv')}",
        f"  oneTBB {version_of('onetbb')}, Embree {version_of('embree')}, MDL SDK {version_of('mdl_sdk')}"
        + (f", Open Image Denoise {version_of('oidn')}" if oidn else "")
        + (f", OpenVDB {version_of('openvdb')}" if runtime.get("openvdbRuntime") else ""),
        *((f"  Python {python_dir[len('python'):]}, PySide6 {distribution_version(python, 'PySide6')}",)
          if usdview else ())))
    if "{" in versions or "'" in versions:
        raise SystemExit("the README's dependency versions are not plain versions:\n" + versions)
    launchers = LAUNCHERS + ((package_viewer.LAUNCHER,) if viewer else ())
    for template, name in ((n, n) for n in launchers) if usdview else CLI_LAUNCHERS:
        text = (TEMPLATES / template).read_text(encoding="utf-8").replace("@PRISM_DEPENDENCY_VERSIONS@", versions)
        if not viewer:
            text = package_viewer.readme_without_viewer(text)
        (package / name).write_text(text, encoding="utf-8")
        (package / name).chmod(0o755 if name.endswith(".sh") and name != "env_setup.sh" else 0o644)
    (package / "VERSION.txt").write_text(f"{sha}\nversion {version}\n", encoding="ascii")
    # VERSION.txt names CMakeLists.txt's version, never another value held in `version`.
    sys.path.insert(0, str(ROOT / "tools/ci"))
    import package_version
    if version != package_version.version_at(args.commit):
        raise SystemExit(f"VERSION.txt would name {version!r}, not {package_version.version_at(args.commit)}")

    # 7. Licences where the dependencies ship them.
    licenses = package / "licenses"
    absent = []

    def take(component: str, *candidates) -> None:
        for candidate in candidates:
            if candidate and Path(candidate).is_file():
                licenses.mkdir(parents=True, exist_ok=True)
                shutil.copy2(candidate, licenses / license_name(component, Path(candidate)))
                return
        absent.append(component)

    def take_as(component: str, name: str, *candidates) -> None:
        for candidate in candidates:
            if Path(candidate).is_file():
                licenses.mkdir(parents=True, exist_ok=True)
                shutil.copy2(candidate, licenses / name)
                return
        absent.append(f"{component} ({name})")

    def also(component: str, source: Path, name: str | None = None) -> None:
        if source.is_file():
            licenses.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source, licenses / (name or license_name(component, source)))

    take("PrismRT", ROOT / "LICENSE")
    take("PrismRT-NOTICE", ROOT / "NOTICE")
    take("THIRD_PARTY_NOTICES", ROOT / "THIRD_PARTY_NOTICES.md")
    if viewer:
        package_viewer.copy_licenses(viewer, licenses)
    take("StandardShaderBall", ROOT / "resources/shaderball/LICENCE")
    licenses.mkdir(parents=True, exist_ok=True)
    absent += scene_plugin_licenses(scene, licenses)
    tbb_root = Path(cache.get("TBB_DIR", "/"))
    while tbb_root != tbb_root.parent and not (tbb_root / "lib").is_dir():
        tbb_root = tbb_root.parent
    for component, candidates, name, required in prefix_licenses(usd_root, Path(runtime["materialXRoot"]),
                                                                  mdl_root, tbb_root):
        if required:
            take(component, *candidates)
        else:
            source = next((candidate for candidate in candidates if candidate.is_file()), None)
            if source:
                also(component, source, name)
    subdiv = Path(runtime.get("openSubdivRoot") or "/nonexistent")
    take("OpenSubdiv", subdiv / "LICENSE.txt", ROOT / "tools/licenses/OpenSubdiv-LICENSE.txt")
    for component, key, names in (("Embree", "embree_DIR", ("doc/LICENSE.txt", "LICENSE.txt",
                                                            "share/doc/embree4/LICENSE.txt")),):
        root = Path(cache.get(key, "/"))
        while root != root.parent and not (root / "lib").is_dir():
            root = root.parent
        take(component, *(root / name for name in names))
        for extra in ("third-party-programs.txt", "doc/third-party-programs.txt"):
            also(component, root / extra, f"{component}-third-party-programs.txt")
    if oidn:
        doc = oidn.parent / "share/doc/OpenImageDenoise"
        take("OpenImageDenoise", doc / "LICENSE.txt")
        for name in ("third-party-programs.txt", "third-party-programs-oneTBB.txt"):
            also("OpenImageDenoise", doc / name, f"OpenImageDenoise-{name}")
    for candidates in openvdb_licenses(runtime):
        take("OpenVDB", *candidates)
    # Boost's headers are compiled into the MDL SDK (the Boost licence asks
    # for no notice with object code; it ships all the same).
    also("Boost", mdl_root / "share/licenses/boost/LICENSE_1_0.txt", "Boost-LICENSE_1_0.txt")
    if usdview:
        take("Python", python_root / "LICENSE.txt", python_root / "lib" / python_dir / "LICENSE.txt")
        # The licences of the software CPython incorporates (expat, libmpdec,
        # HACL* and others): tools/build_python_linux.sh installs the source's
        # Doc/license.rst.
        incorporated = python_root / "share/licenses/python/license.rst"
        if incorporated.is_file():
            also("Python", incorporated, "Python-license-incorporated-software.rst")
        else:
            print(f"note: {incorporated} not found (a CPython not built by tools/build_python_linux.sh): "
                  "the licences of the software CPython incorporates are not shipped")
    take("tinygltf", ROOT / "external/tinygltf/LICENSE")
    json_notice = nlohmann_json_license(ROOT / "external/tinygltf/json.hpp")
    if json_notice:
        (licenses / "nlohmann-json-LICENSE.txt").write_text(json_notice, encoding="utf-8")
    else:
        absent.append("nlohmann/json (tinygltf's json.hpp)")
    take("tinyobjloader", ROOT / "external/tinyobj/LICENSE")
    take("NVIDIA-OptiX-samples", ROOT / "tools/licenses/NVIDIA-OptiX-samples-LICENSE.txt")
    take("embree-tinyobj-example", ROOT / "tools/licenses/embree-tinyobj-example-LICENSE.txt")
    nanobind = Path(cache.get("nanobind_DIR", "/nonexistent")).parent.parent
    take("nanobind", *sorted(nanobind.glob("nanobind-*.dist-info/licenses/LICENSE")), nanobind / "LICENSE")
    take("DXC", ROOT / "tools/licenses/DXC-LICENSE.txt")
    also("VulkanSDK", dxc.parent.parent / "Licenses/LICENSE.txt", "VulkanSDK-LICENSE.txt")
    prefix = Path(cache.get("CMAKE_PREFIX_PATH", "").split(";")[0] or "/nonexistent")
    # The image libraries' build script installs each package's licences to share/licenses/<name>.
    if (prefix / "share/licenses").is_dir():
        shutil.copytree(prefix / "share/licenses", licenses / "image-libraries", dirs_exist_ok=True)
    for library in ("openimageio", "opencolorio", "openexr", "imath"):
        if not (licenses / "image-libraries" / library).is_dir():
            absent.append(f"image library {library}")
    # Qt, PySide6 and shiboken6 (LGPL-3.0; their wheels carry no licence
    # files), Qt's third-party code, the ICU libraries the Linux wheel ships
    # beside Qt, and PyOpenGL (whose wheel has no licence file). NumPy's wheel
    # bundles libquadmath (LGPL-2.1-or-later), whose licence its LICENSE.txt
    # names without the text.
    if usdview:
        icu = sorted(target_site.glob("PySide6/Qt/lib/libicuuc.so.*"))
        usdview_licenses(licenses, distribution_version(python, "PySide6"),
                         target_site.relative_to(package).as_posix(),
                         "the Qt libraries in Qt/lib and the plug-ins in Qt/plugins",
                         "Every file kept is byte for byte the wheel's (the packaging script checks each "
                         "against the wheel's record of its hash).",
                         icu[0].name.split(".so.")[1].split(".")[0] if icu else None)
        if any(target_site.glob("numpy.libs/libquadmath*")):
            take_as("NumPy libquadmath", "numpy-libquadmath-LGPL-2.1.txt", *LGPL21_TEXTS)
    # The Python distributions' licences.
    for dist_info in sorted(target_site.glob("*.dist-info")) if target_site else ():
        for sub in ("", "licenses"):
            for found in sorted((dist_info / sub).glob("LICENSE*")) if (dist_info / sub).is_dir() else []:
                (licenses / "python").mkdir(parents=True, exist_ok=True)
                shutil.copy2(found, licenses / "python" / f"{dist_info.name.removesuffix('.dist-info')}-{found.name}")
    # Libraries the build took from the system.
    system_sources = [real for real in placed if real.is_relative_to("/usr") or real.is_relative_to("/lib")]
    known = tuple(prefix_name for prefix_name, _, _ in SYSTEM_LICENSES)
    for prefix_name, component, candidates in SYSTEM_LICENSES:
        if any(real.name.startswith(prefix_name) for real in system_sources):
            paths = [Path(c) if Path(c).is_absolute() else ROOT / c for c in candidates]
            take(component, *paths)
    for prefix_name, component, candidates in SYSTEM_LICENSES_OPTIONAL:
        if any(real.name.startswith(prefix_name) for real in system_sources):
            for candidate in candidates:
                also(component, Path(candidate))
    for real in system_sources:
        if not real.name.startswith(known):
            absent.append(f"{real.name} (from the system)")
    shutil.rmtree(stage)
    # The checks run the package's own Python, which would write __pycache__ folders naming the
    # staging folder into the package: none from Python run directly, and any the launchers'
    # Python writes are removed before the archive.
    os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
    check_render(package)
    if (package / "lib" / "prism_shaders.pack").is_file():
        subprocess.run([package / "prism_python.sh", ROOT / "tests/python/wheel_shader_pack.py"], check=True)
    if usdview:
        check_scene_plugins(package / "prism_python.sh", package / "prism_render.sh")
        check_usdview(package)
        if viewer:
            package_viewer.check_viewer(package, version)
    else:
        check_scene_plugins_no_pxr(package / "prism_python.sh", package / "prism_render.sh")
    check_file_formats(package / "prism_python.sh")
    remove_bytecode(package)
    check_no_local_paths(package, (package, build), "package")

    size = sum(p.stat().st_size for p in package.rglob("*") if p.is_file() and not p.is_symlink())
    print(f"package: {package} ({size / 2**20:.0f} MiB)")
    if not args.skip_archive:
        # The command-line package has its own name, so both packages of one
        # commit can sit in one folder.
        # The top-level folder is prismrt-<label> on every platform.
        archive = out / f"prismrt-{label}-linux-x86_64{'' if usdview else '-cli'}.tar.gz"
        with tarfile.open(archive, "w:gz", compresslevel=6) as tar:
            tar.add(package, arcname=f"prismrt-{label}")
        print(f"archive: {archive} ({archive.stat().st_size / 2**20:.0f} MiB)")
    if absent:
        print("licences not found: " + ", ".join(absent), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
