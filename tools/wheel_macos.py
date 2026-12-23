"""The macOS part of tools/build_wheel.py: the prismrt wheel(s) for arm64.

Called by build_wheel.py's main() on macOS with its parsed arguments and
the build_wheel module itself (shared helpers: copying, licences, the wheel
writer). The layout follows the Windows wheel:

- ``prismrt/``: the package, its extension modules (``_prism*.so``);
- ``prismrt/bin/``: libprism.dylib, libprism_usd.dylib and every dylib they
  need, found by walking the Mach-O load commands (LC_LOAD_DYLIB and the
  LC_RPATHs of each loader chain) from the extension modules and from what
  the renderer loads at run time (OIDN's device modules, DXC and
  libdxcompiler); system libraries (/usr/lib, /System) stay out;
- ``prismrt/mdl/lib/``: the MDL SDK (libmdl_sdk.so, nv_openimageio.so), in
  the MDL_SDK_ROOT layout the renderer searches;
- ``prismrt/usd/``: the USD build prism_usd links (lib, lib/usd plug-in
  resources, plugin/usd), without the libraries build_wheel.USD_UNUSED lists;
  plugin/usd also holds the pbrt-v4, Mitsuba 3, glTF and OBJ plugins
  (build_wheel.SCENE_PLUGINS);
- ``prismrt/materialx/libraries``, ``prismrt/resources``, ``prismrt/licenses``.

Every bundled Mach-O file is rewritten as delocate does: its install name
becomes ``@rpath/<name>``, each bundled dependency is loaded as
``@rpath/<name>``, its LC_RPATHs are replaced by ``@loader_path``-relative
directories of the wheel that hold its dependencies, its debug and local
symbols are stripped, and it is signed again (ad hoc: arm64 refuses unsigned code, and editing load commands invalidates
the signature). A check then walks the staged files again: every
dependency resolves inside the wheel or to the system, and no load command
or rpath names a path outside it.

Not bundled: Apple's Metal shader converter (libmetalirconverter.dylib).
A build without its headers has the Metal device's SPIRV-Cross path only. A
build with them loads the converter at run time from Apple's install
(/usr/local/lib) or PRISM_METAL_IR_CONVERTER; without it the Metal device
uses its SPIRV-Cross path if the build has one, and is otherwise
unavailable (the CPU device renders).

--split writes prismrt, prismrt-core, prismrt-mdl and prismrt-denoiser as on
Windows, installed side by side in site-packages (the rpaths reach across
the packages). The extension modules link OIDN directly on macOS (Windows
delay-loads it), so prismrt-denoiser is a required companion here.
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

SYSTEM = ("/usr/lib/", "/System/")
# The MDL SDK and the plugin the renderer loads by name (MDL_SDK_ROOT/lib).
MDL_LIBRARIES = ("libmdl_sdk.so", "nv_openimageio.so")
OIDN_LIBRARY = re.compile(r"^libOpenImageDenoise.*\.dylib$")
DXC_LIBRARY = "libdxcompiler.dylib"
CONVERTER = "libmetalirconverter.dylib"
# Of build_wheel.USD_UNUSED, the libraries USD's core needs on macOS (sdf and
# the Python bindings library link them as shared libraries).
USD_NEEDED_HERE = {"usd_boost", "usd_pegtl"}


def run(*command: str) -> str:
    return subprocess.run(command, check=True, capture_output=True, text=True).stdout


def is_macho(path: Path) -> bool:
    try:
        with open(path, "rb") as f:
            magic = f.read(4)
    except OSError:
        return False
    return magic in (b"\xcf\xfa\xed\xfe", b"\xca\xfe\xba\xbe", b"\xbe\xba\xfe\xca")


class LoadCommands:
    """The install name, dependencies, rpaths and minimum macOS version of a
    Mach-O file (otool -l)."""

    def __init__(self, path: Path):
        self.id: str | None = None
        self.dependencies: list[str] = []
        self.rpaths: list[str] = []
        self.minos: tuple[int, ...] | None = None
        command = None
        for line in run("otool", "-l", str(path)).splitlines():
            line = line.strip()
            if line.startswith("cmd "):
                command = line.split()[1]
            elif line.startswith(("name ", "path ")) and command:
                value = line.split(None, 1)[1].rsplit(" (offset", 1)[0]
                if command == "LC_ID_DYLIB":
                    self.id = value
                elif command in ("LC_LOAD_DYLIB", "LC_LOAD_WEAK_DYLIB", "LC_REEXPORT_DYLIB",
                                 "LC_LOAD_UPWARD_DYLIB"):
                    if value not in self.dependencies:
                        self.dependencies.append(value)
                elif command == "LC_RPATH":
                    self.rpaths.append(value)
            elif (line.startswith("minos ") and command == "LC_BUILD_VERSION") or \
                    (line.startswith("version ") and command == "LC_VERSION_MIN_MACOSX"):
                minos = macos_version(line.split()[1])
                self.minos = max(self.minos or minos, minos)


def macos_version(text: str) -> tuple[int, ...]:
    return tuple(int(part) for part in text.split("."))


def deployment_target(build: Path, build_wheel) -> tuple[int, ...]:
    """The build's CMAKE_OSX_DEPLOYMENT_TARGET: the oldest macOS the wheel's
    platform tag names, which no bundled file may exceed."""
    target = build_wheel.cmake_cache(build).get("CMAKE_OSX_DEPLOYMENT_TARGET", "")
    if not target:
        raise SystemExit(f"{build} sets no CMAKE_OSX_DEPLOYMENT_TARGET")
    return macos_version(target)


def platform_tag(target: tuple[int, ...]) -> str:
    return f"macosx_{target[0]}_{target[1] if len(target) > 1 else 0}_arm64"


def expand(value: str, loader: Path, executable: Path | None) -> str:
    value = value.replace("@loader_path", str(loader.parent))
    return value.replace("@executable_path", str((executable or loader).parent))


class Walker:
    """The non-system Mach-O files reachable from the roots, by real path,
    with the rpaths each one's dependencies resolve against (its own, then
    its loaders', as dyld searches them). ``search``: directories tried
    after them for ``@rpath`` names, as DYLD_LIBRARY_PATH would be (installed
    binaries carry no absolute rpaths)."""

    def __init__(self, search: list[str] | None = None):
        self.search = list(search or [])
        self.found: dict[Path, Path] = {}      # real path -> the loader that first reached it
        self.rpaths: dict[Path, list[str]] = {}
        self.executable: dict[Path, Path | None] = {}
        self.missing: dict[str, Path] = {}     # dependency -> loader
        self.commands: dict[Path, LoadCommands] = {}

    def load(self, path: Path) -> LoadCommands:
        real = path.resolve()
        if real not in self.commands:
            self.commands[real] = LoadCommands(real)
        return self.commands[real]

    def resolve(self, name: str, loader: Path, rpaths: list[str], executable: Path | None) -> Path | None:
        if name.startswith("@rpath/"):
            rest = name[len("@rpath/"):]
            for rpath in rpaths + self.search:
                candidate = Path(rpath) / rest
                if candidate.exists():
                    return candidate.resolve()
            # A library loaded at run time by another (OIDN's device modules)
            # may name one without an rpath of its own: dyld then uses the
            # image already loaded under that install name.
            for real in self.found:
                commands = self.commands.get(real)
                if commands and commands.id and Path(commands.id).name == rest:
                    return real
            return None
        candidate = Path(expand(name, loader, executable))
        return candidate.resolve() if candidate.exists() else None

    def walk(self, root: Path, executable: bool = False) -> None:
        root = root.resolve()
        self.found.setdefault(root, root)
        stack = [(root, [], root if executable else None)]
        while stack:
            path, inherited, program = stack.pop()
            if path in self.rpaths:
                continue
            commands = self.load(path)
            rpaths = [expand(r, path, program) for r in commands.rpaths] + inherited
            self.rpaths[path] = rpaths
            self.executable[path] = program
            for dependency in commands.dependencies:
                if dependency.startswith(SYSTEM):
                    continue
                target = self.resolve(dependency, path, rpaths, program)
                if target is None:
                    self.missing.setdefault(dependency, path)
                    continue
                self.found.setdefault(target, path)
                if target not in self.rpaths:
                    stack.append((target, rpaths, program))

    def dependencies(self, real: Path) -> list[tuple[str, Path]]:
        """(load command name, real path) of each non-system dependency."""
        result = []
        for dependency in self.load(real).dependencies:
            if dependency.startswith(SYSTEM):
                continue
            target = self.resolve(dependency, real, self.rpaths[real], self.executable[real])
            if target is None:
                raise SystemExit(f"{real}: unresolved {dependency}")
            result.append((dependency, target))
        return result


def install_name(walker: Walker, real: Path) -> str:
    """The file name a bundled library is placed and loaded under: its own
    install name's (a dependency may name a symlink such as libtbb.12.dylib)."""
    commands = walker.load(real)
    return Path(commands.id).name if commands.id else real.name


