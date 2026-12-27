#!/usr/bin/env python3
"""Builds the relocatable PrismRT macOS package (a folder and a tarball).

    python3 tools/package_macos.py [--build-dir build-mac] [--out <dir>] [--commit HEAD] [--package-version V]
                                   [--python <python prefix>] [--site-packages <dir>]
                                   [--viewer-root <dir> | --skip-viewer] [--skip-archive]

The macOS counterpart of tools/package_windows.ps1, with the same layout and
launchers (tools/package/macos): installs PrismRT from an existing build
(the PrismRT command line, libprism, libprism_usd, the Hydra delegate and its
usdview plug-in, the prismrt Python module on the same libraries), copies
OpenUSD with usdview and the pbrt-v4 and Mitsuba 3 plugins, and the glTF and
OBJ ones where tools/deps.json ships them (build_wheel.SCENE_PLUGINS), the MaterialX libraries, the MDL SDK, DXC,
PrismRT Viewer (tools/package_viewer.py), a private
Python (a relocatable python-build-standalone
install, ``--python``) with PySide6, PyOpenGL, NumPy and OpenColorIO
(``--site-packages``, the versions tools/deps.json names), writes the
launchers, README, VERSION.txt and the licences, and archives the folder as
``prismrt-<version>-macos-arm64.tar.gz``, whose top-level folder is
``prismrt-<version>`` (the version as tools/ci/package_version.py gives it).

Every Mach-O file outside the private Python is made relocatable as in the
wheel (tools/wheel_macos.py): the libraries they need are found by walking
their load commands, copied into lib/ when not already in the package, and
loaded through ``@rpath`` with ``@loader_path``-relative rpaths. Every Mach-O
file, the private Python's included, is stripped of its debug and local
symbols and signed again ad hoc, and the package is checked to load nothing from outside
itself or the system.

The Metal device translates its shaders with SPIRV-Cross, which the package
carries. Not bundled: Apple's Metal shader converter (redistribution is not
allowed); a build with its headers loads the user's copy, as the README says. Dependency locations come from the build's
prism-runtime.json and CMake cache.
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
from build_wheel import (EMBREE_LICENSE_FOLDERS, ONETBB_LICENSE_FOLDERS, LicenseFolder, check_file_formats,  # noqa: E402
                         check_no_embedded_build_paths, check_no_local_paths, check_scene_plugins, dependency_bundle,
                         embree_root, installed_license, nanobind_licenses, oidn_licenses, onetbb_root, openvdb_licenses,
                         python_entries, python_library_licenses, python_license, remove_bytecode,
                         scene_plugin_library_folders, scene_plugin_licenses, scene_plugins, ships_file_formats, usd_library_entries,
                         usdview_licenses)
from wheel_macos import (CONVERTER, DXC_LIBRARY, MDL_LIBRARIES, LoadCommands, Walker, check, install_name, is_macho,  # noqa: E402
                         relink, strip_and_sign)
import package_viewer  # noqa: E402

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
TEMPLATES = ROOT / "tools/package/macos"
LAUNCHERS = ("env_setup.sh", "usdview.sh", "prism_render.sh", "list_devices.sh", "python.sh", "README.txt")
# The site-packages distributions usdview needs (PySide6's Essentials only).
DISTRIBUTIONS = ("PySide6", "PySide6_Essentials", "shiboken6", "PyOpenGL", "numpy", "opencolorio")
# Of PySide6, only what usdview loads (qt_selection): the modules it imports,
# the Qt frameworks they and the plug-ins link, and the plug-in kinds a widget
# application loads on macOS. QML, the Qt tools (Designer, Linguist, lupdate
# and the rest), the other modules, translations and build metadata stay out.
QT_MODULES = ("QtCore", "QtGui", "QtWidgets", "QtOpenGL", "QtOpenGLWidgets")
QT_PLUGINS = ("platforms", "styles", "iconengines", "imageformats")
SKIP_FILES = re.compile(r"(\.a|\.o|\.pyc|\.pdb|\.cmake)$")
# In data trees a directory name says nothing: MaterialX's libraries keep shader
# sources in stdlib/genosl/include.
SKIP_DIRS = {"__pycache__", "cmake", "pkgconfig"}
PYTHON_SKIP_DIRS = SKIP_DIRS | {"include", "test", "tests", "idlelib", "tkinter", "turtledemo", "ensurepip",
                                "lib2to3", "site-packages"}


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


def copy_entries(entries: list[Path], destination: Path, copied: dict[Path, Path], skip_dirs=SKIP_DIRS) -> None:
    """The files and trees `entries` into a folder, as copy_tree copies them."""
    for entry in entries:
        if not entry.is_dir() or entry.is_symlink():
            copy_tree_entry(entry, destination / entry.name, copied)
        elif entry.name not in skip_dirs:
            copy_tree(entry, destination / entry.name, copied, skip_dirs)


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


def copy_file(source: Path, target: Path, copied: dict[Path, Path], thin: bool = False) -> None:
    target.parent.mkdir(parents=True, exist_ok=True)
    if thin:
        subprocess.run(["lipo", str(source), "-thin", "arm64", "-output", str(target)], check=True)
    else:
        shutil.copy2(source, target)
    copied[source.resolve()] = target


def qt_selection(files: list[tuple[Path, str]]) -> tuple[set[str], list[str]]:
    """The PySide6 files (paths relative to site-packages) the package keeps,
    and the plug-ins left out because they link a Qt framework the
    distributions do not install (Essentials' PDF image format needs Addons)."""
    present = {relative: source for source, relative in files}
    pyside = [relative for relative in present if Path(relative).parts[:1] == ("PySide6",)]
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
            elif name.startswith("libpyside6.") and name.endswith(".dylib"):
                keep.add(relative)
                roots.append(relative)
            elif name.endswith((".py", ".typed")):
                keep.add(relative)
        elif parts[1] in ("support", "scripts", "QtAsyncio"):
            keep.add(relative)
        elif parts[1:3] == ("Qt", "plugins") and len(parts) == 5 and parts[3] in QT_PLUGINS:
            plugins.append(relative)

    def framework_of(dependency: str) -> str | None:
        match = re.match(r"^@rpath/(Qt\w+)\.framework/", dependency)
        return match.group(1) if match else None

    def binary(framework: str) -> str:
        return f"PySide6/Qt/lib/{framework}.framework/Versions/A/{framework}"

    def frameworks_of(relative: str) -> set[str]:
        return {f for f in map(framework_of, LoadCommands(present[relative]).dependencies) if f}

    skipped: list[str] = []
    for plugin in plugins:
        if all(binary(f) in present for f in frameworks_of(plugin)):
            keep.add(plugin)
            roots.append(plugin)
        else:
            skipped.append(plugin)
    needed: set[str] = set()
    pending = [f for root in roots for f in frameworks_of(root)]
    while pending:
        framework = pending.pop()
        if framework in needed:
            continue
        if binary(framework) not in present:
            raise SystemExit(f"PySide6 lacks {framework}, which usdview's Qt modules link")
        needed.add(framework)
        pending.extend(frameworks_of(binary(framework)))
    for relative in pyside:
        parts = Path(relative).parts
        if parts[1:3] == ("Qt", "lib") and len(parts) > 3 and parts[3].removesuffix(".framework") in needed:
            keep.add(relative)
    return keep, skipped


def thin_to_arm64(path: Path) -> bool:
    """Thins a universal Mach-O file to its arm64 slice in place (the slice
    keeps its own signature). False when it is not universal."""
    archs = subprocess.run(["lipo", "-archs", str(path)], check=True, capture_output=True, text=True).stdout.split()
    if len(archs) < 2:
        return False
    if "arm64" not in archs:
        raise SystemExit(f"{path} has no arm64 slice")
    thinned = path.with_name(path.name + ".arm64")
    subprocess.run(["lipo", str(path), "-thin", "arm64", "-output", str(thinned)], check=True)
    shutil.copymode(path, thinned)
    thinned.replace(path)
    return True


def distribution_files(python: Path, names: tuple[str, ...]) -> list[tuple[Path, str]]:
    """(absolute source, path relative to site-packages) of the installed
    distributions' files, as their RECORDs list them."""
    script = (
        "import importlib.metadata as m, json, sys\n"
        "out = []\n"
        "for name in sys.argv[1:]:\n"
        "    d = m.distribution(name)\n"
        "    out += [(str(d.locate_file(f)), str(f)) for f in d.files or []]\n"
        "print(json.dumps(out))\n")
    result = subprocess.run([str(python), "-I", "-c", script, *names], check=True, capture_output=True, text=True)
    return [(Path(a), r) for a, r in json.loads(result.stdout)]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build-mac")
    parser.add_argument("--out", type=Path, help="output directory (default <build>/package)")
    parser.add_argument("--commit", default="HEAD", help="the commit the archive and VERSION.txt name")
    parser.add_argument("--package-version", help="the version in the archive's name (tools/ci/package_version.py; "
                        "default: from the commit's tags)")
    parser.add_argument("--python", type=Path, help="the private Python's prefix (default: the build's)")
    parser.add_argument("--site-packages", type=Path, required=True,
                        help="a site-packages holding " + ", ".join(DISTRIBUTIONS))
    package_viewer.add_options(parser)
    parser.add_argument("--skip-archive", action="store_true")
    args = parser.parse_args()
    check_no_embedded_build_paths(args.build_dir.resolve(), "package")
    if sys.platform != "darwin":
        raise SystemExit("package_macos.py builds the macOS package")

    viewer = package_viewer.viewer_root(args)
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
    sha = subprocess.run(["git", "-C", str(ROOT), "rev-parse", "--short=7", f"{args.commit}^{{commit}}"],
                         check=True, capture_output=True, text=True).stdout.strip()
    version, label = package_label(args.commit, args.package_version)
    python_root = (args.python or Path(runtime["pythonRoot"]).parent).resolve()
    usd_root = Path(runtime["usdRoot"]).resolve()
    mdl_root = Path(runtime["mdlSdkRoot"]).resolve()
    oidn = Path(runtime["oidnRuntime"]).resolve() if runtime.get("oidnRuntime") else None
    dxc = Path(cache.get("PRISM_DXC_EXECUTABLE", ""))
    if not dxc.is_file():
        raise SystemExit("the build names no DXC (PRISM_DXC_EXECUTABLE)")
    dxc = dxc.resolve()
    site = args.site_packages.resolve()
    venv_python = next((p for p in (site.parents[2] / "bin/python3", site.parents[2] / "bin/python")
                        if p.exists()), None)
    if venv_python is None:
        raise SystemExit(f"no Python beside {site} to read its distributions")

    stage = out / "stage"
    package = out / "PrismRT"
    for directory in (stage, package):
        if directory.exists():
            shutil.rmtree(directory)
    print(f"Packaging PrismRT {sha} into {package}")
    subprocess.run(["cmake", "--install", str(build), "--prefix", str(stage)], check=True, capture_output=True)
    copied: dict[Path, Path] = {}

    # 1. PrismRT: the command line, its libraries, resources and assets, the
    #    Hydra delegate and its usdview plug-in.
    copy_file(stage / "bin/PrismRT", package / "bin/PrismRT", copied)
    copy_tree(stage / "bin/assets", package / "bin/assets", copied)
    for name in ("libprism.dylib", "libprism_usd.dylib"):
        copy_file(stage / "lib" / name, package / "lib" / name, copied)
    copy_tree(stage / "lib/resources", package / "lib/resources", copied)
    copy_tree(stage / "lib/usd/plugins", package / "lib/usd/plugins", copied)
    if viewer:
        for name in (package_viewer.VIEWER, package_viewer.HOST):
            copy_file(viewer / "bin" / name, package / "bin" / name, copied)
    # The C++ SDK (docs/sdk.md): the public headers and the CMake package (find_package(Prism CONFIG))
    # of libprism and libprism_usd, which name the libraries in lib.
    subprocess.run(["cmake", "--install", str(build), "--component", "prism_sdk", "--prefix", str(package)],
                   check=True, capture_output=True)
    for sdk_file in ("include/prism/renderer.h", "lib/cmake/Prism/PrismConfig.cmake", "lib/cmake/Prism/PrismTargets.cmake"):
        if not (package / sdk_file).is_file():
            raise SystemExit(f"the SDK install has no {sdk_file}")
    # The prismrt Python package in lib/python, for the private Python. Its
    # extension modules find libprism and libprism_usd through the build
    # tree's rpath: in the stage that rpath names the stage's lib/, so the
    # walk below reaches the package's own libraries, not a second copy.
    python_build = build / "python/prismrt"
    # The stable-ABI modules (`_prism.abi3.so`) run on the package's Python
    # from 3.12 on.
    python_version = tuple(int(part) for part in sorted(
        p.name for p in (python_root / "lib").glob("python3.*") if p.is_dir())[0][len("python"):].split("."))
    if python_version < (3, 12):
        raise SystemExit(f"the package's Python is {python_version[0]}.{python_version[1]}: the stable ABI needs 3.12")
    extensions = sorted(python_build.glob("_prism*.so"))
    if not extensions:
        raise SystemExit(f"no extension modules in {python_build}: build the prismrt_python target")
    for extension in extensions:
        if ".abi3." not in extension.name:
            raise SystemExit(f"{extension.name} does not use the stable ABI: configure with Python 3.12 or later")
    staged_python = stage / "lib/python/prismrt"
    staged_python.mkdir(parents=True)
    for path in sorted(python_build.iterdir()):
        if path.name in ("_build_config.py", "__pycache__") or not path.is_file():
            continue
        source = path
        if path.suffix == ".so":
            source = staged_python / path.name
            shutil.copy2(path, source)
            subprocess.run(["install_name_tool", "-rpath", str(build), "@loader_path/../..", str(source)],
                           check=True, capture_output=True)
        copy_file(source, package / "lib/python/prismrt" / path.name, copied)

    # 2. OpenUSD (libraries, Python modules, plug-in resources, usdview),
    #    with the scene plugins beside USD's own plug-ins (USD's
    #    plugin/usd/plugInfo.json includes */resources/).
    copy_entries(usd_library_entries(usd_root, [mdl_root, Path(runtime["materialXRoot"])]), package / "usd/lib", copied)
    if (usd_root / "plugin").is_dir():
        copy_tree(usd_root / "plugin", package / "usd/plugin", copied)
    scene = scene_plugins(cache, ".dylib")
    for name, library in scene:
        copy_file(library, package / "usd/plugin/usd" / library.name, copied)
        copy_tree(library.parent / name, package / "usd/plugin/usd" / name, copied)
    copy_file(usd_root / "bin/usdview", package / "usd/bin/usdview", copied)
    # The script's interpreter line names the build's Python; the launchers run
    # it with the package's.
    script = package / "usd/bin/usdview"
    lines = script.read_text(encoding="utf-8").splitlines(keepends=True)
    if lines and lines[0].startswith("#!"):
        lines[0] = "#!/usr/bin/env python3\n"
        script.write_text("".join(lines), encoding="utf-8")

    # 3. MaterialX data, the MDL SDK (MDL_SDK_ROOT layout), DXC.
    copy_tree(Path(runtime["materialXLibraries"]), package / "materialx/libraries", copied)
    for name in MDL_LIBRARIES:
        if not (mdl_root / "lib" / name).is_file():
            raise SystemExit(f"missing {mdl_root / 'lib' / name}")
        copy_file(mdl_root / "lib" / name, package / "mdl/lib" / name, copied)
    copy_file(dxc, package / "dxc/dxc", copied, thin=True)

    # 4. The private Python and the packages usdview needs.
    for entry in python_entries(python_root, [usd_root]):
        copy_entries([entry], package / "python" / entry.parent.name, copied, PYTHON_SKIP_DIRS)
    python_dirs = sorted((package / "python/lib").glob("python3.*"))
    if len(python_dirs) != 1:
        raise SystemExit(f"expected one python3.x library directory in {python_root / 'lib'}")
    python_dir = python_dirs[0].name
    target_site = python_dirs[0] / "site-packages"
    files = distribution_files(venv_python, DISTRIBUTIONS)
    qt_files, qt_skipped = qt_selection(files)
    for plugin in qt_skipped:
        print(f"note: left out {plugin} (links a Qt framework PySide6 Essentials does not install)")
    for source, relative in files:
        parts = Path(relative).parts
        if parts[:1] == ("PySide6",) and relative not in qt_files:
            continue
        if source.is_file() and not SKIP_FILES.search(source.name) and "__pycache__" not in parts \
                and not relative.startswith(".."):
            copy_file(source, target_site / relative, copied)
    # The package is arm64 only: the private Python's universal files (Qt,
    # PySide6, the interpreter) keep their arm64 slice.
    thinned = sum(thin_to_arm64(path) for path in sorted((package / "python").rglob("*"))
                  if path.is_file() and not path.is_symlink() and is_macho(path))
    print(f"thinned {thinned} universal files of the private Python to arm64")

    # 5. Relocation: walk every Mach-O file outside the private Python from
    #    its source, place the libraries the package lacks in lib/ (OIDN's
    #    device modules too, which OIDN loads from its own directory), and
    #    rewrite them all.
    # Installed binaries carry no absolute rpaths: their dependencies are
    # looked up in the directories the binaries link against, as prism_env.sh
    # puts them on DYLD_LIBRARY_PATH (prism-runtime.json's libraryDirs).
    walker = Walker([d for d in runtime.get("libraryDirs", "").split(":") if d] +
                    [str(folder) for folder in scene_plugin_library_folders(scene)])
    python_package = package / "python"
    roots = [source for source, target in copied.items()
             if not target.is_relative_to(python_package) and is_macho(target)]
    for source in roots:
        walker.walk(source, executable=source in (dxc,) or target_is_executable(copied[source]))
    if oidn:
        for module in sorted(oidn.glob("libOpenImageDenoise_device_*.dylib")):
            if not module.is_symlink():
                walker.walk(module)
    if walker.missing:
        details = ", ".join(f"{name} (loaded by {loader})" for name, loader in sorted(walker.missing.items()))
        raise SystemExit(f"unresolved dependencies: {details}")
    linked = [path for path in walker.found if path.name == CONVERTER]
    if linked:
        raise SystemExit(f"{CONVERTER} is linked (by {walker.found[linked[0]]}): it must not be redistributed")
    final = dict(copied)
    for real in walker.found:
        if real in final:
            continue
        target = package / "lib" / install_name(walker, real)
        if target.exists():
            raise SystemExit(f"two libraries named {target.name}: {real} and the package's")
        copy_file(real, target, final, thin=real.name == DXC_LIBRARY)
    tbb = sorted({p.name for p in final.values() if p.name.startswith("libtbb.") and is_macho(p)})
    if len(tbb) != 1:
        raise SystemExit(f"expected one oneTBB library, found {tbb}")
    for real, target in sorted(final.items()):
        if real in walker.rpaths and not target.is_relative_to(python_package):
            relink(target, real, final, walker)
    # The private Python keeps its load commands; its Mach-O files are only
    # stripped and signed again.
    for path in sorted(python_package.rglob("*")):
        if path.is_file() and not path.is_symlink() and is_macho(path):
            path.chmod(path.stat().st_mode | 0o200)
            strip_and_sign(path)
    # The private Python is checked for information only: its load commands are
    # not rewritten (the interpreter's rpath is relative to @executable_path).
    problems = check(package)
    upstream = [p for p in problems if p.startswith("python/")]
    problems = [p for p in problems if not p.startswith("python/")]
    if problems:
        raise SystemExit("package check failed:\n  " + "\n  ".join(problems))
    if upstream:
        print(f"note: {len(upstream)} findings in the private Python (as installed)")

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
        f"  Python {python_dir[len('python'):]}, PySide6 {distribution_version(venv_python, 'PySide6')}"))
    if "{" in versions or "'" in versions:
        raise SystemExit("the README's dependency versions are not plain versions:\n" + versions)
    for name in LAUNCHERS + (package_viewer.LAUNCHERS if viewer else ()):
        text = (TEMPLATES / name).read_text(encoding="utf-8").replace("@PRISM_DEPENDENCY_VERSIONS@", versions)
        if not viewer:
            text = package_viewer.readme_without_viewer(text)
        (package / name).write_text(text, encoding="utf-8")
        (package / name).chmod(0o755 if name.endswith((".sh", ".command")) and name != "env_setup.sh" else 0o644)
    (package / "VERSION.txt").write_text(f"{sha}\nversion {version}\n", encoding="ascii")
    # VERSION.txt names CMakeLists.txt's version, never another value held in `version`.
    sys.path.insert(0, str(ROOT / "tools/ci"))
    import package_version
    if version != package_version.version_at(args.commit):
        raise SystemExit(f"VERSION.txt would name {version!r}, not {package_version.version_at(args.commit)}")
    # prismrt's configuration: paths relative to lib/python/prismrt
    # (prismrt/_dll.py); env_setup.sh sets the same variables first.
    # The version pxr reports, from the build: tools/deps.json's may have a
    # part more (26.11.1 reports 26.11).
    usd_version = re.search(r"^USD_VERSION = (.*)$", (python_build / "_build_config.py").read_text(encoding="utf-8"), re.M)
    if not usd_version:
        raise SystemExit(f"{python_build / '_build_config.py'} names no USD_VERSION")
    usd_version = ast.literal_eval(usd_version.group(1))
    (package / "lib/python/prismrt/_build_config.py").write_text(f'''"""Written by tools/package_macos.py: paths relative to the package
(prismrt/_dll.py). The libraries are found through their rpaths."""
PACKAGED = True
COMPANIONS = {{}}
DLL_DIRECTORIES = ["../.."]
ENVIRONMENT = {{
    "PRISM_MATERIALX_LIBRARY_PATH": "../../../materialx/libraries",
    "PXR_MTLX_STDLIB_SEARCH_PATHS": "../../../materialx/libraries",
    "PRISM_MATERIALX_MDL": "../../../materialx/libraries/mdl",
    "MDL_SDK_ROOT": "../../../mdl",
    "PRISM_DXC_DEFAULT": "../../../dxc/dxc",
}}
PRELOAD = []
USD_DLL_DIRECTORIES = []
USD_VERSION = {usd_version!r}
USD_LIBRARY = "../../../usd/lib/libusd_usd.dylib"
MSVC_RUNTIME_MINIMUM = None
''', encoding="utf-8")

    # 7. Licences where the dependencies ship them.
    folder = LicenseFolder(package / "licenses")
    licenses, absent, take = folder.out, folder.absent, folder.take
    licenses.mkdir(parents=True, exist_ok=True)
    take("PrismRT", ROOT / "LICENSE")
    if (ROOT / "NOTICE").is_file():
        take("PrismRT-NOTICE", ROOT / "NOTICE")
    take("THIRD_PARTY_NOTICES", ROOT / "THIRD_PARTY_NOTICES.md")
    if viewer:
        package_viewer.copy_licenses(viewer, licenses)
    take("StandardShaderBall", ROOT / "resources/shaderball/LICENCE")
    take("OpenUSD", *installed_license(usd_root, "openusd", "LICENSE.txt"))
    take("OpenUSD-NOTICE", *installed_license(usd_root, "openusd", "NOTICE.txt"))
    absent += scene_plugin_licenses(scene, licenses)
    materialx = Path(runtime["materialXRoot"])
    take("MaterialX", *installed_license(materialx, "materialx", "LICENSE"))
    take("MaterialX", *installed_license(materialx, "materialx", "THIRD-PARTY.md"), required=False)
    for name in ("LICENSE.md", "LICENSE_THIRDPARTY.md", "LICENSE_IMAGES.md"):
        take(f"MDL-SDK-{Path(name).stem}", *installed_license(mdl_root, "mdl-sdk", name))
    subdiv = Path(runtime["openSubdivRoot"]) if runtime.get("openSubdivRoot") else None
    take("OpenSubdiv", *installed_license(subdiv, "opensubdiv", "LICENSE.txt"),
         ROOT / "tools/licenses/OpenSubdiv-LICENSE.txt")
    onetbb, embree = onetbb_root(runtime, cache), embree_root(runtime, cache)
    take("oneTBB", *installed_license(onetbb, "onetbb", "LICENSE.txt", *ONETBB_LICENSE_FOLDERS))
    take("oneTBB", *installed_license(onetbb, "onetbb", "third-party-programs.txt", "", "doc"), required=False)
    take("Embree", *installed_license(embree, "embree", "LICENSE.txt", *EMBREE_LICENSE_FOLDERS))
    take("Embree", *installed_license(embree, "embree", "third-party-programs.txt", "", "doc"), required=False)
    if oidn:
        oidn_licenses(folder, oidn.parent)
    for candidates in openvdb_licenses(runtime):
        take("OpenVDB", *candidates)
    take("DXC", ROOT / "tools/licenses/DXC-LICENSE.txt")
    if cache.get("PRISM_METAL_SPIRV_CROSS", "OFF").upper() in ("ON", "1", "TRUE", "YES"):
        take("SPIRV-Cross", ROOT / "tools/licenses/SPIRV-Cross-LICENSE.txt")
    # Compiled into libprism from the git submodules (tinygltf also carries
    # nlohmann/json and stb_image).
    take("tinygltf", ROOT / "external/tinygltf/LICENSE")
    header = ROOT / "external/tinygltf/json.hpp"
    notice = re.search(r"Licensed under the MIT License.*?SOFTWARE\.\n",
                       header.read_text(encoding="utf-8", errors="replace") if header.is_file() else "", re.S)
    if notice:
        (licenses / "nlohmann-json-LICENSE.txt").write_text(notice.group(0), encoding="utf-8", newline="\n")
    else:
        absent.append("nlohmann/json (tinygltf's json.hpp)")
    take("tinyobjloader", ROOT / "external/tinyobj/LICENSE")
    take("NVIDIA-OptiX-samples", ROOT / "tools/licenses/NVIDIA-OptiX-samples-LICENSE.txt")
    take("embree-tinyobj-example", ROOT / "tools/licenses/embree-tinyobj-example-LICENSE.txt")
    # Compiled into prismrt's extension modules.
    take("nanobind", *nanobind_licenses(cache))
    take("Python", *python_license(python_root, python_dir), name="Python-LICENSE.txt")
    python_texts = dependency_bundle(cache)
    if not python_texts:
        python_texts = stage / "python-licences"
        subprocess.run(["bash", str(ROOT / "external/prism-rt-deps/scripts/macos/fetch_python_licences_macos.sh"),
                        str(python_texts)], check=True)
    for text in python_library_licenses(python_texts):
        take("Python", text, name=f"Python-{text.name}")
    # Qt, PySide6 and shiboken6 (LGPL-3.0; their wheels carry no licence
    # files), Qt's third-party code and PyOpenGL (whose wheel has no licence
    # file). Qt on macOS does not use ICU.
    usdview_licenses(licenses, distribution_version(venv_python, "PySide6"),
                     target_site.relative_to(package).as_posix(),
                     "the Qt frameworks in Qt/lib and the plug-ins in Qt/plugins",
                     "The files are the wheels' with changes that leave their code as built: each universal "
                     "binary keeps only its arm64 part (lipo -thin), is stripped of its debug and local symbols "
                     "and is signed again ad hoc; load commands are not rewritten. A replacement library must "
                     "be signed too (an ad hoc signature, codesign -s -, is enough).", None)
    prefix = Path(cache.get("CMAKE_PREFIX_PATH", "").split(";")[0] or "/nonexistent")
    folder.image_libraries(prefix)
    folder.check()
    shutil.rmtree(stage)
    # The checks run the package's own Python, which would write __pycache__ folders naming the
    # staging folder into the package: none from Python run directly, and any the launchers'
    # Python writes are removed before the archive.
    os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
    check_render(package)
    check_scene_plugins(package / "python.sh", package / "prism_render.sh")
    check_file_formats(package / "python.sh", package / "prism_render.sh", ships_file_formats())
    if viewer:
        package_viewer.check_viewer(package, version)
    remove_bytecode(package)
    check_no_local_paths(package, (package, build), "package")

    size = sum(p.stat().st_size for p in package.rglob("*") if p.is_file() and not p.is_symlink())
    print(f"package: {package} ({size / 2**20:.0f} MiB)")
    if not args.skip_archive:
        # The top-level folder is prismrt-<label> on every platform.
        archive = out / f"prismrt-{label}-macos-arm64.tar.gz"
        with tarfile.open(archive, "w:gz", compresslevel=6) as tar:
            tar.add(package, arcname=f"prismrt-{label}")
        print(f"archive: {archive} ({archive.stat().st_size / 2**20:.0f} MiB)")
    return 0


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


def target_is_executable(path: Path) -> bool:
    """Main executables (MH_EXECUTE) resolve @executable_path against themselves."""
    try:
        with open(path, "rb") as f:
            header = f.read(16)
    except OSError:
        return False
    return len(header) == 16 and header[:4] == b"\xcf\xfa\xed\xfe" and int.from_bytes(header[12:16], "little") == 2


def distribution_version(python: Path, name: str) -> str:
    return subprocess.run([str(python), "-I", "-c", f"import importlib.metadata as m; print(m.version({name!r}))"],
                          check=True, capture_output=True, text=True).stdout.strip()


if __name__ == "__main__":
    sys.exit(main())
