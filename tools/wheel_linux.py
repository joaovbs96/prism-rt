"""The Linux part of tools/build_wheel.py: the prismrt wheel(s) for x86_64.

Called by build_wheel.py's main() on Linux with its parsed arguments and the
build_wheel module itself (shared helpers: copying, licences, the wheel
writer). The layout follows the Windows and macOS wheels:

- ``prismrt/``: the package, its extension modules (``_prism*.so``);
- ``prismrt/bin/``: libprism.so, libprism_usd.so and every shared library
  they need, found by walking the ELF dynamic sections (DT_NEEDED, resolved
  as the dynamic loader does: DT_RPATH of the loader chain, LD_LIBRARY_PATH,
  DT_RUNPATH, the ld.so cache, the default directories) from the extension
  modules and from what the renderer loads at run time (OIDN's device
  modules, DXC and libdxcompiler); the libraries every Linux system provides
  (SYSTEM) stay out; ``vk_oidn/`` (the Vulkan denoiser's weights) and, when
  the build has it, prism_shaders.pack (the compiled Vulkan shaders) beside
  libprism.so, where the renderer looks for them;
- ``prismrt/mdl/lib/``: the MDL SDK (libmdl_sdk.so, nv_openimageio.so), in
  the MDL_SDK_ROOT layout the renderer searches;
- ``prismrt/usd/``: the USD build prism_usd links (lib, lib/usd plug-in
  resources, plugin/usd), without the libraries build_wheel.USD_UNUSED lists;
  plugin/usd also holds the pbrt-v4, Mitsuba 3, glTF and OBJ plugins
  (build_wheel.SCENE_PLUGINS);
- ``prismrt/materialx/libraries``, ``prismrt/resources``, ``prismrt/licenses``.

Every bundled ELF file is rewritten with patchelf: each bundled dependency is
named by the file name it is placed under, and its DT_RUNPATH becomes the
``$ORIGIN``-relative directories of the wheel that hold its dependencies
(DT_RUNPATH applies to a file's own dependencies only, so every file gets
its own). The dependencies in bin have names of their own
(``libpng16-prism.so.16``, private_name): the wheel never binds to another
copy already loaded in the process, nor lends its own to one. A check then
walks the staged files again: every dependency resolves inside the wheel or
is a SYSTEM library, and no run path names a directory outside it.

Not bundled, by design: the C and C++ runtimes and the Vulkan loader
(SYSTEM: the renderer loads libvulkan.so.1 at run time and falls back to the
CPU without it), and libpython, which USD's libraries link: it is the
interpreter's own, so the wheel needs a Python built with a shared libpython
(--enable-shared), as distribution Pythons and venvs made from them are.

The tag is linux_x86_64, not manylinux: the libraries need the glibc and
libstdc++ of the build machine (manylinux policies cap their symbol
versions), and libpython is linked. ``auditwheel show`` reports the symbol
versions.

--split writes prismrt, prismrt-core, prismrt-mdl and prismrt-denoiser as on
Windows, installed side by side in site-packages (the run paths reach across
the packages). The prism libraries link OIDN directly on Linux (Windows
delay-loads it), so prismrt-denoiser is a required companion here, as on
macOS.
"""

from __future__ import annotations

import collections
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

TAG_PLATFORM = "linux_x86_64"
# The libraries every glibc system has (the C runtime, the C++ runtime of
# the system compiler) and the Vulkan loader, which comes with the GPU
# driver; libpython is the interpreter's.
SYSTEM = re.compile(
    r"^(libc|libm|libdl|librt|libpthread|libutil|libresolv|libanl|libmvec)\.so\.\d+$"
    r"|^ld-linux-x86-64\.so\.2$|^libstdc\+\+\.so\.6$|^libgcc_s\.so\.1$|^libvulkan\.so\.1$"
    r"|^libpython3\.\d+\.so(\.\d+)*$")
