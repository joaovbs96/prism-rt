#!/usr/bin/env python3
"""Builds and installs the pbrt-v4 and Mitsuba 3 scene plugins (usd-pbrt,
usd-mitsuba) against PrismRT's OpenUSD, on macOS, Linux and Windows.

    python tools/build_scene_plugins.py --root <deps root> [--work-dir <dir>]
        [--pbrt-source <checkout>] [--mitsuba-source <checkout>] [--fetch]

The plugins are OpenUSD file format plugins (docs/scene_plugins.md). The wheel
and the release packages carry them (tools/build_wheel.py, tools/package_*),
and CTest registers their tests, once PRISM_USD_PBRT_ROOT and
PRISM_USD_MITSUBA_ROOT name the prefixes this script installs:

    <root>/usd-pbrt-<version>-<commit prefix>
    <root>/usd-mitsuba-<version>-<commit prefix>

each with plugin/usd/<name>.<ext> and plugin/usd/<name>/resources/plugInfo.json
(USD's own plug-in layout) and share/licenses/<name>/ (the plugin's and its
core's licence files).

The versions, commits and repositories come from tools/deps.json
("scene_plugins"). --fetch clones each repository at its commit into the work
directory; otherwise pass checkouts (with external/core initialised) that are
at the pinned commit, or with --exported trees without git metadata (exports
of the pinned commits, which the caller has checked, as
tools/build_wheels_manylinux.sh stages them). The dependency roots default to
the PRISM_* environment variables (prism_local_env.ps1 on Windows, the
dependency scripts elsewhere): PRISM_OPENUSD_ROOT (or PRISM_USD_ROOT),
PRISM_OPENSUBDIV_ROOT, PRISM_MATERIALX_ROOT, PRISM_TBB_ROOT and
PRISM_IMAGE_DEPS_PREFIX (OpenColorIO, zlib).
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
# (deps.json key, directory and repository name, plug-in name).
PLUGINS = (("usd_pbrt", "usd-pbrt", "usdPbrt"), ("usd_mitsuba", "usd-mitsuba", "usdMitsuba"))
# Licence files of a plugin checkout and of its core (external/core), copied
# to share/licenses/<name>/. The plugin's LICENSE is required. The core's
# vendored libraries (third_party/) add every LICENSE* file there and the
# notices that only their headers carry: (header, first line, last line, file).
LICENSE_FILES = ("LICENSE", "NOTICE")
CORE_LICENSE_FILES = ("LICENSE", "NOTICE")
CORE_HEADER_NOTICES = (
    ("third_party/tinyply/tinyply.h", "/*", " */", "third_party/tinyply/LICENSE"),
    ("third_party/tinyexr/tinyexr.h", "// TinyEXR contains some OpenEXR code",
     "// End of OpenEXR license", "third_party/tinyexr/OpenEXR-LICENSE"),
)


def scene_plugin_pins() -> dict:
    return json.loads((ROOT / "tools/deps.json").read_text(encoding="utf-8"))["scene_plugins"]


def prefix_name(directory: str, pin: dict, commit: str) -> str:
    """<directory>-<version>-<commit prefix>: the commit built (the pinned
    one unless --allow-other-commit)."""
    return f"{directory}-{pin['version']}-{commit[:7]}"


def run(command: list[str], **kwargs) -> None:
    print("+ " + " ".join(command), flush=True)
    subprocess.run(command, check=True, **kwargs)


def git_head(source: Path) -> str:
    return subprocess.run(["git", "-C", str(source), "rev-parse", "HEAD"], check=True, capture_output=True,
                          text=True).stdout.strip()


def fetch(directory: str, pin: dict, work: Path) -> Path:
    """Clones the pin's repository at its commit with its submodules."""
    source = work / "src" / directory
    if not (source / ".git").exists():
        source.parent.mkdir(parents=True, exist_ok=True)
        run(["git", "clone", "--quiet", f"https://github.com/{pin['repository']}.git", str(source)])
    # A clone that has the commit needs no network.
    if subprocess.run(["git", "-C", str(source), "cat-file", "-e", pin["commit"] + "^{commit}"],
                      stderr=subprocess.DEVNULL).returncode:
        run(["git", "-C", str(source), "fetch", "--quiet", "origin", pin["commit"]])
    run(["git", "-C", str(source), "checkout", "--quiet", "--detach", pin["commit"]])
    run(["git", "-C", str(source), "submodule", "update", "--init", "--recursive", "--quiet"])
    return source


def environment_root(*names: str) -> str:
    for name in names:
        if os.environ.get(name):
            return os.environ[name]
    return ""


def python_root(python: str) -> str:
    """The installation a Python (or a virtual environment's) belongs to."""
    return subprocess.run([python, "-c", "import sys; print(sys.base_prefix)"], check=True, capture_output=True,
                          text=True).stdout.strip()


