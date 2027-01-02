"""prism_python_wheel_install: the prismrt wheel works in a clean venv.

1. Builds the wheel from the build tree (tools/build_wheel.py); with
   PRISM_TEST_SPLIT=1 the four split wheels (--split).
   On macOS, delocate-listdeps (when delocate is installed) finds no
   library outside the wheel or the system.
2. Creates a fresh venv in the build directory with this Python (the build's
   3.12 or later) and installs the wheel and NumPy only, with --no-index (NumPy is repacked from
   this Python's installation into a local wheelhouse);
   split, ``pip install prismrt`` brings the three companions (found in the
   output folder), and the test checks the sizes and licence files.
3. Runs tests/python/wheel_render.py in the venv with a sanitized
   environment: PATH is System32 and the venv's Scripts (macOS: /usr/bin,
   /bin and the venv's bin); no PYTHONPATH, PXR_*, OCIO, MDL_SDK_ROOT, nor
   PRISM_* except the tests' pixel filter, which the references get too;
   ``python -I``. Then, in the same environment,
   tests/python/wheel_default_dome.py: a scene without lights is lit by the
   default dome, whose texture the wheel carries (with USD, USD's), and
   tests/python/wheel_shader_pack.py: the wheel's library accepts its shader pack.
   On Linux the script runs once more with an empty library loaded first
   under the usual name of each one the wheel bundles (libpng16.so.16 for its
   libpng16-prism.so.16), as other software may load an older copy: the same
   images.
   With USD, the `prismrt` command: --version, --help, a bad argument
   (a non-zero exit), and a CPU render bit-identical to the build tree's
   PrismRT (without a build tree, to a second run).
4. Runs the same script with the build tree's package (reference), with the
   scene plugins' folders on PXR_PLUGINPATH_NAME.
5. Checks: the images (one denoised by OIDN's CPU device; with USD, a
   pbrt-v4 and a Mitsuba 3 scene, and a glTF and an OBJ one where tools/deps.json
   ships their plugins, opened through the scene plugins, which the wheel carries
   and USD finds without PXR_PLUGINPATH_NAME) are bit-identical (the in-memory
   pixels byte for byte, the EXRs with prism_compare_images --exact); every module
   the wheel's process loaded is in the venv, the base Python or the system;
   `import prismrt` loaded no USD; the default cache directory is per user, not in
   site-packages.
6. Split: removes each companion in turn: ``import prismrt`` then fails with
   the ``pip install`` that restores it (a missing or mismatched sibling is
   never a silent fallback); reinstalling brings the renders back.

With --wheel-dir <dir> the test installs the wheels already in <dir> (the
repaired manylinux wheels, say) instead of building them: steps 1 and 4 are
replaced by the checks below. The split layout is detected from the
companion wheels in <dir>. Without --build-dir the renders are only checked
(files written, finite, not black, the same on a second run); with
--build-dir <build tree> (and --compare <prism_compare_images>, or
PRISM_TEST_COMPARE) the build tree's package renders the reference and the
comparison is the same as in the default mode. The other options:
--work-dir <dir> (default: <dir>/../prismrt_wheel_dir_test).

Environment (CTest): PRISM_TEST_BUILD, PRISM_TEST_CONFIG,
PRISM_TEST_SOURCE, PRISM_TEST_COMPARE, PRISM_TEST_USD (1 when the
wheel carries prismrt.usd), PRISM_TEST_SPLIT. Renders on the CPU only.
"""

from __future__ import annotations

import importlib.util
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

import argparse

# CTest's code for a skipped test (SKIP_RETURN_CODE).
SKIP = 77

_parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
_parser.add_argument("--wheel-dir", help="install the prismrt wheels in this folder instead of building them")
_parser.add_argument("--build-dir", help="build tree for the reference render (default: PRISM_TEST_BUILD)")
_parser.add_argument("--compare", help="prism_compare_images (default: PRISM_TEST_COMPARE)")
_parser.add_argument("--vulkan", action="store_true",
                     help="also a Vulkan render, whose raygen shader must come from the wheel's shader pack: "
                          "for a machine whose GPU has ray tracing pipelines, before a release")
_parser.add_argument("--work-dir", help="staging folder (with --wheel-dir)")
ARGS = _parser.parse_args()
WHEEL_DIR = Path(ARGS.wheel_dir).resolve() if ARGS.wheel_dir else None