# The MDL SDK and the plugin the renderer loads by name (MDL_SDK_ROOT/lib).
MDL_LIBRARIES = ("libmdl_sdk.so", "nv_openimageio.so")
OIDN_LIBRARY = re.compile(r"^libOpenImageDenoise.*\.so(\.\d+)*$")
DEFAULT_DIRECTORIES = ("/lib64", "/usr/lib64", "/lib", "/usr/lib")
# In bin, the libraries that keep their names: PrismRT's own.
OWN_LIBRARY = re.compile(r"^libprism(_usd)?\.so$")
# Of build_wheel.USD_UNUSED, the libraries others link as shared libraries on
# Linux: sdf and the Python bindings library (boost, pegtl), usdImaging (usdHydra).
USD_NEEDED_HERE = {"usd_boost", "usd_pegtl", "usd_usdHydra"}


def run(*command: str) -> str:
    return subprocess.run(command, check=True, capture_output=True, text=True).stdout


def is_elf(path: Path) -> bool:
    try:
        with open(path, "rb") as f:
            return f.read(4) == b"\x7fELF"
    except OSError:
        return False


class Dynamic:
    """The DT_NEEDED, DT_RPATH, DT_RUNPATH and DT_SONAME entries of an ELF file."""

    def __init__(self, path: Path):
        self.needed: list[str] = []
        self.rpath: list[str] = []
        self.runpath: list[str] = []
        self.soname: str | None = None
        for line in run("readelf", "-d", "-W", str(path)).splitlines():
            match = re.search(r"\((NEEDED|RPATH|RUNPATH|SONAME)\)\s+[^\[]*\[(.*)\]", line)
            if not match:
                continue
            kind, value = match.groups()
            if kind == "NEEDED":
                self.needed.append(value)
            elif kind == "SONAME":
                self.soname = value
            elif kind == "RPATH":
                self.rpath = [p for p in value.split(":") if p]
            else:
                self.runpath = [p for p in value.split(":") if p]


def expand(value: str, origin: Path) -> str:
    return value.replace("${ORIGIN}", str(origin)).replace("$ORIGIN", str(origin))


def ld_cache() -> dict[str, Path]:
    """The x86-64 entries of the ld.so cache (ldconfig -p), by name."""
    entries: dict[str, Path] = {}
    try:
        output = run("ldconfig", "-p")
    except (OSError, subprocess.CalledProcessError):
        return entries
    for line in output.splitlines():
        match = re.match(r"\s*(\S+)\s+\(([^)]*)\)\s+=>\s+(\S+)", line)
        if match and "x86-64" in match.group(2):
            entries.setdefault(match.group(1), Path(match.group(3)))
    return entries


class Walker:
    """The non-SYSTEM ELF files reachable from the roots, by real path."""

    def __init__(self):
        self.found: dict[Path, Path] = {}      # real path -> the loader that first reached it
        self.names: dict[Path, set[str]] = {}  # real path -> the names it is needed under
        self.inherited: dict[Path, list[str]] = {}
        self.missing: dict[str, Path] = {}     # dependency -> loader
        self.dynamic: dict[Path, Dynamic] = {}
        self.library_path = [p for p in os.environ.get("LD_LIBRARY_PATH", "").split(":") if p]
        self.cache = ld_cache()

    def load(self, path: Path) -> Dynamic:
        real = path.resolve()
        if real not in self.dynamic:
            self.dynamic[real] = Dynamic(real)
        return self.dynamic[real]

    def resolve(self, name: str, real: Path, inherited: list[str]) -> Path | None:
        """The file the dynamic loader picks for DT_NEEDED `name` of `real`."""
        if "/" in name:
            candidate = Path(name)
            return candidate.resolve() if candidate.exists() else None
        # The loader reuses a library already loaded under that name (the
        # walk follows the load order: the extension modules first), whatever
        # this file's own search path would find: Embree's $ORIGIN does not
        # hold oneTBB, which libprism.so has loaded by then.
        for other, names in self.names.items():
            if name in names:
                return other
        dynamic = self.load(real)
        directories = []
        if not dynamic.runpath:
            directories += [expand(p, real.parent) for p in dynamic.rpath] + inherited
        directories += self.library_path
        directories += [expand(p, real.parent) for p in dynamic.runpath]
        for directory in directories:
            candidate = Path(directory) / name
            if candidate.exists():
                return candidate.resolve()
        if name in self.cache and self.cache[name].exists():
            return self.cache[name].resolve()
        for directory in DEFAULT_DIRECTORIES:
            candidate = Path(directory) / name
            if candidate.exists():
                return candidate.resolve()
        return None

    def walk(self, root: Path) -> None:
        root = root.resolve()
        self.found.setdefault(root, root)
        self.names.setdefault(root, set())
        # Breadth first, as the dynamic loader maps the dependencies: a library's
        # DT_NEEDED entries are all loaded before their own, so Embree's oneTBB
        # (not in Embree's $ORIGIN) is the one libprism.so's run path found,
        # also when an extension module names Embree but not oneTBB
        # (linked --as-needed).
        queue = collections.deque([(root, [])])
        while queue:
            path, inherited = queue.popleft()
            if path in self.inherited:
                continue
            dynamic = self.load(path)
            # DT_RPATH (without DT_RUNPATH) also applies to what a library's
            # dependencies need.
            chain = ([expand(p, path.parent) for p in dynamic.rpath] + inherited) if not dynamic.runpath else []
            self.inherited[path] = inherited
            for name in dynamic.needed:
                if SYSTEM.match(name):
                    continue
                target = self.resolve(name, path, inherited)
                if target is None:
                    self.missing.setdefault(name, path)
                    continue
                self.found.setdefault(target, path)
                self.names.setdefault(target, set()).add(name)
                if target not in self.inherited:
                    queue.append((target, chain))

    def dependencies(self, real: Path) -> list[tuple[str, Path]]:
        """(DT_NEEDED name, real path) of each non-SYSTEM dependency."""
        result = []
        for name in self.load(real).needed:
            if SYSTEM.match(name):
                continue
            target = self.resolve(name, real, self.inherited[real])
            if target is None:
                raise SystemExit(f"{real}: unresolved {name}")
            result.append((name, target))
        return result