def strip_and_sign(file: Path) -> None:
    """Removes a staged Mach-O file's debug and local symbols (the debug map
    names the build's directories; exported symbols stay) and signs it again
    ad hoc, since stripping invalidates the signature."""
    for command in (("strip", "-x"), ("codesign", "--force", "--sign", "-")):
        result = subprocess.run([*command, str(file)], capture_output=True, text=True)
        if result.returncode != 0:
            raise SystemExit(f"{' '.join(command)} {file}: {result.stderr.strip()}")


def relink(file: Path, source: Path, final: dict[Path, Path], walker: Walker) -> None:
    """Rewrites one staged Mach-O file (`source`: where it came from; `final`:
    each bundled source's staged path) to load its bundled dependencies
    through @loader_path rpaths, then strips its symbols and signs it again."""
    commands = walker.load(source)
    arguments: list[str] = []
    if commands.id:
        arguments += ["-id", f"@rpath/{install_name(walker, source)}"]
    directories: list[Path] = []
    for dependency, target in walker.dependencies(source):
        if target not in final:
            raise SystemExit(f"{source}: {dependency} is not bundled")
        if dependency != f"@rpath/{final[target].name}":
            arguments += ["-change", dependency, f"@rpath/{final[target].name}"]
        if final[target].parent not in directories:
            directories.append(final[target].parent)
    wanted = []
    for directory in directories:
        relative = os.path.relpath(directory, file.parent)
        wanted.append("@loader_path" if relative == "." else f"@loader_path/{relative}")
    for rpath in dict.fromkeys(commands.rpaths):
        if rpath not in wanted:
            arguments += ["-delete_rpath", rpath]
    for rpath in wanted:
        if rpath not in commands.rpaths:
            arguments += ["-add_rpath", rpath]
    file.chmod(0o755)
    if arguments:
        result = subprocess.run(["install_name_tool", *arguments, str(file)], capture_output=True, text=True)
        if result.returncode != 0:
            raise SystemExit(f"install_name_tool {' '.join(arguments)} {file}: {result.stderr.strip()}")
    strip_and_sign(file)