def cmake_arguments(args) -> list[str]:
    usd = Path(args.usd_root)
    values = ["-DBUILD_TESTING=OFF", f"-DCMAKE_BUILD_TYPE={args.config}", f"-Dpxr_DIR={usd}",
              # OpenUSD's package config asks for the Python its bindings were built with.
              f"-DPython3_EXECUTABLE={args.python}", f"-DPython3_ROOT_DIR={python_root(args.python)}"]
    if args.opensubdiv_root:
        values.append(f"-DOpenSubdiv_DIR={Path(args.opensubdiv_root) / 'lib/cmake/OpenSubdiv'}")
    if args.materialx_root:
        values.append(f"-DMaterialX_DIR={Path(args.materialx_root) / 'lib/cmake/MaterialX'}")
    if args.tbb_root:
        values.append(f"-DTBB_DIR={Path(args.tbb_root) / 'lib/cmake/TBB'}")
    prefixes = [p for p in (args.image_root,) if p and Path(p).is_dir()]
    if prefixes:
        values.append("-DCMAKE_PREFIX_PATH=" + ";".join(prefixes))
    if args.image_root and (Path(args.image_root) / "include/zlib.h").is_file():
        values.append(f"-DZLIB_ROOT={args.image_root}")
    if sys.platform == "win32":
        values += ["-G", "Visual Studio 17 2022", "-A", "x64"]
    else:
        values += ["-G", "Ninja"] if shutil.which("ninja") else []
        if sys.platform == "darwin":
            # The deployment target of PrismRT's own libraries (CMakeLists.txt).
            values.append(f"-DCMAKE_OSX_DEPLOYMENT_TARGET={os.environ.get('MACOSX_DEPLOYMENT_TARGET', '14.0')}")
        # The plugins load USD's libraries from the process that loads them (the
        # wheel and the packages place them beside USD's); no run path into the
        # build machine's USD.
        values.append("-DCMAKE_SKIP_INSTALL_RPATH=ON")
    return values


def copy_licenses(source: Path, prefix: Path, plugin: str) -> None:
    """share/licenses/<plugin>/: the plugin's licence files, then its core's
    (core-<name>). The plugin's LICENSE must exist."""
    out = prefix / "share/licenses" / plugin
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    if not (source / "LICENSE").is_file():
        raise SystemExit(f"{source}: no LICENSE")
    for name in LICENSE_FILES:
        if (source / name).is_file():
            shutil.copyfile(source / name, out / name)
    core = source / "external/core"
    names = [name for name in CORE_LICENSE_FILES if (core / name).is_file()]
    if (core / "third_party").is_dir():
        names += sorted(path.relative_to(core).as_posix() for path in (core / "third_party").rglob("LICENSE*")
                        if path.is_file())
    for name in names:
        shutil.copyfile(core / name, out / ("core-" + name.replace("/", "-")))
    for header, first, last, name in CORE_HEADER_NOTICES:
        if (core / header).is_file():
            (out / ("core-" + name.replace("/", "-"))).write_text(header_notice(core / header, first, last),
                                                                  encoding="utf-8", newline="\n")


def header_notice(header: Path, first: str, last: str) -> str:
    """The lines of `header` from the first one that starts with `first` to
    the next one that starts with `last`, both included."""
    lines = header.read_text(encoding="utf-8", errors="replace").splitlines()
    start = next((i for i, line in enumerate(lines) if line.startswith(first)), None)
    end = next((i for i in range(start, len(lines)) if lines[i].startswith(last)), None) if start is not None else None
    if end is None:
        raise SystemExit(f"{header}: no licence notice between '{first}' and '{last}'")
    return "\n".join(lines[start:end + 1]) + "\n"


def dependency_folders(args) -> list[tuple[Path, str]]:
    """The dependency prefixes, whose headers' file names reach the plugins through OpenUSD's
    inline code, and the names that replace them in the binaries."""
    folders = []
    for root, name in ((args.usd_root, "openusd"), (args.opensubdiv_root, "opensubdiv"),
                       (args.materialx_root, "materialx"), (args.tbb_root, "onetbb"),
                       (args.image_root, "image-deps"), (python_root(args.python), "python")):
        if root:
            folders += [(Path(root), name), (Path(root).resolve(), name)]
    return folders


def mapped_environment(mapped: list[tuple[Path, str]], jobs: int) -> dict[str, str]:
    """The environment of a build whose binaries do not name these folders of the build machine
    (file names in assertions and debug info): (folder, the name that replaces it)."""
    environment = dict(os.environ)
    if sys.platform == "win32":
        # /d1trimfile drops a folder from __FILE__ (cl.exe reads the options of CL before its
        # command line); the linker names each PDB by file name only.
        trims = []
        for path, _ in mapped:
            native = str(path).replace("/", "\\").rstrip("\\")
            # Quoted for a folder with a space; the backslash before the quote is then doubled.
            trims.append(f'"/d1trimfile:{native}\\\\"' if " " in native else f"/d1trimfile:{native}\\")
        environment["CL"] = (" ".join(dict.fromkeys(trims)) + " " + environment.get("CL", "")).strip()
        environment["LINK"] = ("/PDBALTPATH:%_PDB% " + environment.get("LINK", "")).strip()
        # Files compile in parallel within each project; cl.exe appends _CL_ after the
        # project's own options.
        environment["_CL_"] = f"/MP{jobs}" if jobs > 0 else "/MP"
    else:
        maps = " ".join(dict.fromkeys(f"-ffile-prefix-map={path}={name}" for path, name in mapped))
        for variable in ("CFLAGS", "CXXFLAGS"):
            environment[variable] = (maps + " " + environment.get(variable, "")).strip()
    return environment