def file_name(walker: Walker, real: Path) -> str:
    """The name a bundled library is placed under: the one it is needed
    under (its soname), else its own."""
    names = walker.names.get(real) or set()
    if len(names) > 1:
        raise SystemExit(f"{real} is needed under several names: {sorted(names)}")
    return next(iter(names)) if names else real.name


def private_name(name: str) -> str:
    """The name of a bundled library no other software uses:
    lib<name>-prism.so.<version> for lib<name>.so.<version>. The dynamic loader
    reuses a library already loaded under the same name. Under its usual name,
    a library that needs a function of the bundled copy would bind to an older
    copy without it (a system libpng loaded by Qt or Tk, another package's
    oneTBB) and fail to load, and a later module of the process would bind to
    the bundled copy instead of its own."""
    stem, suffix, version = name.partition(".so")
    if not suffix or not (version == "" or version.startswith(".")):
        raise ValueError(f"{name}: not a shared library name")
    return f"{stem}-prism{suffix}{version}"


def usual_names(folder: Path) -> list[str]:
    """The third-party shared libraries of a bin folder that kept their usual
    names (private_name): all but PrismRT's own, and DXC's and OIDN's, which
    are loaded by name."""
    return [f"{file.name}: bundled under its usual name" for file in sorted(folder.glob("*.so*"))
            if is_elf(file) and "-prism.so" not in file.name and not OWN_LIBRARY.match(file.name)
            and file.name != "libdxcompiler.so" and not file.name.startswith("libOpenImageDenoise_device_")]


def dxc_library(dxc: Path, walker: Walker) -> Path | None:
    """The libdxcompiler.so DXC loads at run time (dlopen by that name, not a
    DT_NEEDED entry): searched as the dynamic loader does for the executable."""
    dynamic = walker.load(dxc)
    directories = [expand(p, dxc.parent) for p in (dynamic.runpath or dynamic.rpath)] + walker.library_path
    for directory in directories:
        candidate = Path(directory) / "libdxcompiler.so"
        if candidate.exists():
            return candidate.resolve()
    cached = walker.cache.get("libdxcompiler.so")
    if cached and cached.exists():
        return cached.resolve()
    for directory in DEFAULT_DIRECTORIES:
        candidate = Path(directory) / "libdxcompiler.so"
        if candidate.exists():
            return candidate.resolve()
    return None