def check(root: Path, target: tuple[int, ...] | None = None) -> list[str]:
    """Delocate-style check of a staged tree (one site-packages root): every
    Mach-O file's dependencies resolve inside `root` or to the system, its
    rpaths stay inside `root`, it holds arm64 code, its signature is valid
    and, given `target`, it loads on that macOS version."""
    problems = []
    root = root.resolve()
    for path in sorted(root.rglob("*")):
        if path.is_symlink() or not path.is_file() or not is_macho(path):
            continue
        name = path.relative_to(root)
        commands = LoadCommands(path)
        if "arm64" not in run("lipo", "-archs", str(path)).split():
            problems.append(f"{name}: no arm64 code")
        if target and commands.minos and commands.minos > target:
            problems.append(f"{name}: needs macOS {'.'.join(map(str, commands.minos))}, "
                            f"newer than the deployment target {'.'.join(map(str, target))}")
        rpaths = []
        for rpath in commands.rpaths:
            if not rpath.startswith("@loader_path"):
                problems.append(f"{name}: rpath {rpath}")
                continue
            directory = Path(expand(rpath, path, None)).resolve()
            if not directory.is_relative_to(root):
                problems.append(f"{name}: rpath {rpath} leaves the wheel")
            rpaths.append(directory)
        for dependency in commands.dependencies:
            if dependency.startswith(SYSTEM):
                continue
            if not dependency.startswith(("@rpath/", "@loader_path/")):
                problems.append(f"{name}: loads {dependency}")
                continue
            rest = dependency.split("/", 1)[1]
            candidates = [d / rest for d in rpaths] if dependency.startswith("@rpath/") \
                else [Path(expand(dependency, path, None))]
            if not any(c.exists() and c.resolve().is_relative_to(root) for c in candidates):
                problems.append(f"{name}: {dependency} not found in the wheel")
        # The arm64 slice: universal files from other packages (PySide6) may
        # leave their x86_64 slice unsigned.
        verify = subprocess.run(["codesign", "--verify", "--arch", "arm64", str(path)], capture_output=True, text=True)
        if verify.returncode != 0:
            problems.append(f"{name}: signature: {verify.stderr.strip()}")
    return problems