def build(key: str, directory: str, plugin: str, source: Path, args, pins: dict) -> Path:
    pin = pins[key]
    if not (source / "external/core/CMakeLists.txt").is_file():
        raise SystemExit(f"{source} has no external/core: run 'git submodule update --init' there")
    head = pin["commit"] if args.exported else git_head(source)
    if head != pin["commit"] and not args.allow_other_commit:
        raise SystemExit(f"{source} is at {head}; tools/deps.json pins {key} at {pin['commit']}")
    prefix = args.root / prefix_name(directory, pin, head)
    tree = args.work_dir / "build" / directory
    environment = mapped_environment(
        [(source, f"src/{directory}"), (tree, f"build/{directory}"), *dependency_folders(args)], args.jobs)
    run(["cmake", "-S", str(source), "-B", str(tree)] + cmake_arguments(args), env=environment)
    run(["cmake", "--build", str(tree), "--config", args.config, "--parallel", str(args.jobs)], env=environment)
    if prefix.exists():
        shutil.rmtree(prefix)
    run(["cmake", "--install", str(tree), "--config", args.config, "--prefix", str(prefix)])
    copy_licenses(source, prefix, plugin)
    check_install(prefix, plugin)
    print(f"  {key}: {prefix}", flush=True)
    return prefix


def plugin_library_name(plugin: str) -> str:
    return plugin + {"win32": ".dll", "darwin": ".dylib"}.get(sys.platform, ".so")


def check_install(prefix: Path, plugin: str) -> None:
    resources = prefix / "plugin/usd" / plugin / "resources/plugInfo.json"
    library = prefix / "plugin/usd" / plugin_library_name(plugin)
    for path in (resources, library):
        if not path.is_file():
            raise SystemExit(f"{prefix}: missing {path.relative_to(prefix)}")


def add_build_options(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--usd-root", default=environment_root("PRISM_OPENUSD_ROOT", "PRISM_USD_ROOT"))
    parser.add_argument("--opensubdiv-root", default=environment_root("PRISM_OPENSUBDIV_ROOT"))
    parser.add_argument("--materialx-root", default=environment_root("PRISM_MATERIALX_ROOT"))
    parser.add_argument("--tbb-root", default=environment_root("PRISM_TBB_ROOT"))
    parser.add_argument("--image-root", default=environment_root("PRISM_IMAGE_DEPS_PREFIX"),
                        help="the image libraries' prefix (OpenColorIO, zlib)")
    parser.add_argument("--python", default=sys.executable,
                        help="the Python of OpenUSD's bindings (default: the one running this script)")
    parser.add_argument("--config", default="RelWithDebInfo")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 8)
    parser.add_argument("--allow-other-commit", action="store_true", help="skip the pinned commit check")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", type=Path, required=True, help="where the versioned prefixes go")
    parser.add_argument("--work-dir", type=Path, help="build trees and fetched sources (default <root>/build/scene-plugins)")
    parser.add_argument("--pbrt-source", type=Path)
    parser.add_argument("--mitsuba-source", type=Path)
    parser.add_argument("--fetch", action="store_true", help="clone the plugins at their pinned commits")
    parser.add_argument("--only", choices=[key for key, _, _ in PLUGINS], help="build one plugin")
    add_build_options(parser)
    parser.add_argument("--exported", action="store_true",
                        help="the sources are exports of the pinned commits without git metadata")
    args = parser.parse_args()
    if not args.usd_root:
        raise SystemExit("pass --usd-root or set PRISM_OPENUSD_ROOT")
    args.root = args.root.resolve()
    args.work_dir = (args.work_dir or args.root / "build/scene-plugins").resolve()
    pins = scene_plugin_pins()
    sources = {"usd_pbrt": args.pbrt_source, "usd_mitsuba": args.mitsuba_source}
    built = []
    for key, directory, plugin in PLUGINS:
        if args.only and key != args.only:
            continue
        source = fetch(directory, pins[key], args.work_dir) if args.fetch else sources[key]
        if source is None:
            continue
        built.append((key, build(key, directory, plugin, source.resolve(), args, pins)))
    if not built:
        raise SystemExit("nothing to build: pass --fetch or a plugin source")
    names = {"usd_pbrt": "PRISM_USD_PBRT_ROOT", "usd_mitsuba": "PRISM_USD_MITSUBA_ROOT"}
    for key, prefix in built:
        print(f"{names[key]}={prefix}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