def strip_symbols(file: Path) -> None:
    """Removes an ELF file's debug information and the symbol table the dynamic
    loader does not use (the dynamic symbols stay)."""
    run("strip", "--strip-unneeded", str(file))


def relink(file: Path, source: Path, final: dict[Path, Path], walker: Walker, patchelf: str,
           loaded: tuple[Path, ...] = ()) -> None:
    """Rewrites one staged ELF file (`source`: where it came from; `final`:
    each bundled source's staged path): bundled dependencies named by their
    staged file names, a library placed under another name than its dependents
    use (private_name) with that name as its soname, the run path the
    $ORIGIN-relative directories that hold the dependencies and the bundled
    files in `loaded` (sources the file loads by name at run time, such as
    DXC's libdxcompiler.so)."""
    directories: list[Path] = [final[real].parent for real in loaded]
    arguments: list[str] = []
    names = walker.names.get(source)
    if names and file.name not in names:
        arguments += ["--set-soname", file.name]
    for name, target in walker.dependencies(source):
        if target not in final:
            raise SystemExit(f"{source}: {name} is not bundled")
        if name != final[target].name:
            arguments += ["--replace-needed", name, final[target].name]
        if final[target].parent not in directories:
            directories.append(final[target].parent)
    file.chmod(0o755 if os.access(source, os.X_OK) else 0o644)
    file.chmod(file.stat().st_mode | 0o200)
    if arguments:
        run(patchelf, *arguments, str(file))
    if directories:
        paths = []
        for directory in directories:
            relative = os.path.relpath(directory, file.parent)
            paths.append("$ORIGIN" if relative == "." else f"$ORIGIN/{relative}")
        run(patchelf, "--set-rpath", ":".join(paths), str(file))
    else:
        run(patchelf, "--remove-rpath", str(file))


def check(root: Path) -> list[str]:
    """auditwheel-style check of a staged tree (one site-packages root): every
    ELF file's run path stays inside `root` (no DT_RPATH), and each
    dependency is a SYSTEM library or found in it."""
    problems = []
    root = root.resolve()
    for path in sorted(root.rglob("*")):
        if path.is_symlink() or not path.is_file() or not is_elf(path):
            continue
        name = path.relative_to(root)
        dynamic = Dynamic(path)
        if dynamic.rpath:
            problems.append(f"{name}: DT_RPATH {':'.join(dynamic.rpath)}")
        directories = []
        for entry in dynamic.runpath:
            if not entry.startswith("$ORIGIN"):
                problems.append(f"{name}: run path {entry}")
                continue
            directory = Path(expand(entry, path.parent)).resolve()
            if not directory.is_relative_to(root):
                problems.append(f"{name}: run path {entry} leaves the wheel")
            directories.append(directory)
        for needed in dynamic.needed:
            if SYSTEM.match(needed):
                continue
            if not any((d / needed).is_file() for d in directories):
                problems.append(f"{name}: {needed} not found in the wheel")
    return problems


def packaged_config(usd: bool, usd_version, split: bool, weights: bool, version: str, build_wheel) -> str:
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
    if split and weights:
        # Beside libprism.so in the single wheel; elsewhere it needs the variable.
        environment["PRISM_VK_OIDN_WEIGHTS"] = denoiser + "bin/vk_oidn"
    companions = {}
    if split:
        companions = {name: (requirement, True) for name, requirement, _ in
                      (build_wheel.SPLIT_CORE, build_wheel.SPLIT_MDL, build_wheel.SPLIT_DENOISER)}
    lines = "".join(f"    {name!r}: {value!r},\n" for name, value in environment.items())
    return f'''"""Written by tools/build_wheel.py for the wheel: paths relative to the
package (prismrt/_dll.py). On Linux the libraries are found through their
run paths; the directories are informational."""
PACKAGED = True
VERSION = {version!r}
COMPANIONS = {companions!r}
DLL_DIRECTORIES = {["bin"]!r}
ENVIRONMENT = {{
{lines}}}
PRELOAD = []
USD_DLL_DIRECTORIES = []
USD_VERSION = {tuple(usd_version) if usd else ()!r}
USD_LIBRARY = {core + "usd/lib/libusd_usd.so" if usd else ""!r}
MSVC_RUNTIME_MINIMUM = None
'''