def packaged_config(usd: bool, usd_version, split: bool, version: str, build_wheel) -> str:
    core, mdl, denoiser = (f"@{build_wheel.SPLIT_CORE[0]}/", f"@{build_wheel.SPLIT_MDL[0]}/",
                           f"@{build_wheel.SPLIT_DENOISER[0]}/") if split else ("", "", "")
    environment = {
        "PRISM_MATERIALX_LIBRARY_PATH": core + "materialx/libraries",
        # OpenUSD's MaterialX plugin (usdMtlx) otherwise looks in the build machine's MaterialX.
        "PXR_MTLX_STDLIB_SEARCH_PATHS": core + "materialx/libraries",
        "PRISM_MATERIALX_MDL": core + "materialx/libraries/mdl",
        "MDL_SDK_ROOT": mdl + "mdl",
        "PRISM_DXC_DEFAULT": core + "bin/dxc",
    }
    companions = {}
    if split:
        # import name: (pip requirement, required).
        companions = {build_wheel.SPLIT_CORE[0]: (build_wheel.SPLIT_CORE[1], True),
                      build_wheel.SPLIT_MDL[0]: (build_wheel.SPLIT_MDL[1], True),
                      build_wheel.SPLIT_DENOISER[0]: (build_wheel.SPLIT_DENOISER[1], True)}
    lines = "".join(f"    {name!r}: {value!r},\n" for name, value in environment.items())
    return f'''"""Written by tools/build_wheel.py for the wheel: paths relative to the
package (prismrt/_dll.py). On macOS the libraries are found through their
rpaths; the directories are informational."""
PACKAGED = True
VERSION = {version!r}
COMPANIONS = {companions!r}
DLL_DIRECTORIES = {["bin"]!r}
ENVIRONMENT = {{
{lines}}}
PRELOAD = []
USD_DLL_DIRECTORIES = []
USD_VERSION = {tuple(usd_version) if usd else ()!r}
USD_LIBRARY = {core + "usd/lib/libusd_usd.dylib" if usd else ""!r}
MSVC_RUNTIME_MINIMUM = None
'''


def macos_metadata(text: str) -> str:
    """build_wheel.metadata() with the macOS classifier."""
    return text.replace("Classifier: Operating System :: Microsoft :: Windows\n",
                        "Classifier: Operating System :: MacOS\n")


def split_package(relative: Path, build_wheel) -> str:
    """The split distribution a file of the single wheel's prismrt/ goes to."""
    parts = relative.parts
    if parts[0] == "bin":
        if parts[1] in ("libprism.dylib", "libprism_usd.dylib"):
            return "prismrt"
        if OIDN_LIBRARY.match(parts[1]):
            return build_wheel.SPLIT_DENOISER[0]
        return build_wheel.SPLIT_CORE[0]
    if parts[0] == "mdl":
        return build_wheel.SPLIT_MDL[0]
    if parts[0] in ("usd", "materialx"):
        return build_wheel.SPLIT_CORE[0]
    return "prismrt"