SOURCE = Path(os.environ.get("PRISM_TEST_SOURCE", Path(__file__).resolve().parents[2]))
_build = ARGS.build_dir or os.environ.get("PRISM_TEST_BUILD")
if _build is None and WHEEL_DIR is None:
    raise SystemExit("PRISM_TEST_BUILD (or --wheel-dir) is required")
BUILD = Path(_build).resolve() if _build else None
CONFIG = os.environ.get("PRISM_TEST_CONFIG", "RelWithDebInfo")
COMPARE = ARGS.compare or os.environ.get("PRISM_TEST_COMPARE")
WITH_USD = os.environ.get("PRISM_TEST_USD", "1") == "1"
if WHEEL_DIR is not None:
    SPLIT = any(WHEEL_DIR.glob("prismrt_*.whl"))
    WORK = Path(ARGS.work_dir).resolve() if ARGS.work_dir else WHEEL_DIR.parent / "prismrt_wheel_dir_test"
else:
    SPLIT = os.environ.get("PRISM_TEST_SPLIT", "0") == "1"
    # Each test's own folder: never <build>/python_wheel/dist, where build_wheel.py
    # and the prismrt_wheel target write by default, so a test run keeps the wheels
    # built there, and the single and split tests keep each other's.
    WORK = BUILD / "python_wheel_test" / ("split" if SPLIT else "single")
COMPANIONS = ["prismrt-core", "prismrt-denoiser", "prismrt-mdl"]
SCRIPT = SOURCE / "tests/python/wheel_render.py"
DOME_SCRIPT = SOURCE / "tests/python/wheel_default_dome.py"
PACK_SCRIPT = SOURCE / "tests/python/wheel_shader_pack.py"
# Caches under the build tree, so concurrent builds never share a folder.
CACHE_ROOT = WORK / "cache"
KEEP = ("SystemRoot", "SystemDrive", "windir", "TEMP", "TMP", "LOCALAPPDATA", "APPDATA", "USERPROFILE",
        "HOMEDRIVE", "HOMEPATH", "USERNAME", "COMPUTERNAME", "NUMBER_OF_PROCESSORS", "PROCESSOR_ARCHITECTURE",
        "PROCESSOR_IDENTIFIER", "OS", "PATHEXT", "ComSpec", "ProgramData", "HOME", "TMPDIR", "USER")
# The tests' pixel filter (empty: the default), which every render here gets,
# the wheel's and the references': the images are compared bit for bit.
PIXEL_FILTER = {"PRISM_PIXEL_FILTER": os.environ.get("PRISM_PIXEL_FILTER", "")}
WINDOWS = sys.platform == "win32"
MACOS = sys.platform == "darwin"
# The USD library prismrt.usd links, by file name.
USD_LIBRARY = "usd_usd.dll" if WINDOWS else "libusd_usd.dylib" if sys.platform == "darwin" else "libusd_usd.so"
# The scene plugins every wheel with USD carries (tools/build_wheel.py
# SCENE_PLUGINS): (plug-in name, CMake cache variable, a licence file).
SCENE_PLUGINS = (("usdPbrt", "PRISM_USD_PBRT_ROOT", "usdPbrt-LICENSE"),
                 ("usdMitsuba", "PRISM_USD_MITSUBA_ROOT", "usdMitsuba-LICENSE"))
SHIPS_FILE_FORMATS = json.loads((SOURCE / "tools/deps.json").read_text(encoding="utf-8"))["usd_fileformats"]["ship"]
if SHIPS_FILE_FORMATS:
    SCENE_PLUGINS += (("usdGltf", "PRISM_USD_FILEFORMATS_ROOT", "usd-fileformats-LICENSE-2.0.txt"),
                      ("usdObj", "PRISM_USD_FILEFORMATS_ROOT", "usd-fileformats-LICENSE-2.0.txt"))
PLUGIN_SUFFIX = ".dll" if WINDOWS else ".dylib" if sys.platform == "darwin" else ".so"


def plugin_files(name: str) -> tuple[str, str]:
    """The names a plug-in's library may have."""
    return name + PLUGIN_SUFFIX, "lib" + name + PLUGIN_SUFFIX