def linux_metadata(text: str) -> str:
    """build_wheel.metadata() with the Linux classifier."""
    return text.replace("Classifier: Operating System :: Microsoft :: Windows\n",
                        "Classifier: Operating System :: POSIX :: Linux\n")


def split_package(relative: Path, build_wheel) -> str:
    """The split distribution a file of the single wheel's prismrt/ goes to."""
    parts = relative.parts
    if parts[0] == "bin":
        if parts[1] in ("libprism.so", "libprism_usd.so", build_wheel.SHADER_PACK):
            return "prismrt"
        if parts[1] == "vk_oidn" or OIDN_LIBRARY.match(parts[1]):
            return build_wheel.SPLIT_DENOISER[0]
        return build_wheel.SPLIT_CORE[0]
    if parts[0] == "mdl":
        return build_wheel.SPLIT_MDL[0]
    if parts[0] in ("usd", "materialx"):
        return build_wheel.SPLIT_CORE[0]
    return "prismrt"


# Licences of libraries the build takes from the system (by file name
# prefix): the component and the files that may hold its licence (relative
# ones under the repository).
SYSTEM_LICENSES = (
    ("libgomp", "GCC-runtime", ("/usr/share/licenses/gcc/RUNTIME.LIBRARY.EXCEPTION",
                                "/usr/share/licenses/libgcc/RUNTIME.LIBRARY.EXCEPTION",
                                "/usr/share/licenses/gcc/COPYING.RUNTIME",
                                "/usr/share/doc/libgomp1/copyright")),
    # libgomp is GPL-3.0 with the GCC Runtime Library Exception: the
    # exception's text (above) and the GPL it amends.
    ("libgomp", "GCC-runtime", ("/usr/share/licenses/gcc/COPYING3", "/usr/share/licenses/spdx/GPL-3.0-or-later.txt",
                                "/usr/share/common-licenses/GPL-3")),
    ("libz-ng", "zlib-ng", ("/usr/share/licenses/zlib-ng/LICENSE.md", "/usr/share/doc/libz-ng2/copyright")),
    ("libzstd", "zstd", ("/usr/share/licenses/zstd/LICENSE", "/usr/share/doc/libzstd1/copyright")),
)


# The licence file of each bundled library and program: (its name without
# "-prism" and ".so.<version>", the start of the licence's path in licenses/;
# a second one for a library that may also come from the system).
LIBRARY_LICENSES = tuple((re.compile(name), tuple(f"licenses/{start}" for start in starts)) for name, *starts in (
    (r"libprism(_usd)?|_prism(_usd)?|hdPrism(Imaging)?|PrismRT", "PrismRT-LICENSE"),
    (r"libusd_\w+|usdShaders|sdrGlslfx|hio\w+|hdStorm|hdEmbree|usd\w*Validators", "OpenUSD-LICENSE"),
    (r"usdPbrt", "usdPbrt-LICENSE"),
    (r"usdMitsuba", "usdMitsuba-LICENSE"),
    (r"usdGltf|usdObj|libfileformatUtils", "usd-fileformats-LICENSE"),
    (r"libopenvdb", "OpenVDB-LICENSE"),
    (r"libMaterialX\w+", "MaterialX-LICENSE"),
    (r"libosd[CG]PU", "OpenSubdiv-LICENSE"),
    (r"libtbb\w*", "oneTBB-LICENSE"),
    (r"libembree\d+", "Embree-LICENSE"),
    (r"libOpenImageDenoise\w*", "OpenImageDenoise-LICENSE"),
    (r"libmdl_sdk|nv_openimageio", "MDL-SDK-LICENSE"),
    (r"dxc|libdxcompiler", "DXC-LICENSE"),
    (r"libgomp", "GCC-runtime-"),
    (r"libOpenImageIO(_Util)?", "image-libraries/openimageio/"),
    (r"libOpenColorIO", "image-libraries/opencolorio/"),
    (r"lib(OpenEXR(Core|Util)?|Iex|IlmThread)(-[\d_]+)?", "image-libraries/openexr/"),
    (r"libImath(-[\d_]+)?", "image-libraries/imath/"),
    (r"libktx", "image-libraries/ktx/"),
    (r"libpng\d*", "image-libraries/libpng/"),
    (r"libz", "image-libraries/zlib/"),
    (r"libz-ng", "zlib-ng-"),
    (r"libzstd", "image-libraries/zstd/", "zstd-"),
    (r"libexpat", "image-libraries/expat/"),
    (r"lib(turbo)?jpeg", "image-libraries/libjpeg-turbo/"),
    (r"libtiff", "image-libraries/tiff/"),
    (r"libwebp\w*|libsharpyuv", "image-libraries/libwebp/"),
    (r"libdeflate", "image-libraries/libdeflate/"),
    (r"libopenjph", "image-libraries/openjph/"),
    (r"libfmt", "image-libraries/fmt/"),
    (r"libminizip(-ng)?", "image-libraries/minizip-ng/"),
    (r"libpystring", "image-libraries/pystring/"),
    (r"libyaml-cpp", "image-libraries/yaml-cpp/"),
))