def main(args, build_wheel) -> int:
    import json
    for tool in ("otool", "install_name_tool", "strip", "codesign", "lipo"):
        if not shutil.which(tool):
            raise SystemExit(f"{tool} not found: install the Xcode command line tools")
    build = args.build_dir.resolve()
    out = (args.out or build / "python_wheel/dist").resolve()
    stage = build / "python_wheel/stage"
    package_build = build / "python/prismrt"
    runtime = json.loads((build / "prism-runtime.json").read_text(encoding="utf-8"))
    cache = build_wheel.cmake_cache(build)
    config = build_wheel.load_build_config(package_build / "_build_config.py")
    version = build_wheel.read_version()
    with_usd = not args.no_usd
    extensions = sorted(package_build.glob("_prism*.so"))
    if not extensions:
        raise SystemExit(f"no extension modules in {package_build}: build the prismrt_python target")
    build_wheel.check_stable_abi(extensions)
    if not with_usd:
        extensions = [e for e in extensions if not e.name.startswith("_prism_usd")]
    for directory in (stage, build / "python_wheel/stage_split"):
        if directory.exists():
            shutil.rmtree(directory)
    package = stage / "prismrt"

    # 1. The package's Python files and stubs (the extensions are placed
    #    with the libraries).
    for path in sorted(package_build.iterdir()):
        if path.name in ("_build_config.py", "__pycache__") or not path.is_file() or path.suffix == ".so":
            continue
        if not with_usd and path.name.startswith(("_prism_usd", "usd.py")):
            continue
        build_wheel.copy(path, package / path.name)

    # 2. The Mach-O files: the extensions and what is loaded by name at run time.
    usd_root = Path(runtime["usdRoot"])
    usd_lib = (usd_root / "lib").resolve()
    plugins = (usd_root / "plugin/usd").resolve()
    mdl_lib = (Path(runtime["mdlSdkRoot"]) / "lib").resolve()
    walker = Walker()
    for extension in extensions:
        walker.walk(extension)
    for name in MDL_LIBRARIES:
        if not (mdl_lib / name).is_file():
            raise SystemExit(f"missing {mdl_lib / name}")
        walker.walk(mdl_lib / name)
    oidn = Path(runtime["oidnRuntime"]).resolve() if runtime.get("oidnRuntime") else None
    if oidn:
        # OIDN loads its device modules from its own directory.
        for module in sorted(oidn.glob("libOpenImageDenoise_device_*.dylib")):
            if not module.is_symlink():
                walker.walk(module)
    dxc = Path(cache.get("PRISM_DXC_EXECUTABLE", ""))
    dxc = dxc.resolve() if dxc.is_file() else None
    if dxc:
        walker.walk(dxc, executable=True)
    unused = {name.lower() for name in build_wheel.USD_UNUSED} - {name.lower() for name in USD_NEEDED_HERE}
    if with_usd:
        # USD loads plug-in libraries (file formats, schemas) by name; of
        # plugin/usd only build_wheel.USD_PLUGINS.
        for library in sorted(usd_lib.glob("libusd_*.dylib")):
            if library.stem[len("lib"):].lower() not in unused and not library.is_symlink():
                walker.walk(library)
        for name in build_wheel.USD_PLUGINS:
            if (plugins / f"{name}.dylib").is_file():
                walker.walk(plugins / f"{name}.dylib")
    # The scene plugins: without an rpath to USD, they resolve against the USD
    # libraries walked above.
    scene = build_wheel.scene_plugins(cache, ".dylib") if with_usd else []
    scene_dirs = {library.parent for _, library in scene}
    walker.search += [str(folder) for folder in build_wheel.scene_plugin_library_folders(scene)]
    for _, library in scene:
        walker.walk(library)
    linked = [path for path in walker.found if path.name == CONVERTER]
    if linked:
        raise SystemExit(f"{CONVERTER} is linked (by {walker.found[linked[0]]}): it must not be redistributed")
    if walker.missing:
        details = ", ".join(f"{name} (loaded by {loader})" for name, loader in sorted(walker.missing.items()))
        raise SystemExit(f"unresolved dependencies: {details}")
    reached = sorted(f"{real.name} (loaded by {walker.found[real]})" for real in walker.found
                     if real.parent == usd_lib and real.stem[len("lib"):].lower() in unused)
    if reached:
        raise SystemExit("libraries left out as unused are needed: " + ", ".join(reached))

    # 3. Placement (relative to prismrt/): the extensions in the package,
    #    the MDL SDK in mdl/lib, USD's libraries in usd/lib and its plug-ins
    #    in usd/plugin/usd, everything else in bin.
    placed: dict[Path, Path] = {}
    for real in walker.found:
        if real.suffix == ".so" and real.name.startswith("_prism"):
            relative = Path(real.name)
        elif real.parent == mdl_lib:
            relative = Path("mdl/lib") / real.name
        elif real.parent == plugins or real.parent in scene_dirs:
            relative = Path("usd/plugin/usd") / real.name
        elif real.parent == usd_lib:
            relative = Path("usd/lib") / install_name(walker, real)
        elif real == dxc:
            relative = Path("bin/dxc")
        else:
            relative = Path("bin") / install_name(walker, real)
        clash = next((other for other, r in placed.items() if r == relative), None)
        if clash:
            raise SystemExit(f"two libraries placed as {relative}: {clash} and {real}")
        placed[real] = relative
    tbb = [r.name for r in placed.values() if r.name.startswith("libtbb.")]
    if len(tbb) != 1:
        raise SystemExit(f"expected one oneTBB library, found {tbb}")

    # 4. USD's plug-in resources and plug-ins, beside its libraries (USD
    #    finds lib/usd and plugin/usd relative to libusd_plug.dylib).
    if with_usd:
        build_wheel.copy_tree(usd_lib / "usd", package / "usd/lib/usd",
                              skip_dirs=build_wheel.USD_UNUSED_RESOURCES)
        if (plugins / "plugInfo.json").is_file():
            build_wheel.copy(plugins / "plugInfo.json", package / "usd/plugin/usd/plugInfo.json")
        for name in build_wheel.USD_PLUGINS:
            if (plugins / name).is_dir():
                build_wheel.copy_tree(plugins / name, package / "usd/plugin/usd" / name)
        build_wheel.copy_scene_plugin_resources(scene, package / "usd/plugin/usd")

    # 5. Data.
    build_wheel.copy_tree(Path(runtime["materialXLibraries"]), package / "materialx/libraries")
    build_wheel.copy_resources(package, with_usd)

    # 6. The packaged configuration.
    (package / "_build_config.py").write_text(
        packaged_config(with_usd, config.get("USD_VERSION", ()), args.split, version, build_wheel), encoding="utf-8")

    # 7. Licences: the shared list, with the oneTBB and Embree installs the
    #    CMake cache names (the runtime manifest names them on Windows only).
    prefix = Path(cache.get("CMAKE_PREFIX_PATH", "").split(";")[0] or ".")
    absent = build_wheel.licenses(stage, runtime, cache, prefix / "bin", with_usd)
    for component, directory, names in (
            ("oneTBB", cache.get("TBB_DIR"), ("LICENSE.txt", "share/doc/TBB/LICENSE.txt",
                                               "share/licenses/onetbb/LICENSE.txt")),
            ("Embree", cache.get("embree_DIR"), ("doc/LICENSE.txt", "LICENSE.txt",
                                                 "share/doc/embree4/LICENSE.txt",
                                                 "share/licenses/embree/LICENSE.txt"))):
        if component not in absent or not directory:
            continue
        root = Path(directory)
        while root != root.parent and not (root / "lib").is_dir():
            root = root.parent
        found = next((root / name for name in names if (root / name).is_file()), None)
        if found:
            build_wheel.copy(found, package / "licenses" / f"{component}-{found.name}")
            absent.remove(component)

    # 8. The final layout (one site-packages tree), the Mach-O files copied
    #    into it and relinked, checked, and the wheel(s).
    names = ["prismrt"]
    if args.split:
        names += [entry[0] for entry in (build_wheel.SPLIT_CORE, build_wheel.SPLIT_MDL, build_wheel.SPLIT_DENOISER)]
        site = build / "python_wheel/stage_split"
        locate = lambda relative: split_package(relative, build_wheel)  # noqa: E731
        for path in sorted(package.rglob("*")):
            if path.is_file():
                relative = path.relative_to(package)
                targets = names if relative.parts[0] == "licenses" else [locate(relative)]
                for target in targets:
                    build_wheel.copy(path, site / target / relative)
        for entry in (build_wheel.SPLIT_CORE, build_wheel.SPLIT_MDL, build_wheel.SPLIT_DENOISER):
            (site / entry[0] / "__init__.py").write_text(
                f'"""{entry[2]}.\n\nPart of the prismrt package, which finds these files (prismrt/_dll.py);\n'
                'not meant to be imported directly."""\n\n'
                f'__version__ = "{version}"\n', encoding="utf-8")
    else:
        site = stage
        locate = lambda relative: "prismrt"  # noqa: E731
    final = {real: site / locate(relative) / relative for real, relative in placed.items()}
    for real, file in final.items():
        file.parent.mkdir(parents=True, exist_ok=True)
        if real == dxc or real.name == DXC_LIBRARY:
            # Universal in the Vulkan SDK: the wheel is arm64 only.
            subprocess.run(["lipo", str(real), "-thin", "arm64", "-output", str(file)], check=True)
        else:
            shutil.copy2(real, file)
    for real, file in sorted(final.items()):
        relink(file, real, final, walker)
    target = deployment_target(build, build_wheel)
    problems = check(site, target)
    if problems:
        raise SystemExit("bundle check failed:\n  " + "\n  ".join(problems))

    platform = platform_tag(target)
    epoch = build_wheel.source_date_epoch()
    wheels = []
    if args.split:
        pin = f"=={version}"
        for name in names:
            root = build / "python_wheel/stage_split_wheels" / name
            if root.exists():
                shutil.rmtree(root)
            shutil.copytree(site / name, root / name, symlinks=True)
            if name == "prismrt":
                text = build_wheel.metadata(version, requires=(
                    "numpy>=1.24", build_wheel.SPLIT_CORE[1] + pin, build_wheel.SPLIT_MDL[1] + pin,
                    build_wheel.SPLIT_DENOISER[1] + pin))
            else:
                entry = next(e for e in (build_wheel.SPLIT_CORE, build_wheel.SPLIT_MDL, build_wheel.SPLIT_DENOISER)
                             if e[0] == name)
                text = build_wheel.metadata(version, entry[1], entry[2], requires=())
            wheels.append((build_wheel.write_wheel(root, out, version, build_wheel.wheel_tag(name, platform), epoch,
                                                   name, macos_metadata(text)), root))
    else:
        text = macos_metadata(build_wheel.metadata(version))
        wheels.append((build_wheel.write_wheel(stage, out, version, build_wheel.wheel_tag("prismrt", platform), epoch,
                                               metadata_text=text), stage))
    if args.split:
        build_wheel.check_split_sizes([wheel for wheel, _ in wheels])
    for wheel, root in wheels:
        size = wheel.stat().st_size
        unpacked = sum(p.stat().st_size for p in root.rglob("*") if p.is_file())
        print(f"wheel: {wheel}")
        print(f"size: {size / 2**20:.1f} MiB (unpacked {unpacked / 2**20:.1f} MiB)")
    print("libraries: " + ", ".join(sorted(r.as_posix() for r in placed.values())))
    if absent:
        print("licences not found: " + ", ".join(absent), file=sys.stderr)
        return 1
    return 0