def scene_plugin_prefixes() -> list[tuple[str, str, str]]:
    """(plug-in name, variable, prefix or "") of each scene plugin, as
    tools/build_wheel.py reads them: the build's CMake cache, then the environment."""
    cache = {}
    for line in (BUILD / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace").splitlines():
        name, _, value = line.partition("=")
        cache[name.split(":")[0]] = value
    return [(name, variable, cache.get(variable) or os.environ.get(variable, ""))
            for name, variable, _ in SCENE_PLUGINS]


def scene_plugin_resources() -> list[str]:
    """The build's scene plugin plugInfo.json folders, for the build tree's
    reference render (the wheel finds its copies by itself)."""
    folders = []
    for name, variable, prefix in scene_plugin_prefixes():
        folder = Path(prefix) / "plugin/usd" / name / "resources"
        assert prefix and (folder / "plugInfo.json").is_file(), f"{variable}: no {name} plugin"
        folders.append(str(folder))
    return folders


def run(command, log: Path, **kwargs) -> subprocess.CompletedProcess:
    print("$", " ".join(str(c) for c in command), flush=True)
    completed = subprocess.run([str(c) for c in command], capture_output=True, encoding="utf-8",
                               errors="backslashreplace", **kwargs)
    log.write_text(completed.stdout + completed.stderr, encoding="utf-8")
    if completed.returncode != 0:
        print(completed.stdout + completed.stderr)
        raise SystemExit(f"failed ({completed.returncode}): see {log}")
    return completed


def other_libraries(venv: Path, folder: Path, logs: Path) -> list[Path]:
    """Empty libraries under the usual names of the ones the wheel bundles
    (tools/wheel_linux.py, private_name), or none without a C compiler."""
    compiler = next(filter(None, map(shutil.which, ("cc", "gcc", "clang"))), None)
    if compiler is None:
        print("note: no C compiler: the run with other libraries loaded first is skipped")
        return []
    names = sorted({path.name.replace("-prism.so", ".so") for path in venv.rglob("*-prism.so*")})
    for expected in ("libpng16.so.16", "libz.so.1", "libtbb.so.12"):
        assert expected in names, f"the wheel bundles no {expected} under a name of its own: {names}"
    if folder.exists():
        shutil.rmtree(folder)
    folder.mkdir()
    for name in names:
        run([compiler, "-shared", "-nostdlib", "-x", "c", os.devnull, f"-Wl,-soname,{name}", "-o", folder / name],
            logs / "other_libraries.log")
    return [folder / name for name in names]


def build_program() -> Path | None:
    """The build tree's PrismRT executable, or None."""
    names = ("PrismRT.exe",) if WINDOWS else ("PrismRT",)
    for folder in (BUILD, BUILD / CONFIG) if BUILD else ():
        for name in names:
            if (folder / name).is_file():
                return folder / name
    return None


def check_command(venv: Path, env: dict, logs: Path) -> None:
    """The `prismrt` command of the wheel: --version, --help, a bad argument,
    and a CPU render the same as the build tree's PrismRT (without a build
    tree: the same on a second run)."""
    command = venv / ("Scripts/prismrt.exe" if WINDOWS else "bin/prismrt")
    assert command.is_file(), f"the wheel installed no {command.name} command"
    version = run([command, "--version"], logs / "command_version.log", env=env, cwd=WORK)
    assert "PrismRT" in version.stdout + version.stderr, version.stdout + version.stderr
    usage = run([command, "--help"], logs / "command_help.log", env=env, cwd=WORK)
    assert "--scene" in usage.stdout, usage.stdout
    bad = subprocess.run([str(command), "--no-such-option"], capture_output=True, text=True, env=env, cwd=WORK)
    # A usage error, not a crash (a signal is a negative code).
    assert bad.returncode > 0, (bad.returncode, bad.stdout + bad.stderr)
    out = WORK / "out_command"
    if out.exists():
        shutil.rmtree(out)
    out.mkdir()
    render = ["--scene", SOURCE / "assets/scenes/CornellBox.usda", "--camera", "/World/Camera", "--device", "cpu",
              "--width", "64", "--height", "64", "--spp", "4", "--adaptive-threshold", "0", "--seed", "1",
              "--denoise", "none", "--no-progress"]
    run([command] + render + ["--output", out / "command.exr"], logs / "command_render.log",
        env={**env, "PRISM_CACHE_DIR": str(CACHE_ROOT / "command")}, cwd=WORK)
    program = build_program()
    reference_env = {k: v for k, v in os.environ.items() if not k.upper().startswith("PRISM_CACHE")} | PIXEL_FILTER
    if program is not None:
        # A build tree's PrismRT finds MDL and the MaterialX libraries through
        # the variables prism_env.sh sets from the build's prism-runtime.json;
        # without them it renders the error material.
        settings = BUILD / "prism-runtime.json"
        runtime = json.loads(settings.read_text(encoding="utf-8")) if settings.is_file() else {}
        for variable, key in (("MDL_SDK_ROOT", "mdlSdkRoot"), ("PRISM_MATERIALX_LIBRARY_PATH", "materialXLibraries"),
                              ("PRISM_MATERIALX_MDL", "materialXMdl")):
            if runtime.get(key):
                reference_env[variable] = runtime[key]
        run([program] + render + ["--output", out / "reference.exr"], logs / "command_reference.log",
            env={**reference_env, "PRISM_CACHE_DIR": str(CACHE_ROOT / "command_reference")}, cwd=WORK)
    else:
        run([command] + render + ["--output", out / "reference.exr"], logs / "command_reference.log",
            env={**env, "PRISM_CACHE_DIR": str(CACHE_ROOT / "command_reference")}, cwd=WORK)
    if COMPARE:
        run([COMPARE, out / "reference.exr", out / "command.exr", "--exact"], logs / "compare_command.log")
    else:
        assert (out / "command.exr").read_bytes() == (out / "reference.exr").read_bytes(), \
            "the prismrt command's image differs from the reference"
    print("prismrt command: --version, --help, a bad argument and a CPU render "
          f"({'the build tree PrismRT' if program else 'a second run'}) checked")


def summary_of(completed) -> dict:
    for line in completed.stdout.splitlines():
        if line.startswith("WHEEL_RENDER "):
            return json.loads(line[len("WHEEL_RENDER "):])
    raise SystemExit("no WHEEL_RENDER line:\n" + completed.stdout + completed.stderr)


def under(path: str, roots) -> bool:
    path = os.path.normcase(os.path.abspath(path))
    return any(path == r or path.startswith(r + os.sep) for r in roots)


def numpy_wheelhouse(target: Path) -> str:
    """Repacks the NumPy this interpreter has installed as a wheel in `target`,
    so the venv installs it with --no-index (no package index is reached).
    The wheel holds the files the installation's RECORD lists inside
    site-packages (not the scripts outside it) and the installation's own
    WHEEL file, so the tag is the interpreter's. Returns the version."""
    import base64
    import hashlib
    import importlib.metadata
    import zipfile
    distribution = importlib.metadata.distribution("numpy")
    site = Path(str(distribution.locate_file("")))
    target.mkdir(parents=True, exist_ok=True)
    tag = next(line.split(":", 1)[1].strip() for line in (distribution.read_text("WHEEL") or "").splitlines()
               if line.startswith("Tag:"))
    wheel_path = target / f"numpy-{distribution.version}-{tag}.whl"
    record_name = next(f.as_posix() for f in distribution.files if f.name == "RECORD")
    rows = []
    with zipfile.ZipFile(wheel_path, "w", zipfile.ZIP_DEFLATED) as archive:
        for entry in distribution.files:
            name = entry.as_posix()
            if name.startswith("..") or name == record_name or name.endswith(".pyc") or "__pycache__" in name:
                continue
            data = (site / entry).read_bytes()
            archive.writestr(name, data)
            digest = base64.urlsafe_b64encode(hashlib.sha256(data).digest()).rstrip(b"=").decode()
            rows.append(f"{name},sha256={digest},{len(data)}")
        rows.append(f"{record_name},,")
        archive.writestr(record_name, "\n".join(rows) + "\n")
    return distribution.version


def python_library_dirs() -> list[Path]:
    """The directories outside the base Python that its own extension modules
    load libraries from, named by their run paths (Linux, with readelf): the
    manylinux image's CPython 3.14 and later link a libzstd of their own in
    /opt/_internal/zstd-1/lib (compression.zstd, which the standard library
    imports)."""
    readelf = shutil.which("readelf")
    if not sys.platform.startswith("linux") or readelf is None:
        return []
    dynload = Path(sys.base_prefix) / "lib" / f"python{sys.version_info.major}.{sys.version_info.minor}" / "lib-dynload"
    found = set()
    for module in sorted(dynload.glob("*.so")):
        dynamic = subprocess.run([readelf, "-d", str(module)], capture_output=True, text=True).stdout
        for line in dynamic.splitlines():
            if "(RUNPATH)" in line or "(RPATH)" in line:
                for entry in line.split("[", 1)[1].rstrip("]").split(":"):
                    entry = entry.replace("$ORIGIN", str(module.parent))
                    if entry and os.path.isabs(entry):
                        found.add(Path(entry))
    return sorted(found)


def main() -> int:
    sys.stdout.reconfigure(errors="backslashreplace")
    if WHEEL_DIR is None and sys.platform.startswith("linux"):
        # The wheel build (tools/wheel_linux.py) rewrites run paths with
        # patchelf. CTest passes the path found at configure ("" when none).
        patchelf = os.environ["PRISM_TEST_PATCHELF"] if "PRISM_TEST_PATCHELF" in os.environ \
            else shutil.which("patchelf")
        if not patchelf:
            print("patchelf not found: install it (pip install patchelf) or put it on PATH; skipping")
            return SKIP
        os.environ["PATH"] = str(Path(patchelf).parent) + os.pathsep + os.environ.get("PATH", "")
    if WHEEL_DIR is None and WITH_USD and (WINDOWS or MACOS):
        # tools/build_wheel.py refuses an OpenUSD built with Python (libraries
        # of it need more than a wheel has), so its build tree cannot make a wheel.
        usd_root = Path(json.loads((BUILD / "prism-runtime.json").read_text(encoding="utf-8"))["usdRoot"])
        if (usd_root / "lib" / ("usd_python.dll" if WINDOWS else "libusd_python.dylib")).is_file():
            print(f"the build's OpenUSD ({usd_root}) is built with Python, which a wheel cannot carry; skipping")
            return SKIP
    if WHEEL_DIR is None and WITH_USD:
        # A wheel with USD carries the scene plugins; tools/build_wheel.py refuses to build one without them.
        unset = dict.fromkeys(variable for _, variable, prefix in scene_plugin_prefixes() if not prefix)
        if unset:
            print(f"{' and '.join(unset)} not set (docs/scene_plugins.md); skipping")
            return SKIP
    WORK.mkdir(parents=True, exist_ok=True)
    logs = WORK / "logs"
    logs.mkdir(exist_ok=True)

    # 1. The wheel.
    dist = WHEEL_DIR or WORK / "dist"
    if WHEEL_DIR is None and dist.exists():
        shutil.rmtree(dist)
    # The test wheel comes from the development build, which usually embeds its DXC path: it is
    # installed here only, never distributed.
    command = [sys.executable, SOURCE / "tools/build_wheel.py", "--build-dir", BUILD, "--config", CONFIG,
               "--out", dist, "--allow-build-paths"]
    if not WITH_USD:
        command.append("--no-usd")
    if SPLIT:
        command.append("--split")
    if WHEEL_DIR is None:
        built = run(command, logs / "build_wheel.log")
        print("\n".join(line for line in built.stdout.splitlines() if line.startswith(("wheel:", "size:"))))
    wheels = sorted(dist.glob("prismrt-*.whl"))
    assert len(wheels) == 1, wheels
    companions = sorted(dist.glob("prismrt_*.whl"))
    assert len(companions) == (3 if SPLIT else 0), companions
    # The third-party notices in every wheel.
    import zipfile
    for wheel_file in wheels + companions:
        with zipfile.ZipFile(wheel_file) as archive:
            assert any(n.endswith("/licenses/THIRD_PARTY_NOTICES.md") and ".dist-info/" not in n
                       for n in archive.namelist()), \
                f"{wheel_file.name} has no THIRD_PARTY_NOTICES.md"
            names = archive.namelist()
            metadata = archive.read(next(n for n in names if n.endswith(".dist-info/METADATA"))).decode("utf-8")
            for licence in ("LICENSE", "THIRD_PARTY_NOTICES.md"):
                assert f"License-File: {licence}\n" in metadata, f"{wheel_file.name}: no License-File {licence}"
                assert any(n.endswith(f".dist-info/licenses/{licence}") for n in names), (wheel_file.name, licence)
    if SPLIT:
        # PyPI's file limit, and a licence of the bundled code in every wheel
        # (the build fails over the limit; this keeps the test honest too).
        import zipfile
        for wheel_file in wheels + companions:
            assert wheel_file.stat().st_size <= 100 * 2**20, f"{wheel_file.name} is over 100 MiB"
            with zipfile.ZipFile(wheel_file) as archive:
                names = archive.namelist()
                assert any("/licenses/" in n for n in names), f"{wheel_file.name} has no licence files"
                metadata = next(n for n in names if n.endswith(".dist-info/METADATA"))
                text = archive.read(metadata).decode("utf-8")
            if wheel_file in wheels:
                requires = [line for line in text.splitlines() if line.startswith("Requires-Dist:")]
                assert not any("extra ==" in line for line in requires), requires
                for companion in COMPANIONS:
                    assert any(companion in line and "==" in line for line in requires), (companion, requires)
            else:
                assert "Requires-Dist" not in text, wheel_file.name
    if WITH_USD:
        # The scene plugins, their plugInfo.json and their licences, in the
        # wheel that carries USD.
        import zipfile
        names = set()
        for wheel_file in wheels + companions:
            with zipfile.ZipFile(wheel_file) as archive:
                names.update(archive.namelist())
        for name, _, licence in SCENE_PLUGINS:
            for wanted in (tuple(f"/usd/plugin/usd/{file}" for file in plugin_files(name)),
                           f"/usd/plugin/usd/{name}/resources/plugInfo.json", f"/licenses/{licence}"):
                assert any(n.endswith(wanted) for n in names), f"no {wanted} in the wheel"
    # delocate's reading of the macOS wheel, when delocate is installed: every
    # library it loads is inside the wheel or the system. (The split wheels
    # load each other's libraries, which delocate does not follow.)
    if sys.platform == "darwin" and not SPLIT:
        if importlib.util.find_spec("delocate") is None:
            print("note: delocate is not installed: delocate-listdeps skipped")
        else:
            listed = run([sys.executable, "-m", "delocate.cmd.delocate_listdeps", "--all", wheels[0]],
                         logs / "delocate_listdeps.log").stdout.splitlines()
            outside = [line for line in listed
                       if line.startswith("/") and not line.startswith(("/System/", "/usr/lib/"))]
            assert listed and not outside, f"the wheel loads libraries from outside it: {outside}"

    # 2. A fresh venv with the wheel and NumPy only, on Windows in a folder
    # whose name is outside the code page, as a user's own folder can be.
    venv = WORK / ("venv \u00e9 \u5834\u9762" if WINDOWS else "venv")
    if venv.exists():
        shutil.rmtree(venv)
    run([sys.executable, "-m", "venv", venv], logs / "venv.log")
    python = venv / ("Scripts/python.exe" if WINDOWS else "bin/python")
    # No package index is reached: NumPy comes from a wheel repacked from this
    # interpreter's installation, prismrt's companions from the output folder.
    wheelhouse = WORK / "wheelhouse"
    if wheelhouse.exists():
        shutil.rmtree(wheelhouse)
    numpy = numpy_wheelhouse(wheelhouse)
    offline = ["--no-index", "--find-links", wheelhouse, "--find-links", dist]
    # Split: the companions come from the output folder through prismrt's
    # pinned requirements.
    requirement = str(wheels[0])
    run([python, "-I", "-m", "pip", "install", "--disable-pip-version-check", "--no-input", "--only-binary=:all:"] + offline +
        [requirement, f"numpy=={numpy}"], logs / "pip_install.log")

    def installed_names() -> list[str]:
        installed = run([python, "-I", "-m", "pip", "list", "--format=freeze", "--disable-pip-version-check"],
                        logs / "pip_list.log").stdout.split()
        return sorted(line.split("==")[0].lower() for line in installed if line.split("==")[0].lower() != "setuptools")

    expected = sorted(["numpy", "pip", "prismrt"] + (COMPANIONS if SPLIT else []))
    assert installed_names() == expected, installed_names()

    # 3. The wheel, sanitized.
    for run_name in ("wheel", "wheel_dome", "wheel_pack", "wheel_others", "reference"):
        cache = CACHE_ROOT / run_name
        if cache.exists():
            shutil.rmtree(cache)
        out = WORK / f"out_{run_name}"
        if out.exists():
            shutil.rmtree(out)
    clean = {k: os.environ[k] for k in KEEP if k in os.environ} | PIXEL_FILTER
    if WINDOWS:
        system = [Path(os.environ.get("SystemRoot", r"C:\Windows"))]
        clean["PATH"] = os.pathsep.join([str(system[0] / "System32"), str(system[0] / "System32/Wbem"),
                                         str(venv / "Scripts")])
    else:
        # Linux's /lib and /lib64 resolve to /usr/lib, or to /usr/lib64 on
        # RHEL and its rebuilds (the manylinux image).
        system = [Path("/System"), Path("/usr/lib"), Path("/usr/lib64")]
        clean["PATH"] = os.pathsep.join(["/usr/bin", "/bin", str(venv / "bin")])
    usd = ["--usd", "--scene-plugins"] + ["--file-formats"] * SHIPS_FILE_FORMATS if WITH_USD else []
    usd += ["--denoise"]
    wheel_run = run([python, "-I", SCRIPT, "--source", SOURCE, "--out", WORK / "out_wheel",
                     "--cache", CACHE_ROOT / "wheel"] + usd, logs / "render_wheel.log", env=clean, cwd=WORK)
    wheel = summary_of(wheel_run)
    others = other_libraries(venv, WORK / "other_libraries", logs) if sys.platform.startswith("linux") else []
    if others:
        preload = [argument for library in others for argument in ("--preload", library)]
        crowded = summary_of(run([python, "-I", SCRIPT, "--source", SOURCE, "--out", WORK / "out_wheel_others",
                                  "--cache", CACHE_ROOT / "wheel_others"] + usd + preload,
                                 logs / "render_wheel_others.log", env=clean, cwd=WORK))
        assert crowded["files"] == wheel["files"], (crowded["files"], wheel["files"])
        loaded = {os.path.basename(module) for module in crowded["modules_after_import"]}
        assert {library.name for library in others} <= loaded, "the other libraries were not loaded first"
        for name in wheel["files"]:
            assert (WORK / "out_wheel_others" / f"{name}.npy").read_bytes() == \
                (WORK / "out_wheel" / f"{name}.npy").read_bytes(), f"{name} differs with other libraries loaded first"
        print(f"{len(others)} libraries of the usual names loaded first: the same images")
    # The default dome (wheel_default_dome.py), in a process of its own: the
    # images compared below are those of wheel_render.py alone.
    dome_run = run([python, "-I", DOME_SCRIPT, "--cache", CACHE_ROOT / "wheel_dome"] + (["--usd"] if WITH_USD else []),
                   logs / "default_dome.log", env=clean, cwd=WORK)
    assert any(line.startswith("DEFAULT_DOME ") for line in dome_run.stdout.splitlines()), dome_run.stdout
    # The shader pack (the Windows and Linux wheels): no GPU is needed.
    if any(venv.rglob("prism_shaders.pack")):
        run([python, "-I", PACK_SCRIPT], logs / "shader_pack.log", env=clean, cwd=WORK)
    # The `prismrt` command, which comes with the USD module.
    if WITH_USD:
        check_command(venv, clean, logs)

    # 4. The build tree (its DLL directories come from _build_config.py).
    reference_env = {k: v for k, v in os.environ.items()
                     if not k.upper().startswith(("PRISM_", "PXR_", "PYTHON")) and k.upper() not in ("OCIO", "MDL_SDK_ROOT")}
    reference_env |= PIXEL_FILTER
    # NumPy as this interpreter finds it (the build's Python may have it on
    # PYTHONPATH, which -I ignores).
    import numpy
    packages = ["--package", BUILD / "python", "--package", Path(numpy.__file__).parent.parent] if BUILD else []
    if BUILD is not None and WITH_USD:
        # The build tree's USD finds the scene plugins through the variable.
        reference_env["PXR_PLUGINPATH_NAME"] = os.pathsep.join(scene_plugin_resources())
        if WINDOWS:
            # The library that the glTF and OBJ plugins link.
            folders = dict.fromkeys(str(Path(prefix) / "bin") for _, _, prefix in scene_plugin_prefixes())
            reference_env["PATH"] = os.pathsep.join([*folders, reference_env.get("PATH", "")])
    if BUILD is not None:
        reference = summary_of(run([sys.executable, "-I", SCRIPT, "--source", SOURCE, "--out", WORK / "out_reference",
                                    "--cache", CACHE_ROOT / "reference"] + packages + usd,
                                   logs / "render_reference.log", env=reference_env, cwd=WORK))
    else:
        # No build tree: the wheel renders a second time (a fresh cache) and
        # the two runs are compared; the renders are fixed-seed and exact.
        reference = summary_of(run([python, "-I", SCRIPT, "--source", SOURCE, "--out", WORK / "out_reference",
                                    "--cache", CACHE_ROOT / "reference"] + usd,
                                   logs / "render_reference.log", env=clean, cwd=WORK))

    # 5. Checks.
    site = os.path.normcase(str(venv))
    assert os.path.normcase(wheel["prismrt"]).startswith(site), wheel["prismrt"]
    if BUILD is not None:
        assert not os.path.normcase(reference["prismrt"]).startswith(site), reference["prismrt"]
    # Linux lists the loaded modules with symlinks resolved: the roots both
    # as given and resolved (the manylinux image's /opt/python/cp312-cp312 is
    # a link to /opt/_internal/cpython-<version>).
    roots = sorted({os.path.normcase(f(str(p))) for p in (venv, sys.base_prefix, *system, *python_library_dirs())
                    for f in (os.path.abspath, os.path.realpath)})
    outside = [m for m in wheel["modules_after_render"] if not under(m, roots)]
    assert not outside, "the wheel's process loaded modules from outside the venv:\n" + "\n".join(outside)
    usd_at_import = [m for m in wheel["modules_after_import"]
                     if os.path.basename(m).lower().startswith(("usd_", "libusd_"))]
    assert not usd_at_import, f"import prismrt loaded USD: {usd_at_import}"
    if WITH_USD:
        assert any(os.path.basename(m).lower() == USD_LIBRARY and under(m, [site])
                   for m in wheel["modules_after_render"]), "prismrt.usd did not load the wheel's USD"
        for name, _, _ in SCENE_PLUGINS:
            assert any(os.path.basename(m) in plugin_files(name) and under(m, [site])
                       for m in wheel["modules_after_render"]), f"the wheel's {name} plugin was not loaded"
    cache_default = os.path.normcase(wheel["default_cache_directory"])
    assert not cache_default.startswith(site), cache_default
    if WINDOWS:
        if os.environ.get("LOCALAPPDATA"):
            assert cache_default.startswith(os.path.normcase(os.environ["LOCALAPPDATA"])), cache_default
    elif os.environ.get("HOME"):
        # The per-user cache folder: the clean environment keeps HOME, not XDG_CACHE_HOME.
        folder = "Library/Caches/PrismRT/cache" if sys.platform == "darwin" else ".cache/PrismRT/cache"
        assert cache_default == os.path.join(os.environ["HOME"], folder), cache_default

    assert wheel["files"] == reference["files"], (wheel["files"], reference["files"])
    import numpy as np
    for name in wheel["files"]:
        a = np.load(WORK / "out_wheel" / f"{name}.npy")
        b = np.load(WORK / "out_reference" / f"{name}.npy")
        assert a.shape == b.shape and a.dtype == b.dtype and a.tobytes() == b.tobytes(), \
            f"{name}: the wheel's pixels differ from the build tree's"
        assert np.isfinite(a).all() and a.any(), f"{name}: the render is black or not finite"
        if COMPARE and (WORK / "out_wheel" / f"{name}.exr").is_file():
            run([COMPARE, WORK / "out_reference" / f"{name}.exr", WORK / "out_wheel" / f"{name}.exr", "--exact"],
                logs / f"compare_{name}.log")
    assert wheel["denoising"], wheel["denoising_note"]

    if ARGS.vulkan:
        run([python, "-I", PACK_SCRIPT, "--vulkan", "--cache", CACHE_ROOT / "wheel_pack"], logs / "shader_pack_vulkan.log",
            env=clean | {"PRISM_GPU_VERBOSE": "1", "PRISM_VULKAN_CALLABLES": "1"}, cwd=WORK)
        log = (logs / "shader_pack_vulkan.log").read_text(encoding="utf-8", errors="replace")
        assert "shader pack: found a shader library" in log, log
        assert "shader pack: no entry for a shader library" not in log, log

    # 6. Split: a companion removed afterwards is an ImportError that names
    # the fix (the packages are installed together; this is the safety net).
    if SPLIT:
        for name in COMPANIONS:
            run([python, "-I", "-m", "pip", "uninstall", "-y", "--disable-pip-version-check", name],
                logs / "pip_uninstall.log")
            probe = subprocess.run([python, "-I", "-c", "import prismrt"], env=clean, cwd=WORK,
                                   capture_output=True, text=True)
            assert probe.returncode != 0 and "ImportError" in probe.stderr, probe.stderr
            assert f"needs the {name} package" in probe.stderr and f"pip install {name}==" in probe.stderr,                 probe.stderr
            run([python, "-I", "-m", "pip", "install", "--disable-pip-version-check", "--no-input",
                 "--only-binary=:all:"] + offline + [name], logs / "pip_reinstall.log")
            print(f"without {name}: import prismrt fails naming the fix")
        assert installed_names() == expected, installed_names()
        ok = subprocess.run([python, "-I", "-c", "import prismrt; prismrt.Renderer"], env=clean, cwd=WORK,
                            capture_output=True, text=True)
        assert ok.returncode == 0, ok.stderr

    for wheel_file in wheels + companions:
        print(f"OK: {wheel_file.name} ({wheel_file.stat().st_size / 2**20:.1f} MiB)")
    print(f"renders {wheel['files']} bit-identical, {len(wheel['modules_after_render'])} modules, "
          "none outside the venv/Python/system")
    return 0


if __name__ == "__main__":
    sys.exit(main())