def libraries_without_licence(files) -> list[str]:
    """The libraries (and DXC) among `files`, the paths in a wheel's package
    folder, that come without their licence file, or that LIBRARY_LICENSES
    does not know."""
    files = sorted(files)
    problems = []
    for file in files:
        match = re.fullmatch(r"(.+?)(-prism)?(\.abi3)?\.so(\.\d+)*", file.rsplit("/", 1)[-1])
        name = match.group(1) if match else "dxc" if file.endswith("/dxc") else None
        if name is None:
            continue
        licences = next((starts for pattern, starts in LIBRARY_LICENSES if pattern.fullmatch(name)), None)
        if licences is None:
            problems.append(f"{file}: no licence known (LIBRARY_LICENSES)")
        elif not any(other.startswith(licences) for other in files):
            problems.append(f"{file}: no {' or '.join(licences)}*")
    return problems


def main(args, build_wheel) -> int:
    import json
    patchelf = shutil.which("patchelf")
    if not patchelf:
        raise SystemExit("patchelf not found: pip install patchelf (or the distribution's package)")
    for tool in ("readelf", "strip"):
        if not shutil.which(tool):
            raise SystemExit(f"{tool} not found: install binutils")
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

    # 2. The ELF files: the extensions and what is loaded by name at run time.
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
        # OIDN loads its device modules from its own directory, by file name.
        for module in sorted(oidn.glob("libOpenImageDenoise_device_*.so*")):
            if not module.is_symlink():
                walker.walk(module)
    dxc = Path(cache.get("PRISM_DXC_EXECUTABLE", ""))
    dxc = dxc.resolve() if dxc.is_file() else None
    dxc_compiler = None
    if dxc:
        walker.walk(dxc)
        dxc_compiler = dxc_library(dxc, walker)
        if dxc_compiler is None:
            raise SystemExit(f"libdxcompiler.so, which {dxc} loads, not found")
        walker.walk(dxc_compiler)
    unused = {name.lower() for name in build_wheel.USD_UNUSED} - {name.lower() for name in USD_NEEDED_HERE}
    if with_usd:
        # USD loads plug-in libraries (file formats, schemas) by name; of
        # plugin/usd only build_wheel.USD_PLUGINS.
        for library in sorted(usd_lib.glob("libusd_*.so")):
            if library.stem[len("lib"):].lower() not in unused and not library.is_symlink():
                walker.walk(library)
        for name in build_wheel.USD_PLUGINS:
            if (plugins / f"{name}.so").is_file():
                walker.walk(plugins / f"{name}.so")
    # The scene plugins: without a run path to USD, they resolve against the
    # USD libraries walked above.
    scene = build_wheel.scene_plugins(cache, ".so") if with_usd else []
    scene_dirs = {library.parent for _, library in scene}
    walker.library_path += [str(folder) for folder in build_wheel.scene_plugin_library_folders(scene)]
    for _, library in scene:
        walker.walk(library)
    if walker.missing:
        details = ", ".join(f"{name} (needed by {loader})" for name, loader in sorted(walker.missing.items()))
        raise SystemExit(f"unresolved dependencies: {details}")
    reached = sorted(f"{real.name} (needed by {walker.found[real]})" for real in walker.found
                     if real.parent == usd_lib and real.stem[len("lib"):].lower() in unused)
    if reached:
        raise SystemExit("libraries left out as unused are needed: " + ", ".join(reached))

    # 3. Placement (relative to prismrt/): the extensions in the package,
    #    the MDL SDK in mdl/lib, USD's libraries in usd/lib and its plug-ins
    #    in usd/plugin/usd, everything else in bin.
    placed: dict[Path, Path] = {}
    for real in walker.found:
        if real.name.startswith("_prism") and ".abi3." in real.name:
            relative = Path(real.name)
        elif real.parent == usd_lib and real.name.startswith("libusd_"):
            # Before the MDL SDK: a prefix may hold both in one lib, and USD
            # finds its plug-ins relative to libusd_plug.so.
            relative = Path("usd/lib") / file_name(walker, real)
        elif real.parent == mdl_lib:
            relative = Path("mdl/lib") / real.name
        elif real.parent == plugins or real.parent in scene_dirs:
            relative = Path("usd/plugin/usd") / real.name
        elif real.parent == usd_lib:
            relative = Path("usd/lib") / file_name(walker, real)
        elif real == dxc:
            relative = Path("bin/dxc")
        elif real == dxc_compiler:
            relative = Path("bin/libdxcompiler.so")   # loaded by this name
        elif oidn and real.parent == oidn and real.name.startswith("libOpenImageDenoise_device_"):
            relative = Path("bin") / real.name   # loaded by this name
        elif OWN_LIBRARY.match(real.name):
            relative = Path("bin") / real.name
        else:
            relative = Path("bin") / private_name(file_name(walker, real))
        clash = next((other for other, r in placed.items() if r == relative), None)
        if clash:
            raise SystemExit(f"two libraries placed as {relative}: {clash} and {real}")
        placed[real] = relative
    tbb = [real for real in placed if file_name(walker, real).startswith("libtbb.")]
    if len(tbb) != 1:
        raise SystemExit(f"expected one oneTBB library, found {tbb}")
    prism_library = next((real for real in walker.found if real.name == "libprism.so"), None)
    if prism_library is None:
        raise SystemExit("libprism.so is not reached from the extension modules")

    # 4. Beside libprism.so: vk_oidn's prefilter weights and the compiled
    #    Vulkan shaders, which the renderer looks for there.
    weights = prism_library.parent / "vk_oidn"
    if weights.is_dir():
        for model in build_wheel.VK_OIDN_WEIGHTS:
            if not (weights / f"{model}.vkoidnw").is_file():
                raise SystemExit(f"missing {weights / model}.vkoidnw: rebuild the prism target")
            build_wheel.copy(weights / f"{model}.vkoidnw", package / "bin/vk_oidn" / f"{model}.vkoidnw")
    elif runtime.get("vkOidnRoot"):
        raise SystemExit(f"no vk_oidn weights beside {prism_library}: rebuild the prism target")
    shader_pack = prism_library.parent / build_wheel.SHADER_PACK
    if shader_pack.is_file():
        build_wheel.copy(shader_pack, package / "bin" / build_wheel.SHADER_PACK)

    # 5. USD's plug-in resources and plug-ins, beside its libraries (USD
    #    finds lib/usd and plugin/usd relative to libusd_plug.so).
    if with_usd:
        build_wheel.copy_tree(usd_lib / "usd", package / "usd/lib/usd",
                              skip_dirs=build_wheel.USD_UNUSED_RESOURCES - {n.removeprefix("usd_") for n in USD_NEEDED_HERE})
        if (plugins / "plugInfo.json").is_file():
            build_wheel.copy(plugins / "plugInfo.json", package / "usd/plugin/usd/plugInfo.json")
        for name in build_wheel.USD_PLUGINS:
            if (plugins / name).is_dir():
                build_wheel.copy_tree(plugins / name, package / "usd/plugin/usd" / name)
        build_wheel.copy_scene_plugin_resources(scene, package / "usd/plugin/usd")

    # 6. Data.
    build_wheel.copy_tree(Path(runtime["materialXLibraries"]), package / "materialx/libraries")
    build_wheel.copy_resources(package, with_usd)

    # 7. The packaged configuration.
    (package / "_build_config.py").write_text(
        packaged_config(with_usd, config.get("USD_VERSION", ()), args.split, weights.is_dir(), version, build_wheel),
        encoding="utf-8")

    # 8. Licences: the shared list, with the oneTBB and Embree installs the
    #    CMake cache names (the runtime manifest names them on Windows only),
    #    and those of the libraries taken from the system.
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
            build_wheel.copy(found, package / "licenses" / build_wheel.license_name(component, found))
            absent.remove(component)
    # DXC's licence is in the shared list (build_wheel.licenses), wherever it comes from.
    system_sources = [real for real in placed if (real.is_relative_to("/usr") or real.is_relative_to("/lib"))
                      and real not in (dxc, dxc_compiler)]
    for prefix_name, component, candidates in SYSTEM_LICENSES:
        if not any(real.name.startswith(prefix_name) for real in system_sources):
            continue
        paths = [Path(c) if Path(c).is_absolute() else build_wheel.ROOT / c for c in candidates]
        found = next((c for c in paths if c.is_file()), None)
        if found:
            build_wheel.copy(found, package / "licenses" / build_wheel.license_name(component, found))
        else:
            absent.append(component)
    known = tuple(prefix_name for prefix_name, _, _ in SYSTEM_LICENSES)
    for real in system_sources:
        if not real.name.startswith(known):
            absent.append(f"{real.name} (from the system)")

    # 9. The final layout (one site-packages tree), the ELF files copied
    #    into it and relinked, checked, and the wheel(s).
    names = ["prismrt"]
    if args.split:
        names += [entry[0] for entry in (build_wheel.SPLIT_CORE, build_wheel.SPLIT_MDL, build_wheel.SPLIT_DENOISER)]
        site = build / "python_wheel/stage_split"
        locate = lambda relative: split_package(relative, build_wheel)  # noqa: E731
        for path in sorted(package.rglob("*")):
            if path.is_file():
                relative = path.relative_to(package)
                targets = build_wheel.split_destination(relative) if relative.parts[0] == "licenses" \
                    else [locate(relative)]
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
        shutil.copy2(real, file)
        file.chmod(file.stat().st_mode | 0o200)
        # Without debug information and symbol tables, as the Windows wheel
        # leaves the PDBs out (a RelWithDebInfo build's libraries are several
        # times larger).
        strip_symbols(file)
    for real, file in sorted(final.items()):
        relink(file, real, final, walker, patchelf, (dxc_compiler,) if real == dxc else ())
    if args.split:
        build_wheel.add_prism_library_licenses([site / name for name in names], package / "licenses")
    problems = check(site) + [problem for name in names for problem in usual_names(site / name / "bin")]
    if problems:
        raise SystemExit("bundle check failed:\n  " + "\n  ".join(problems))
    for name in names:
        root = site / name
        absent += [f"{name}/{problem}" for problem in libraries_without_licence(
            path.relative_to(root).as_posix() for path in root.rglob("*") if path.is_file())]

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
                # The prism libraries link OIDN, so the denoiser is required.
                denoiser = build_wheel.SPLIT_DENOISER[1] + pin
                text = build_wheel.metadata(version, requires=(
                    "numpy>=1.24", build_wheel.SPLIT_CORE[1] + pin, build_wheel.SPLIT_MDL[1] + pin, denoiser))
            else:
                entry = next(e for e in (build_wheel.SPLIT_CORE, build_wheel.SPLIT_MDL, build_wheel.SPLIT_DENOISER)
                             if e[0] == name)
                text = build_wheel.metadata(version, entry[1], entry[2], requires=())
            wheels.append((build_wheel.write_wheel(root, out, version, build_wheel.wheel_tag(name, TAG_PLATFORM),
                                                   epoch, name, linux_metadata(text)), root))
        build_wheel.check_split_sizes([wheel for wheel, _ in wheels])
    else:
        text = linux_metadata(build_wheel.metadata(version))
        wheels.append((build_wheel.write_wheel(stage, out, version, build_wheel.wheel_tag("prismrt", TAG_PLATFORM),
                                               epoch, metadata_text=text), stage))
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
