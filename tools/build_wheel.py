#!/usr/bin/env python3
"""Builds the prismrt wheel from a configured and built PrismRT build tree.

    python tools/build_wheel.py --build-dir <build dir> [--config RelWithDebInfo]
                                [--out <dir>] [--no-usd] [--split]

The build tree already holds the package (``<build>/python/prismrt``: the
nanobind extensions, the .py files, the stubs) and knows where every
dependency lives (``prism-runtime.json``, ``python_config/<config>/
_build_config.py``, ``CMakeCache.txt``). This script assembles the wheel
from them with the standard library only (docs/python_build.md, "Wheel"):

- ``prismrt/``: the package; ``_build_config.py`` is replaced by a packaged
  one (paths relative to the package, docs in prismrt/_dll.py);
- ``prismrt/bin/``: prism.dll, prism_usd.dll and every DLL they need
  (found by walking the PE import tables, delay-loaded imports included,
  from the extension modules and the dynamically loaded libraries: the MDL
  SDK and its nv_openimageio plugin, OIDN's device modules, DXC), the MSVC
  C++ runtime; system DLLs stay out; no PDBs;
- ``prismrt/bin/vk_oidn/``: vk_oidn's prefilter weights (the Vulkan denoiser);
- ``prismrt/bin/prism_shaders.pack``: the compiled Vulkan shaders, when the
  build has them (PRISM_SHADER_PACK);
- ``prismrt/usd/``: the USD build prism_usd links (its DLLs, lib/usd plug-in
  resources and plugin/usd, without Storm, GL, usdview and the execution
  system: USD_UNUSED), found only by ``prismrt.usd``; plugin/usd also holds
  the pbrt-v4 and Mitsuba 3 plugins, and the glTF and OBJ ones where
  tools/deps.json ships them (SCENE_PLUGINS), which USD finds there by itself;
  of hdx, which is left out, lib/usd keeps the default dome texture
  (DEFAULT_DOME_TEXTURE);
- ``prismrt/materialx/libraries``: the MaterialX data libraries;
- ``prismrt/licenses/``: the licences of everything bundled.

--split writes four wheels instead, each under PyPI's default 100 MiB file
limit, with the same files: ``prismrt`` (the package, prism.dll,
prism_usd.dll, resources), ``prismrt-core`` (every other DLL, USD, the
MaterialX libraries), ``prismrt-mdl`` (the MDL SDK) and ``prismrt-denoiser``
(OIDN, the vk_oidn weights). ``prismrt`` requires the other three, all
pinned to one version (write_split_wheels), so ``pip install prismrt``
brings all four. A wheel over the size limit fails the build
(check_split_sizes).

On macOS (arm64) tools/wheel_macos.py does the walk (Mach-O load commands),
rewrites the bundled libraries' install names and rpaths, and writes the
same wheels; on Linux (x86_64) tools/wheel_linux.py does the same with the
ELF dynamic sections and $ORIGIN run paths.

The wheel is reproducible: entries sorted, timestamps from SOURCE_DATE_EPOCH
or the last commit.
"""

from __future__ import annotations

import argparse
import base64
import csv
import hashlib
import http.client
import io
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import sysconfig
import tempfile
import textwrap
import time
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TAG_PLATFORM = "win_amd64"

# Loaded at run time by name (not imported), so the walk starts from them too.
MDL_LIBRARIES = ("libmdl_sdk.dll", "nv_openimageio.dll")
# The MSVC C++ runtime ships with the wheel (Visual Studio's redistributable
# files): msvcp140 is not part of Windows or Python.
MSVC_RUNTIME = re.compile(r"^(msvcp140(_\w+)?|vcruntime140(_\w+)?|concrt140|vcomp140)\.dll$", re.I)
# prism.dll imports the Vulkan loader, which machines without a GPU driver
# lack: it ships (PRISM_VULKAN_LOADER, else System32's copy), as in
# tools/package_windows.ps1.
VULKAN_LOADER = "vulkan-1.dll"
# USD plug-ins (plugin/usd) the wheel carries: the shader definitions, and
# Hio's OpenEXR reader for USD code that reads .exr files through HioImage.
# PrismRT reads them with OpenImageIO, and the pbrt-v4 scene plugin decodes the
# .exr maps of environment lights itself.
USD_PLUGINS = ("usdShaders", "sdrGlslfx", "hioOpenEXR")
# Libraries of the USD build that nothing in the wheel imports or loads:
# Storm, GL, usdview, the execution system, imaging adapters and baking
# (prism_usd uses only usdImaging's material helpers). Their plug-in
# resource directories under lib/usd stay out too (USD's top-level
# plugInfo.json includes the directories by wildcard).
USD_UNUSED = {
    "usd_boost", "usd_ef", "usd_esf", "usd_esfUsd", "usd_exec", "usd_execGeom", "usd_execIr", "usd_execUsd",
    "usd_garch", "usd_glf", "usd_hdGp", "usd_hdSt", "usd_hdx", "usd_hgi", "usd_hgiGL", "usd_hgiInterop",
    "usd_pegtl", "usd_usdAppUtils", "usd_usdBakeMtlx", "usd_usdExecImaging", "usd_usdImagingGL",
    "usd_usdIrImaging", "usd_usdProcImaging", "usd_usdSkelImaging", "usd_usdviewq", "usd_usdVolImaging", "usd_vdf",
}
USD_UNUSED_RESOURCES = {
    "esf", "esfUsd", "exec", "execGeom", "execIr", "execUsd", "glf", "hdGp", "hdSt", "hdx", "hgiGL",
    "usdExecImaging", "usdImagingGL", "usdIrImaging", "usdProcImaging", "usdSkelImaging", "usdVolImaging",
}
# USD's default dome texture below lib/, shipped without hdx. A USD build without GPU
# imaging (the release wheels') has none: it is then downloaded and checked.
DEFAULT_DOME_TEXTURE = "usd/hdx/resources/textures/StinsonBeach.hdr"
DEFAULT_DOME_URL = ("https://raw.githubusercontent.com/PixarAnimationStudios/OpenUSD/{tag}/"
                    "pxr/imaging/hdx/textures/StinsonBeach.hdr")  # tag: tools/deps.json, "openusd"
DEFAULT_DOME_SHA256 = "4897697c757edc524dc9b7bcc692e8e05a7f02dbede3e30d2291dc0831dece17"
# vk_oidn's prefilter networks, read at run time from vk_oidn/ beside prism.dll
# (or PRISM_VK_OIDN_WEIGHTS; src/device/vulkan/vulkan_denoiser.cpp).
VK_OIDN_WEIGHTS = ("rt_alb", "rt_alb_large", "rt_nrm", "rt_nrm_large")
# The compiled Vulkan shaders beside the prism library (a build with
# PRISM_SHADER_PACK), where the renderer finds them.
SHADER_PACK = "prism_shaders.pack"
OIDN_LIBRARY = re.compile(r"^OpenImageDenoise.*\.dll$", re.I)
# The stable ABI (nanobind's STABLE_ABI, Python 3.12 and later): one prismrt
# wheel for every later CPython. The companion packages hold no extension
# module, so they are tagged for any Python 3.
MINIMUM_PYTHON = (3, 12)
ABI_TAG = "cp312-abi3"
COMPANION_TAG = "py3-none"


def wheel_tag(name: str, platform: str) -> str:
    """The wheel tag of the distribution `name` (import-name style) for `platform`."""
    return f"{ABI_TAG if name == 'prismrt' else COMPANION_TAG}-{platform}"


def check_stable_abi(extensions: list[Path]) -> None:
    """Fails unless the extension modules use the stable ABI (`_prism.abi3.so`,
    or `_prism.pyd` on Windows, which has no ABI suffix) and this script runs on
    Python 3.12 or later."""
    if sys.version_info[:2] < MINIMUM_PYTHON:
        raise SystemExit(f"Python {MINIMUM_PYTHON[0]}.{MINIMUM_PYTHON[1]} or later is needed (the stable ABI)")
    for extension in extensions:
        if not (".abi3." in extension.name or re.fullmatch(r"_prism\w*\.pyd", extension.name)):
            raise SystemExit(f"{extension.name} does not use the stable ABI: configure with Python "
                             f"{MINIMUM_PYTHON[0]}.{MINIMUM_PYTHON[1]} or later (docs/python.md)")


# --split: the companion packages, (import name, distribution name, summary).
SPLIT_CORE = ("prismrt_core", "prismrt-core",
              "PrismRT path tracer: native libraries (OpenUSD, MaterialX, Embree, oneTBB, OpenImageIO, "
              "OpenColorIO, DXC)")
SPLIT_MDL = ("prismrt_mdl", "prismrt-mdl", "PrismRT path tracer: the NVIDIA MDL SDK that compiles its MaterialX materials")
SPLIT_DENOISER = ("prismrt_denoiser", "prismrt-denoiser",
                  "PrismRT path tracer: the denoisers (Open Image Denoise, and vk_oidn's prefilter weights "
                  "where the Vulkan device is built)")
# Licence files (by name prefix) that go with each split package besides the
# core's; the PrismRT licence and the third-party notices go into every one.
SPLIT_LICENSES = {
    "prismrt": ("vk_oidn", "oidn-weights", "nanobind", "tinygltf", "nlohmann", "tinyobjloader", "OpenSubdiv",
                 "MaterialX", "OpenVDB"),
    "prismrt_mdl": ("MDL-SDK",),
    "prismrt_denoiser": ("OpenImageDenoise", "vk_oidn", "oidn-weights"),
}
SPLIT_LICENSES_NOT_CORE = ("MDL-SDK", "OpenImageDenoise", "vk_oidn", "oidn-weights", "nanobind", "tinygltf",
                           "nlohmann", "tinyobjloader")
# Licences of code compiled into the prism library (src/core/rng.h, the OBJ
# face loop): in whichever wheel holds that library on the platform
# (add_prism_library_licenses; tools/ci/check_dists.py checks the wheels).
PRISM_LIBRARY = re.compile(r"^(lib)?prism\.(so|dll|dylib)$")
PRISM_LIBRARY_LICENSES = ("NVIDIA-OptiX-samples-LICENSE.txt", "embree-tinyobj-example-LICENSE.txt")
# Provided by the interpreter.
PYTHON_DLL = re.compile(r"^python3\d*\.dll$", re.I)
# A library that ties a module to one CPython version: python3XX.dll (python3.dll,
# the stable ABI's, is fine), any libpython, or the Python framework of one version. The extension modules use the stable ABI
# (python3.dll on Windows, no libpython elsewhere) and the bundled OpenUSD is
# built without Python, so one wheel loads on every CPython 3.12 or later;
# anything matching this would tie the wheel to the build's Python
# (check_no_versioned_python).
VERSIONED_PYTHON = re.compile(r"(^|/)(python3\d+\.dll|libpython3[^/]*|Python\.framework/Versions/3\.\d+/[^/]*)$",
                              re.I)


# The extension modules: the only files that may use Python at all (the
# stable ABI's python3.dll on Windows, Python's symbols from the process on
# macOS and Linux).
EXTENSION_MODULE = re.compile(r"^_prism\w*(\.abi3\.so|\.pyd)$")
# OpenUSD's Python parts, which a wheel never ships (it has no pxr).
USD_PYTHON_PART = re.compile(r"^(lib)?(usd_python|boost_python)", re.I)


def check_no_versioned_python(root: Path, dependencies) -> None:
    """Fails the build if a bundled file under `root` ties the wheel to one
    CPython or uses Python outside the extension modules: a link to a
    version-specific Python (VERSIONED_PYTHON), python3.dll anywhere but in
    an extension module, or OpenUSD's Python parts (usd_python, boost_python,
    a pxr package). `dependencies(path)` lists the libraries a file links (by
    name or install path), or None for a file that is not a binary."""
    found = []
    for path in sorted(root.rglob("*")):
        relative = path.relative_to(root).as_posix()
        if path.is_dir() and path.name == "pxr":
            found.append(f"{relative}: OpenUSD's Python package")
        if path.is_symlink() or not path.is_file():
            continue
        if USD_PYTHON_PART.match(path.name):
            found.append(f"{relative}: OpenUSD's Python library")
        for name in dependencies(path) or ():
            if VERSIONED_PYTHON.search(name):
                found.append(f"{relative}: {name}")
            elif PYTHON_DLL.match(name) and not EXTENSION_MODULE.match(path.name):
                found.append(f"{relative}: {name} outside an extension module")
    if found:
        raise SystemExit("bundled files use a version-specific Python, or Python outside the extension modules "
                         "(build OpenUSD and the scene plugins without Python):\n  " + "\n  ".join(found))


def pe_dependencies(path: Path) -> list[str] | None:
    """The imports of a PE file (.dll, .pyd, .exe), None for other files."""
    if path.suffix.lower() not in (".dll", ".pyd", ".exe"):
        return None
    return pe_imports(path)


# The file format plugins that ship beside USD (docs/scene_plugins.md, docs/gltf.md): (CMake cache or
# environment variable naming the prefix, plug-in name). tools/build_scene_plugins.py and
# tools/build_usd_fileformats.py install plugin/usd, share/licenses and what the plug-ins link (bin or lib).
SCENE_PLUGINS = (("PRISM_USD_PBRT_ROOT", "usdPbrt"), ("PRISM_USD_MITSUBA_ROOT", "usdMitsuba"),
                 ("PRISM_USD_FILEFORMATS_ROOT", "usdGltf"), ("PRISM_USD_FILEFORMATS_ROOT", "usdObj"))
FILE_FORMAT_PLUGINS = ("usdGltf", "usdObj")


def ships_file_formats() -> bool:
    """Whether wheels and packages carry the FILE_FORMAT_PLUGINS (tools/deps.json, usd_fileformats.ship)."""
    return json.loads((ROOT / "tools/deps.json").read_text(encoding="utf-8"))["usd_fileformats"]["ship"]


def scene_plugins(cache: dict[str, str], extension: str) -> list[tuple[str, Path]]:
    """(plug-in name, its library) of each scene plugin, from the prefixes that
    the build's CMake cache or the environment names. Every one that ships is
    required: a wheel or package with USD carries them all."""
    found, problems = [], []
    ships = ships_file_formats()
    for variable, name in SCENE_PLUGINS:
        if name in FILE_FORMAT_PLUGINS and not ships:
            continue
        value = cache.get(variable) or os.environ.get(variable, "")
        folder = Path(value) / "plugin/usd"
        library = next((file for file in (folder / f"{name}{extension}", folder / f"lib{name}{extension}")
                        if file.is_file()), None)
        if not value:
            script = "build_usd_fileformats.py" if name in FILE_FORMAT_PLUGINS else "build_scene_plugins.py"
            problems.append(f"{name}: set {variable} (tools/{script})")
        elif not (library and (folder / name / "resources/plugInfo.json").is_file()):
            problems.append(f"{name}: {value} has no plugin/usd/[lib]{name}{extension} and {name}/resources")
        else:
            found.append((name, library.resolve()))
    if problems:
        raise SystemExit("scene plugins missing:\n  " + "\n  ".join(problems))
    return found


def scene_plugin_library_folders(plugins: list[tuple[str, Path]]) -> list[Path]:
    """The folders of the libraries that the scene plugins link and USD does not have."""
    prefixes = dict.fromkeys(library.parents[2] for _, library in plugins)
    return [prefix / name for prefix in prefixes for name in ("bin", "lib") if (prefix / name).is_dir()]


def copy_scene_plugin_resources(plugins: list[tuple[str, Path]], destination: Path) -> None:
    """Each scene plugin's plugInfo.json folder into `destination` (USD's
    plugin/usd, whose plugInfo.json includes */resources/)."""
    for name, library in plugins:
        copy_tree(library.parent / name, destination / name)


def file_format_components() -> list[str]:
    """The share/licenses folders of the glTF and OBJ plugins: their own, and one for each library in them."""
    pin = json.loads((ROOT / "tools/deps.json").read_text(encoding="utf-8"))["usd_fileformats"]
    return ["usd-fileformats"] + [f"usd-fileformats-{package['name'].lower().replace('_', '-')}"
                                  for package in pin["cpm"]["packages"]]


def scene_plugin_licenses(plugins: list[tuple[str, Path]], out: Path) -> list[str]:
    """Copies the scene plugins' licence files (share/licenses/<component>) to
    `out` as <component>-<file>; returns the components without a LICENSE."""
    folders = {library.parents[2] / "share/licenses" / component: component for name, library in plugins
               for component in (file_format_components() if name in FILE_FORMAT_PLUGINS else [name])}
    absent = []
    for folder, component in folders.items():
        files = sorted(file for file in folder.iterdir() if file.is_file()) if folder.is_dir() else []
        if not any(file.name.startswith("LICENSE") for file in files):
            absent.append(component)
            continue
        for file in files:
            copy(file, out / f"{component}-{file.name}")
    return absent


# The scene plugin fixtures: (file, camera).
SCENE_PLUGIN_FIXTURES = (("small.pbrt", "/Scene/Cameras/Camera"), ("small_mitsuba.xml", "/Scene/Cameras/Main"))
SCENE_PLUGIN_CHECK = """
import sys
from pxr import Usd, UsdGeom
import numpy
import prismrt
import prismrt.usd
renderer = prismrt.Renderer(disable_vulkan=True, cache_directory=sys.argv[1])
for path, camera in zip(sys.argv[2::2], sys.argv[3::2]):
    stage = Usd.Stage.Open(path)
    assert stage, path
    gprims = [p for p in stage.Traverse() if p.IsA(UsdGeom.Gprim)]
    assert gprims and stage.GetPrimAtPath(camera), (path, len(gprims))
    scene = renderer.create_scene()
    loaded = prismrt.usd.load(scene, path)
    assert loaded.renderable_placements > 0 and camera in loaded.cameras, path
    scene.commit()
    session = renderer.create_session(scene, device="cpu", allow_fallback=False, width=16, height=16,
                                      camera=camera, samples=4, adaptive_threshold=0.0, seed=1)
    pixels = numpy.asarray(session.render().aovs["color"])
    assert numpy.isfinite(pixels).all() and pixels.max() > 0, path
    print(path, len(gprims), "gprims", loaded.renderable_placements, "placements")
"""


def check_scene_plugins(python: Path, render: Path) -> None:
    """Opens the pbrt-v4 and Mitsuba 3 fixtures with a release package alone
    (tools/package_*): USD finds the scene plugins in its plugin/usd without
    PXR_PLUGINPATH_NAME (the launchers do not name them). Through pxr's
    Usd.Stage.Open, prismrt.usd (geometry and camera, a CPU render that is not
    black) and the command line. `python` and `render` are the package's
    Python and command-line launchers."""
    fixtures = ROOT / "tests/hydra/fixtures/scene_plugins"
    with tempfile.TemporaryDirectory() as directory:
        # A script file: a Windows launcher (.bat) passes no multi-line -c argument.
        script = Path(directory) / "scene_plugin_check.py"
        script.write_text(SCENE_PLUGIN_CHECK, encoding="utf-8")
        arguments = [str(python), str(script), str(Path(directory) / "cache")]
        for file, camera in SCENE_PLUGIN_FIXTURES:
            arguments += [str(fixtures / file), camera]
        result = subprocess.run(arguments, capture_output=True, text=True, errors="replace", timeout=600)
        if result.returncode != 0:
            raise SystemExit(f"the package does not open the scene plugin fixtures:\n{result.stdout}{result.stderr}")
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


# Hydra without a window or an OpenGL context: OpenUSD lists the PrismRT delegate, which renders a camera (the second
# argument) of a stage (the first) on the CPU until it converges.
HYDRA_CHECK = """
import sys, time
from pxr import Gf, Sdf, Usd, UsdGeom, UsdImagingGL
plugins = UsdImagingGL.Engine.GetRendererPlugins()
assert "HdPrismRendererPlugin" in plugins, plugins
parameters = UsdImagingGL.Engine.Parameters()
parameters.gpuEnabled = False
parameters.rendererPluginId = "HdPrismRendererPlugin"
engine = UsdImagingGL.Engine(parameters)
assert engine.GetCurrentRendererId() == "HdPrismRendererPlugin", engine.GetCurrentRendererId()
stage = Usd.Stage.Open(sys.argv[1])
assert UsdGeom.Camera.Get(stage, sys.argv[2]), f"{sys.argv[1]} has no camera {sys.argv[2]}"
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


# A small file for each format of the glTF and OBJ plugins (tools/build_usd_fileformats.py), with
# textures: the .glb holds its own, the .obj names files.
FILE_FORMAT_FIXTURES = ("tests/gltf/embedded.glb", "tests/obj/textured.obj")
FILE_FORMAT_CHECK = """
import sys
try:
    from pxr import Ar, Sdf, Usd, UsdGeom, UsdShade
except ImportError:
    Usd = None   # the command-line package's OpenUSD has no Python bindings
import numpy
import prismrt
import prismrt.usd
renderer = prismrt.Renderer(disable_vulkan=True, cache_directory=sys.argv[1])
for path in sys.argv[2:]:
    meshes = textures = ()
    if Usd:
        stage = Usd.Stage.Open(path)
        assert stage, path
        meshes = [UsdGeom.Mesh(p) for p in stage.Traverse() if p.IsA(UsdGeom.Mesh)]
        assert meshes and all(mesh.GetPointsAttr().Get() for mesh in meshes), (path, len(meshes))
        textures = {value.resolvedPath for p in stage.Traverse() if p.IsA(UsdShade.Shader)
                    for value in (i.Get() for i in UsdShade.Shader(p).GetInputs())
                    if isinstance(value, Sdf.AssetPath)}
        unread = [t for t in textures if not (t and Ar.GetResolver().OpenAsset(Ar.ResolvedPath(t)))]
        assert textures and not unread, (path, textures)
    scene = renderer.create_scene()
    loaded = prismrt.usd.load(scene, path)
    assert loaded.renderable_placements >= max(len(meshes), 1), (path, loaded.renderable_placements)
    scene.add_environment(color=(1, 1, 1), name="check_sky")
    scene.add_camera(camera_to_world=prismrt.translate(0, 0, 6), focal_length=20, near_clip=0.1, far_clip=100,
                     name="check_camera")
    scene.commit()
    problems = [str(d.message) for d in scene.diagnostics() if not str(d.level).endswith("Info")]
    assert not problems, (path, problems)
    session = renderer.create_session(scene, device="cpu", allow_fallback=False, width=16, height=16,
                                      camera="check_camera", samples=4, adaptive_threshold=0.0, seed=1)
    pixels = numpy.asarray(session.render().aovs["color"])
    assert numpy.isfinite(pixels).all() and pixels.max() > 0, path
    print(path, loaded.renderable_placements, "placements", len(meshes), "meshes", len(textures), "textures")
"""


def check_file_formats(python: Path, render: Path, plugins: bool) -> None:
    """Opens a .glb and an .obj file with a release package alone, as check_scene_plugins does.
    With the plugins: through pxr's Usd.Stage.Open (meshes, readable textures), where the package
    has it, prismrt.usd (a CPU render that is not black) and the command line, whose default loader
    is the plugin. Without them: the command line, which takes its built-in loaders."""
    with tempfile.TemporaryDirectory() as directory:
        if plugins:
            script = Path(directory) / "file_format_check.py"
            script.write_text(FILE_FORMAT_CHECK, encoding="utf-8")
            result = subprocess.run([str(python), str(script), str(Path(directory) / "cache"),
                                     *(str(ROOT / file) for file in FILE_FORMAT_FIXTURES)],
                                    capture_output=True, text=True, errors="replace", timeout=600)
            if result.returncode != 0:
                raise SystemExit(f"the package does not open the glTF and OBJ fixtures:\n{result.stdout}{result.stderr}")
            print(result.stdout.strip())
        env = {name: value for name, value in os.environ.items() if name != "PRISM_SCENE_LOADER"}
        env["PRISM_CACHE_DIR"] = str(Path(directory) / "cache")
        opened = "opened with OpenUSD's plugin" if plugins else "opened with the built-in loader"
        for file in FILE_FORMAT_FIXTURES:
            run = subprocess.run(
                [str(render), "--scene", str(ROOT / file), "--camera-position", "0,0,6", "--camera-target", "0,0,0",
                 "--device", "cpu", "--width", "16", "--height", "16", "--spp", "1", "--denoise", "none",
                 "--output", str(Path(directory) / "image.exr")],
                env=env, capture_output=True, text=True, errors="replace", timeout=300)
            if run.returncode != 0 or opened not in run.stdout:
                raise SystemExit(f"{file} was not {opened} by the packaged command line "
                                 f"({run.returncode}):\n{run.stdout}{run.stderr}")


# --- PE import tables -------------------------------------------------------

def pe_imports(path: Path) -> list[str]:
    """The DLL names a PE file imports, delay-loaded ones included."""
    data = path.read_bytes()
    if data[:2] != b"MZ":
        raise ValueError(f"{path}: not a PE file")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        raise ValueError(f"{path}: not a PE file")
    sections_count = struct.unpack_from("<H", data, pe + 6)[0]
    optional_size = struct.unpack_from("<H", data, pe + 20)[0]
    optional = pe + 24
    magic = struct.unpack_from("<H", data, optional)[0]
    directories = optional + (112 if magic == 0x20B else 96)
    sections = []
    for i in range(sections_count):
        base = optional + optional_size + 40 * i
        virtual_size, virtual_address, raw_size, raw_pointer = struct.unpack_from("<IIII", data, base + 8)
        sections.append((virtual_address, max(virtual_size, raw_size), raw_pointer))

    def offset(rva: int) -> int:
        for address, size, pointer in sections:
            if address <= rva < address + size:
                return rva - address + pointer
        raise ValueError(f"{path}: RVA {rva:#x} outside the sections")

    def name_at(rva: int) -> str:
        start = offset(rva)
        return data[start:data.index(b"\0", start)].decode("ascii")

    names = []
    import_rva = struct.unpack_from("<I", data, directories + 8 * 1)[0]
    if import_rva:
        entry = offset(import_rva)
        while True:
            fields = struct.unpack_from("<IIIII", data, entry)
            if not any(fields):
                break
            names.append(name_at(fields[3]))
            entry += 20
    delay_rva = struct.unpack_from("<I", data, directories + 8 * 13)[0]
    if delay_rva:
        entry = offset(delay_rva)
        while True:
            fields = struct.unpack_from("<IIIIIIII", data, entry)
            if not any(fields):
                break
            names.append(name_at(fields[1]))
            entry += 32
    return names


# --- the build tree ---------------------------------------------------------

def cmake_cache(build: Path) -> dict[str, str]:
    values = {}
    for line in (build / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace").splitlines():
        match = re.match(r"^([A-Za-z0-9_.\-]+):[A-Z]+=(.*)$", line)
        if match:
            values[match.group(1)] = match.group(2)
    return values


def load_build_config(path: Path) -> dict:
    """The CMake-generated _build_config.py (our own file) as a dict."""
    namespace: dict = {}
    exec(compile(path.read_text(encoding="utf-8"), str(path), "exec"), namespace)
    return namespace


def system_directory() -> Path:
    return Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32"


def msvc_redist_directory() -> Path | None:
    """Visual Studio's newest x64 CRT redistributable folder."""
    vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / \
        "Microsoft Visual Studio/Installer/vswhere.exe"
    if not vswhere.exists():
        return None
    install = subprocess.run([str(vswhere), "-latest", "-products", "*", "-property", "installationPath"],
                             capture_output=True, text=True).stdout.strip()
    if not install:
        return None
    candidates = sorted(Path(install, "VC/Redist/MSVC").glob("*/x64/Microsoft.VC14*.CRT"))
    return candidates[-1] if candidates else None


class Resolver:
    """Finds each imported DLL in the build's DLL directories (in their
    order, as prismrt/_dll.py preloads the first copy) and walks the imports."""

    def __init__(self, directories: list[Path], crt: Path | None):
        self.directories = [d for d in directories if d.is_dir()]
        self.crt = crt
        self.system = system_directory()
        self.found: dict[str, Path] = {}       # lower-case name -> source file
        self.parents: dict[str, str] = {}      # lower-case name -> first importer
        self.missing: dict[str, str] = {}

    def locate(self, name: str) -> Path | None:
        key = name.lower()
        if MSVC_RUNTIME.match(name):
            for directory in ([self.crt] if self.crt else []) + [self.system]:
                if (directory / name).exists():
                    return directory / name
            return None
        if key == VULKAN_LOADER:
            for candidate in (os.environ.get("PRISM_VULKAN_LOADER"), self.system / name):
                if candidate and Path(candidate).is_file():
                    return Path(candidate)
            return None
        for directory in self.directories:
            candidate = directory / name
            if candidate.exists():
                return candidate
        return None

    def is_system(self, name: str) -> bool:
        lower = name.lower()
        if lower.startswith(("api-ms-win-", "ext-ms-")) or PYTHON_DLL.match(name):
            return True
        if MSVC_RUNTIME.match(name) or lower == VULKAN_LOADER:
            return False
        return (self.system / name).exists()

    def walk(self, root: Path) -> None:
        pending = [root]
        while pending:
            current = pending.pop()
            for name in pe_imports(current):
                key = name.lower()
                if key in self.found or key in self.missing or self.is_system(name):
                    continue
                source = self.locate(name)
                if source is None:
                    self.missing[key] = current.name
                    continue
                self.found[key] = source
                self.parents[key] = current.name
                pending.append(source)


# --- assembling -------------------------------------------------------------

def copy(source: Path, destination: Path) -> None:
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, destination)


def copy_tree(source: Path, destination: Path, skip=(".pdb", ".lib", ".exp", ".ilk"), skip_dirs=()) -> None:
    """Copies the files of a tree, except those whose name ends with an entry
    of `skip` (a suffix or a whole name, such as .gitattributes) and those
    under a top-level directory named in `skip_dirs`."""
    for path in sorted(source.rglob("*")):
        relative = path.relative_to(source)
        if relative.parts[0] in skip_dirs:
            continue
        if path.is_file() and not path.name.lower().endswith(tuple(skip)) and "__pycache__" not in path.parts:
            copy(path, destination / relative)


def copy_resources(package: Path, with_usd: bool) -> None:
    """The data files the libraries find one directory above their own
    (bin/..), the same on every platform: the default dome texture, used
    when USD's is not available, and with USD the material preview's stage."""
    copy_tree(ROOT / "resources/default_dome", package / "resources/default_dome")
    if with_usd:
        copy_tree(ROOT / "resources/shaderball", package / "resources/shaderball", skip=(".gitattributes",))
        copy(ROOT / "resources/material_preview.usda", package / "resources/material_preview.usda")


def fetched_default_dome(build: Path) -> Path:
    """Where --fetch-default-dome keeps the texture for the wheel build in this build tree."""
    return build / "python_wheel" / Path(DEFAULT_DOME_TEXTURE).name


def is_default_dome(path: Path) -> bool:
    return path.is_file() and hashlib.sha256(path.read_bytes()).hexdigest() == DEFAULT_DOME_SHA256


def fetch_default_dome(destination: Path) -> None:
    """Downloads USD's default dome texture, unless it is already there."""
    if is_default_dome(destination):
        return
    url = DEFAULT_DOME_URL.format(tag=json.loads((ROOT / "tools/deps.json").read_text(encoding="utf-8"))["openusd"]["tag"])
    try:
        with urllib.request.urlopen(url, timeout=120) as response:
            data = response.read()
    except (OSError, http.client.HTTPException) as error:
        raise SystemExit(f"cannot download USD's default dome texture from {url}: {error}") from None
    if hashlib.sha256(data).hexdigest() != DEFAULT_DOME_SHA256:
        raise SystemExit(f"{url}: not the expected file (SHA-256)")
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_bytes(data)


def copy_default_dome_texture(usd_lib: Path, package: Path, build: Path) -> None:
    """USD's default dome texture into the wheel's usd/lib: the USD build's, else the downloaded one."""
    source = usd_lib / DEFAULT_DOME_TEXTURE
    if not source.is_file():
        source = fetched_default_dome(build)
        fetch_default_dome(source)
    copy(source, package / "usd/lib" / DEFAULT_DOME_TEXTURE)


def read_version() -> str:
    """The version CMakeLists.txt states: project(PrismRT VERSION x.y.z) plus PRISM_VERSION_SUFFIX."""
    text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    base = re.search(r"^project\(PrismRT\s+VERSION\s+(\d+\.\d+\.\d+)", text, re.M)
    suffix = re.search(r'^set\(PRISM_VERSION_SUFFIX\s+"([^"]*)"\)', text, re.M)
    if not base or suffix is None:
        raise SystemExit("CMakeLists.txt: cannot read project(PrismRT VERSION ...) and PRISM_VERSION_SUFFIX")
    return base.group(1) + suffix.group(1)


def source_date_epoch() -> int:
    if os.environ.get("SOURCE_DATE_EPOCH"):
        return int(os.environ["SOURCE_DATE_EPOCH"])
    completed = subprocess.run(["git", "-C", str(ROOT), "log", "-1", "--format=%ct"], capture_output=True, text=True)
    return int(completed.stdout.strip()) if completed.returncode == 0 and completed.stdout.strip() else 315532800


def license_name(component: str, source: Path) -> str:
    """The name a licence file of `component` gets: the component, then the
    source's name, without repeating either: OpenUSD-NOTICE and NOTICE.txt
    give OpenUSD-NOTICE.txt, DXC and DXC-LICENSE.txt give DXC-LICENSE.txt."""
    if source.name.startswith(component + "-"):
        return source.name
    if component.endswith(source.stem):
        return component + source.suffix
    return f"{component}-{source.name}"


# The ICU major version tools/licenses/ICU-LICENSE.txt is the licence of
# (ICU 73.2's LICENSE; ICU 74 and later use the Unicode License V3).
ICU_LICENSE_MAJOR = "73"


def usdview_licenses(out: Path, pyside_version: str, site_packages: str, qt_files: str, packaging: str,
                     icu_major: str | None) -> None:
    """Writes the licences of the Qt for Python and Qt files a package with
    usdview ships (from tools/licenses: the LGPL-3.0 and GPL-3.0 texts, Qt's
    third-party notices, the notice saying where the files and their source
    are), ICU's when the package ships ICU (`icu_major`, the Linux wheel's)
    and PyOpenGL's. `site_packages` is the site-packages folder relative to the
    package, `qt_files` where the Qt libraries and plug-ins are in PySide6, and
    `packaging` what the packaging script did to the wheels' files."""
    tracked = ROOT / "tools/licenses"
    notices = (tracked / "Qt-third-party-notices.txt").read_text(encoding="utf-8")
    if not notices.startswith(f"Third-party code in Qt {pyside_version} "):
        raise SystemExit(f"tools/licenses/Qt-third-party-notices.txt is not for Qt {pyside_version}: "
                         "run tools/qt_third_party_notices.py")
    out.mkdir(parents=True, exist_ok=True)
    for name in ("Qt-LGPL-3.0.txt", "Qt-GPL-3.0.txt", "Qt-third-party-notices.txt", "PyOpenGL-LICENSE.txt"):
        shutil.copy2(tracked / name, out / name)
    icu = ""
    if icu_major:
        if icu_major != ICU_LICENSE_MAJOR:
            raise SystemExit(f"PySide6 ships ICU {icu_major}; tools/licenses/ICU-LICENSE.txt is ICU "
                             f"{ICU_LICENSE_MAJOR}'s: replace it with the bundled version's LICENSE")
        shutil.copy2(tracked / "ICU-LICENSE.txt", out / "ICU-LICENSE.txt")
        icu = "\n\n" + textwrap.fill(f"Qt loads the ICU {icu_major} libraries shipped with it (libicu* beside the "
                                     "Qt libraries), whose licence is ICU-LICENSE.txt.", 76)
    major_minor = ".".join(pyside_version.split(".")[:2])
    notice = (tracked / "PySide6-Qt-NOTICE.txt").read_text(encoding="utf-8")
    notice = (notice.replace("@PYSIDE6_VERSION@", pyside_version).replace("@QT_VERSION@", pyside_version)
              .replace("@QT_MAJOR_MINOR@", major_minor).replace("@SITE_PACKAGES@", site_packages)
              .replace("@QT_FILES@", qt_files).replace("@PACKAGING@", textwrap.fill(packaging, 76))
              .replace("@ICU@", icu))
    (out / "PySide6-Qt-NOTICE.txt").write_text(notice, encoding="utf-8")


# The description of a prism-rt-deps prefix, the dependency bundle.
BUNDLE_MANIFEST = "share/prism-rt-deps/manifest.json"


def dependency_bundle(cache: dict) -> Path | None:
    """The dependency bundle of the build (PRISM_DEPS_PREFIX): one prefix that
    holds every component. None for a build on prefixes of their own."""
    prefix = cache.get("PRISM_DEPS_PREFIX", "")
    if not prefix:
        return None
    if not (Path(prefix) / BUNDLE_MANIFEST).is_file():
        raise SystemExit(f"PRISM_DEPS_PREFIX {prefix} has no {BUNDLE_MANIFEST}")
    return Path(prefix)


def library_folder(real: Path, mdl_lib: Path, usd_lib: Path, mdl_names: tuple[str, ...]) -> str:
    """The folder in prismrt/ of a macOS or Linux wheel's library other than
    USD's plug-ins: by prefix, or by name in a dependency bundle, whose one lib
    holds them all. `mdl_names`: the MDL SDK's libraries."""
    bundled = mdl_lib == usd_lib
    if real.parent == mdl_lib and (not bundled or real.name in mdl_names):
        return "mdl/lib"
    if real.parent == usd_lib and (not bundled or real.name.startswith("libusd_")):
        return "usd/lib"
    return "bin"


def installed_license(root: Path | None, name: str, file: str, *folders: str) -> tuple[Path, ...]:
    """Where a prefix may hold a component's licence file: in
    share/licenses/<name>/, then where the component's own install puts it
    (`folders`, by default the top level). A bundle has only the first: its
    other folders hold files of several components."""
    if root is None:
        return ()
    own = root / "share/licenses" / name / file
    if (root / BUNDLE_MANIFEST).is_file():
        return (own,)
    return (own, *(root / folder / file for folder in folders or ("",)))


def cmake_package_root(directory: str | None) -> Path | None:
    """The prefix of a CMake package folder (<prefix>/lib/cmake/<name>)."""
    if not directory or directory.endswith("-NOTFOUND"):
        return None
    root = Path(directory)
    while root != root.parent and not (root / "lib").is_dir():
        root = root.parent
    return root


def onetbb_root(runtime: dict, cache: dict) -> Path | None:
    """oneTBB's prefix: the bundle, that of its CMake package, or that of the
    runtime folder (<root>/redist/intel64/vc14)."""
    folder = runtime.get("tbbRuntime")
    return dependency_bundle(cache) or cmake_package_root(cache.get("TBB_DIR")) or \
        (Path(folder).parents[2] if folder else None)


def embree_root(runtime: dict, cache: dict) -> Path | None:
    """Embree's prefix, found as oneTBB's (runtime folder: <root>/bin)."""
    folder = runtime.get("embreeRuntime") or runtime.get("embreeBuildRuntime")
    return dependency_bundle(cache) or cmake_package_root(cache.get("embree_DIR")) or \
        (Path(folder).parent if folder else None)


def prefix_entries(root: Path, folder: str, other_roots: list[Path], own: str) -> list[Path]:
    """The entries of a component's folder a package copies: all of them in a
    prefix of its own; in one merged prefix (its root is another component's
    too), those whose name matches `own`."""
    entries = sorted((root / folder).iterdir())
    if root.resolve() not in {other.resolve() for other in other_roots}:
        return entries
    return [entry for entry in entries if re.fullmatch(own, entry.name)]


def usd_library_entries(usd_root: Path, other_roots: list[Path]) -> list[Path]:
    """What a package copies of USD's lib folder to usd/lib. The libraries of
    other components in it are placed in lib like any other dependency."""
    return prefix_entries(usd_root, "lib", other_roots, r"libusd_.*|usd|python")


def python_entries(python_root: Path, other_roots: list[Path]) -> list[Path]:
    """What a package copies of the bin and lib folders of its private Python."""
    return (prefix_entries(python_root, "bin", other_roots, r"python3?(\.\d+)?")
            + prefix_entries(python_root, "lib", other_roots, r"python3\.\d+|libpython3.*"))


def python_license(python_root: Path, version_folder: str) -> tuple[Path, ...]:
    """Where the private Python holds its licence."""
    return tuple(path for name in ("LICENSE.txt", "LICENSE")
                 for path in installed_license(python_root, "cpython", name, "", f"lib/{version_folder}"))


def python_library_licenses(prefix: Path) -> list[Path]:
    """The licences of what the private Python of macOS and Windows holds (OpenSSL, libffi, SQLite and others): the
    texts the stack's pins list, all required, in a bundle or as the stack's fetch_python_licences scripts install them."""
    pins = json.loads((ROOT / "external/prism-rt-deps/pins.json").read_text(encoding="utf-8"))
    return [prefix / "share/licenses/cpython" / text["file"] for text in pins["python_licences"]["files"]]


ONETBB_LICENSE_FOLDERS = ("", "licensing", "share/doc/TBB", "share/doc/tbb")
EMBREE_LICENSE_FOLDERS = ("doc", "", "share/doc/embree4")


class LicenseFolder:
    """The licence files of a wheel or a package. A source file is the licence
    of one component: taking it for a second one is an error, since that
    component would ship another one's text. `absent` names the components
    without a licence."""

    def __init__(self, out: Path):
        self.out = out
        self.absent: list[str] = []
        self.owners: dict[Path, str] = {}

    def add(self, component: str, source: Path, name: str | None = None) -> None:
        owner = self.owners.setdefault(source.resolve(), component)
        if owner != component:
            raise SystemExit(f"{source}, taken as the licence of {component}, is that of {owner}")
        copy(source, self.out / (name or license_name(component, source)))

    def take(self, component: str, *candidates, name: str | None = None, required: bool = True) -> None:
        """Copies the first candidate that exists."""
        for candidate in candidates:
            if candidate and Path(candidate).is_file():
                self.add(component, Path(candidate), name)
                return
        if required:
            self.absent.append(f"{component} ({name})" if name else component)

    def image_libraries(self, prefix: Path) -> None:
        """The licences of the image libraries tools/deps.json names, which
        their build installs in share/licenses/<name>/; a prefix can hold
        those of other components beside them."""
        deps = json.loads((ROOT / "tools/deps.json").read_text(encoding="utf-8"))
        for package in deps["image_deps"]["packages"]:
            folder = prefix / "share/licenses" / package["name"]
            found = sorted(path for path in folder.rglob("*") if path.is_file())
            for path in found:
                self.add(f"image library {package['name']}", path,
                         f"image-libraries/{package['name']}/{path.relative_to(folder).as_posix()}")
            if not found:
                self.absent.append(f"image library {package['name']}")

    def check(self) -> None:
        """Stops before a wheel or an archive that lacks a licence is written."""
        if self.absent:
            raise SystemExit("licences not found: " + ", ".join(self.absent))


# The licence of each bundled library and program: (library_name's name for it, the start of the licence's path in
# licenses/; a second one for a library that may also come from the system).
LIBRARY_LICENSES = tuple((re.compile(name), starts) for name, *starts in (
    (r"prism(_usd)?|_prism(_usd)?|hdPrism(Imaging)?", "PrismRT-LICENSE"),
    (r"usd_\w+|usdShaders|sdrGlslfx|hio\w+|hdStorm|hdEmbree|usd\w*Validators", "OpenUSD-LICENSE"),
    (r"usdPbrt", "usdPbrt-LICENSE"),
    (r"usdMitsuba", "usdMitsuba-LICENSE"),
    (r"usdGltf|usdObj|fileformatUtils", "usd-fileformats-LICENSE"),
    (r"openvdb", "OpenVDB-LICENSE"),
    (r"MaterialX\w+", "MaterialX-LICENSE"),
    (r"osd[CG]PU", "OpenSubdiv-LICENSE"),
    (r"tbb\w*", "oneTBB-LICENSE"),
    (r"embree\d+", "Embree-LICENSE"),
    (r"OpenImageDenoise\w*", "OpenImageDenoise-LICENSE"),
    (r"mdl_sdk|nv_openimageio", "MDL-SDK-LICENSE"),
    (r"dxc|dxcompiler|dxil", "DXC-LICENSE"),
    (r"vulkan", "Vulkan-Loader-LICENSE"),
    (r"gomp", "GCC-runtime-"),
    (r"OpenImageIO(_Util)?", "image-libraries/openimageio/"),
    (r"OpenColorIO", "image-libraries/opencolorio/"),
    (r"OpenEXR(Core|Util)?|Iex|IlmThread", "image-libraries/openexr/"),
    (r"Imath", "image-libraries/imath/"),
    (r"ktx", "image-libraries/ktx/"),
    (r"png\d*", "image-libraries/libpng/"),
    (r"z", "image-libraries/zlib/"),
    (r"z-ng", "zlib-ng-"),
    (r"zstd", "image-libraries/zstd/", "zstd-"),
    (r"expat", "image-libraries/expat/"),
    (r"(turbo)?jpeg\d*", "image-libraries/libjpeg-turbo/"),
    (r"tiff", "image-libraries/tiff/"),
    (r"webp\w*|sharpyuv", "image-libraries/libwebp/"),
    (r"deflate", "image-libraries/libdeflate/"),
    (r"openjph", "image-libraries/openjph/"),
    (r"fmt", "image-libraries/fmt/"),
    (r"minizip(-ng)?", "image-libraries/minizip-ng/"),
    (r"pystring", "image-libraries/pystring/"),
    (r"yaml-cpp", "image-libraries/yaml-cpp/"),
))


def library_name(file: str) -> str | None:
    """The name of a library's file without "lib", "-prism" (wheel_linux.private_name), the version and the suffix:
    OpenColorIO for OpenColorIO_2_6.dll and for libOpenColorIO.2.6.dylib. None for a file that is neither one nor DXC."""
    match = re.fullmatch(r"(?:lib)?(.+?)(?:[-_.]\d[\d_.]*)?(?:-prism)?(?:\.abi3)?(?:\.so(?:\.\d+)*|\.dylib|\.dll|\.pyd)"
                         r"|(dxc)(?:\.exe)?", file.rsplit("/", 1)[-1])
    return (match.group(1) or match.group(2)) if match else None


def libraries_without_licence(files) -> list[str]:
    """The libraries (and DXC) among `files`, the paths in a package, that come without their licence file, or that
    LIBRARY_LICENSES does not know. Microsoft's runtime has none."""
    files = sorted(files)
    problems = []
    for file in files:
        name = library_name(file)
        if name is None or MSVC_RUNTIME.match(file.rsplit("/", 1)[-1]):
            continue
        starts = next((tuple(f"licenses/{start}" for start in starts) for pattern, starts in LIBRARY_LICENSES
                       if pattern.fullmatch(name)), None)
        if starts is None:
            problems.append(f"{file}: no licence known (LIBRARY_LICENSES)")
        elif not any(other.startswith(starts) for other in files):
            problems.append(f"{file}: no {' or '.join(starts)}*")
    return problems


def openvdb_licenses(runtime: dict) -> list[tuple[Path, ...]]:
    """Where the build's OpenVDB holds its licence and those of the code it
    carries (Blosc, FastLZ, LZ4, Imath's half). Empty for a build without
    OpenVDB."""
    if not runtime.get("openvdbRuntime"):
        return []
    root = Path(runtime["openvdbRuntime"]).parent
    return [installed_license(root, "openvdb", name, "share/doc/OpenVDB") for name in ("LICENSE", "THIRD-PARTY.md")]


def nanobind_licenses(cache: dict) -> list[Path]:
    """Where the build's nanobind (<prefix>/nanobind/cmake) holds its licence."""
    if not cache.get("nanobind_DIR"):
        return []
    prefix = Path(cache["nanobind_DIR"]).parent.parent
    return [*sorted(prefix.glob("nanobind-*.dist-info/licenses/LICENSE")), prefix / "LICENSE"]


def oidn_licenses(folder: LicenseFolder, root: Path) -> None:
    """Takes the licences of Open Image Denoise, installed in `root`."""
    doc = "share/doc/OpenImageDenoise"
    folder.take("OpenImageDenoise", *installed_license(root, "oidn", "LICENSE.txt", doc))
    for name in ("third-party-programs.txt", "third-party-programs-oneTBB.txt"):
        folder.take("OpenImageDenoise", *installed_license(root, "oidn", name, doc), required=False)


def licenses(stage: Path, runtime: dict, cache: dict, image_prefix: Path, with_usd: bool) -> LicenseFolder:
    """Copies the licence files of what the wheel bundles."""
    folder = LicenseFolder(stage / "prismrt/licenses")
    take = folder.take
    take("PrismRT", ROOT / "LICENSE")
    if (ROOT / "NOTICE").is_file():
        take("PrismRT-NOTICE", ROOT / "NOTICE")
    take("THIRD_PARTY_NOTICES", ROOT / "THIRD_PARTY_NOTICES.md")
    tbb_root = onetbb_root(runtime, cache)
    take("oneTBB", *installed_license(tbb_root, "onetbb", "LICENSE.txt", *ONETBB_LICENSE_FOLDERS))
    take("oneTBB", *installed_license(tbb_root, "onetbb", "third-party-programs.txt"), required=False)
    embree = embree_root(runtime, cache)
    take("Embree", *installed_license(embree, "embree", "LICENSE.txt", *EMBREE_LICENSE_FOLDERS))
    take("Embree", *installed_license(embree, "embree", "third-party-programs.txt", "doc"), required=False)
    if runtime.get("oidnRuntime"):
        oidn_licenses(folder, Path(runtime["oidnRuntime"]).parent)
    if runtime.get("vkOidnRoot"):
        vk = Path(runtime["vkOidnRoot"])
        take("vk_oidn", vk / "LICENSE")
        take("vk_oidn-NOTICE", vk / "NOTICE")
        take("oidn-weights", vk / "prefilter/LICENSE-oidn-weights.txt")
    for candidates in openvdb_licenses(runtime):
        take("OpenVDB", *candidates)
    mdl = Path(runtime["mdlSdkRoot"])
    for name in ("LICENSE.md", "LICENSE_IMAGES.md"):
        take(f"MDL-SDK-{Path(name).stem}", *installed_license(mdl, "mdl-sdk", name))
    # The bundle for Windows keeps the name these notices have in the SDK's sources.
    take("MDL-SDK", *installed_license(mdl, "mdl-sdk", "LICENSE_THIRDPARTY.md"),
         *installed_license(mdl, "mdl-sdk", "LICENSE_THIRD_PARTY.md"), name="MDL-SDK-LICENSE_THIRDPARTY.md")
    materialx = Path(runtime["materialXRoot"])
    take("MaterialX", *installed_license(materialx, "materialx", "LICENSE"))
    take("MaterialX", *installed_license(materialx, "materialx", "THIRD-PARTY.md"), required=False)
    subdiv = Path(runtime["openSubdivRoot"]) if runtime.get("openSubdivRoot") else None
    take("OpenSubdiv", *installed_license(subdiv, "opensubdiv", "LICENSE.txt"),
         ROOT / "tools/licenses/OpenSubdiv-LICENSE.txt")
    if with_usd:
        usd = Path(runtime["usdRoot"])
        take("OpenUSD", *installed_license(usd, "openusd", "LICENSE.txt"))
        take("OpenUSD-NOTICE", *installed_license(usd, "openusd", "NOTICE.txt"))
        extension = {"win32": ".dll", "darwin": ".dylib"}.get(sys.platform, ".so")
        folder.absent += scene_plugin_licenses(scene_plugins(cache, extension), folder.out)
    # DXC (NCSA) from the Vulkan SDK, whose licence file covers its components.
    dxc = Path(cache.get("PRISM_DXC_EXECUTABLE", ""))
    if dxc.is_file():
        take("DXC", ROOT / "tools/licenses/DXC-LICENSE.txt")
        take("VulkanSDK", dxc.parent.parent / "Licenses/LICENSE.txt", required=False)
    if (stage / "prismrt/bin" / VULKAN_LOADER).is_file():
        take("Vulkan-Loader", ROOT / "tools/licenses/Vulkan-Loader-LICENSE.txt")
    # SPIRV-Cross (Apache-2.0), linked into libprism with the Metal device's SPIRV-Cross path.
    if cache.get("PRISM_METAL_SPIRV_CROSS", "OFF").upper() in ("ON", "1", "TRUE", "YES"):
        take("SPIRV-Cross", ROOT / "tools/licenses/SPIRV-Cross-LICENSE.txt")
    take("nanobind", *nanobind_licenses(cache))
    take("tinygltf", ROOT / "external/tinygltf/LICENSE")
    # nlohmann/json, bundled by tinygltf and compiled into prism: its MIT notice is
    # the comment at the top of the single header.
    header = ROOT / "external/tinygltf/json.hpp"
    notice = re.search(r"Licensed under the MIT License.*?SOFTWARE\.\n",
                       header.read_text(encoding="utf-8", errors="replace") if header.is_file() else "", re.S)
    if notice:
        (folder.out / "nlohmann-json-LICENSE.txt").write_text(notice.group(0), encoding="utf-8", newline="\n")
    else:
        folder.absent.append("nlohmann/json")
    take("tinyobjloader", ROOT / "external/tinyobj/LICENSE")
    take("NVIDIA-OptiX-samples", ROOT / "tools/licenses/NVIDIA-OptiX-samples-LICENSE.txt")
    take("embree-tinyobj-example", ROOT / "tools/licenses/embree-tinyobj-example-LICENSE.txt")
    folder.image_libraries(image_prefix)
    return folder


def packaged_config(usd: bool, msvc_minimum, usd_version, split: bool = False, version: str = "") -> str:
    """The wheel's _build_config.py. Split, the native libraries are in the
    companion packages, named as ``@<package>/<path>`` (prismrt/_dll.py)."""
    core, mdl, denoiser = (f"@{SPLIT_CORE[0]}/", f"@{SPLIT_MDL[0]}/", f"@{SPLIT_DENOISER[0]}/") if split \
        else ("", "", "")
    directories = ["bin"] + ([core + "bin", mdl + "bin", denoiser + "bin"] if split else [])
    environment = {
        "PRISM_MATERIALX_LIBRARY_PATH": core + "materialx/libraries",
        # OpenUSD's MaterialX plugin (usdMtlx) otherwise looks in the build machine's MaterialX.
        "PXR_MTLX_STDLIB_SEARCH_PATHS": core + "materialx/libraries",
        "PRISM_MATERIALX_MDL": core + "materialx/libraries/mdl",
        "PRISM_DXC_DEFAULT": core + "bin/dxc.exe",
    }
    if split:
        # Beside prism.dll in the single wheel; elsewhere it needs the variable.
        environment["PRISM_VK_OIDN_WEIGHTS"] = denoiser + "bin/vk_oidn"
    companions = {}
    if split:
        # import name: (pip requirement, required). prismrt requires all three;
        # the check at import is the safety net for a package removed afterwards.
        companions = {SPLIT_CORE[0]: (SPLIT_CORE[1], True), SPLIT_MDL[0]: (SPLIT_MDL[1], True),
                      SPLIT_DENOISER[0]: (SPLIT_DENOISER[1], True)}
    lines = "".join(f"    {name!r}: {value!r},\n" for name, value in environment.items())
    return f'''"""Written by tools/build_wheel.py for the wheel: paths relative to the
package (prismrt/_dll.py)."""
PACKAGED = True
VERSION = {version!r}
COMPANIONS = {companions!r}
DLL_DIRECTORIES = {directories!r}
ENVIRONMENT = {{
{lines}}}
PRELOAD = {[mdl + "bin/" + name for name in MDL_LIBRARIES]!r}
USD_DLL_DIRECTORIES = {[core + "usd/lib"] if usd else []!r}
USD_VERSION = {tuple(usd_version) if usd else ()!r}
USD_LIBRARY = {core + "usd/lib/usd_usd.dll" if usd else ""!r}
MSVC_RUNTIME_MINIMUM = {msvc_minimum!r}
'''


def write_path_marker(stages: list[Path], marker: Path, root: str = r"..\..") -> None:
    """prism_paths.txt beside prism.dll: the longest path of the files relative
    to `root`, with its leading separator. For the wheels that is site-packages
    (each stage), two levels above bin."""
    longest_required = longest_all = 0
    for stage in stages:
        for path in stage.rglob("*"):
            if not path.is_file():
                continue
            relative = "\\" + path.relative_to(stage).as_posix().replace("/", "\\")
            longest_all = max(longest_all, len(relative))
            if not re.match(r"^\\(prismrt(_\w+)?\\)?licenses\\", relative):
                longest_required = max(longest_required, len(relative))
    marker.write_text(f"root={root}\nrequired={longest_required}\nall={longest_all}\n", encoding="ascii")


PRISMRT_SUMMARY = ("Physically based path tracer for USD, glTF and OBJ scenes, with MaterialX materials compiled "
                   "through NVIDIA MDL; renders on the CPU and the GPU (Vulkan, Metal)")


SITE = "https://joaovbs96.github.io/prism-rt/"
REPOSITORY = "https://github.com/joaovbs96/prism-rt"
# The README's header image, as a path in the repository; the wheel's
# description links to it at the tag of the wheel's version (PyPI shows only
# absolute URLs). Change it here when the file moves.
HEADER_IMAGE_PATH = "docs/readme/readme_header.jpg"
HEADER_IMAGE_ALT = ("A mosaic of PrismRT renders: the PrismRT logo, the MaterialEggs countertop, a glass of water, "
                    "a sports car, the OpenPBR Shader Playground, the Open Chess Set, a glass mug of beads and "
                    "an iridescent dish with olives")
PRISMRT_README = ROOT / "python/README.pypi.md"
MARKDOWN = "text/markdown; charset=UTF-8; variant=GFM"


def header_image_url(version: str) -> str:
    return f"https://raw.githubusercontent.com/joaovbs96/prism-rt/v{version}/{HEADER_IMAGE_PATH}"


def long_description(version: str, name: str, summary: str) -> str:
    """The Markdown description PyPI shows: python/README.pypi.md for prismrt,
    a short note for each companion package."""
    if name == "prismrt":
        return (PRISMRT_README.read_text(encoding="utf-8")
                .replace("@HEADER_IMAGE@", header_image_url(version))
                .replace("@HEADER_ALT@", HEADER_IMAGE_ALT))
    contents = summary.split(": ", 1)[-1]
    return (f"# {name}\n\n"
            f"Part of [prismrt](https://pypi.org/project/prismrt/), the Python package of the PrismRT path tracer. "
            f"It holds {contents}.\n\n"
            f"`prismrt` depends on it, at the same version, and `pip install prismrt` installs it. "
            f"It is not meant to be installed alone.\n\n"
            f"- [prismrt on PyPI](https://pypi.org/project/prismrt/)\n"
            f"- [Documentation]({SITE})\n"
            f"- [Source code]({REPOSITORY})\n")


def metadata(version: str, name: str = "prismrt", summary: str = PRISMRT_SUMMARY,
             requires: tuple[str, ...] = ("numpy>=1.24",), extras: dict[str, tuple[str, ...]] | None = None) -> str:
    readme = long_description(version, name, summary)
    urls = "".join(f"Project-URL: {label}, {url}\n" for label, url in (
        ("Homepage", SITE),
        ("Documentation", SITE),
        ("Source", REPOSITORY),
        ("Issues", REPOSITORY + "/issues"),
        ("Changelog", REPOSITORY + "/blob/main/CHANGELOG.md"),
        *((("Main package", "https://pypi.org/project/prismrt/"),) if name != "prismrt" else ())))
    dependencies = "".join(f"Requires-Dist: {r}\n" for r in requires)
    for extra, extra_requires in (extras or {}).items():
        dependencies += f"Provides-Extra: {extra}\n"
        dependencies += "".join(f'Requires-Dist: {r}; extra == "{extra}"\n' for r in extra_requires)
    return (
        "Metadata-Version: 2.1\n"
        f"Name: {name}\n"
        f"Version: {version}\n"
        f"Summary: {summary}\n"
        + urls +
        "License: Apache-2.0\n"
        "Keywords: path tracing,rendering,ray tracing,OpenUSD,Hydra,MaterialX,MDL,glTF,Vulkan,Metal\n"
        "Classifier: Development Status :: 5 - Production/Stable\n"
        "Classifier: Intended Audience :: Developers\n"
        "Classifier: License :: OSI Approved :: Apache Software License\n"
        "Classifier: Operating System :: Microsoft :: Windows\n"
        "Classifier: Programming Language :: Python :: 3\n"
        "Classifier: Programming Language :: Python :: 3 :: Only\n"
        "Classifier: Programming Language :: Python :: 3.12\n"
        "Classifier: Programming Language :: Python :: 3.13\n"
        "Classifier: Programming Language :: Python :: 3.14\n"
        "Classifier: Programming Language :: Python :: 3.15\n"
        "Classifier: Topic :: Multimedia :: Graphics :: 3D Rendering\n"
        f"Requires-Python: >={MINIMUM_PYTHON[0]}.{MINIMUM_PYTHON[1]}\n"
        + dependencies +
        f"Description-Content-Type: {MARKDOWN}\n"
        "\n" + readme)


def write_wheel(stage: Path, out: Path, version: str, tag: str, epoch: int, name: str = "prismrt",
                metadata_text: str | None = None) -> Path:
    """Writes the wheel of the distribution `name` (an import-name style
    identifier, prismrt or prismrt_core...) from the files under `stage`."""
    wheel_name = f"{name}-{version}-{tag}.whl"
    dist_info = f"{name}-{version}.dist-info"
    files: list[tuple[str, bytes | Path]] = []
    for path in sorted(stage.rglob("*")):
        if path.is_file():
            files.append((path.relative_to(stage).as_posix(), path))
    # The licence files of the distribution itself (PEP 639): PrismRT's licence
    # and notices, with the third-party notices of what the wheel bundles. The
    # licences of each bundled library are under <package>/licenses/.
    dist_licenses = [ROOT / name for name in ("LICENSE", "NOTICE", "THIRD_PARTY_NOTICES.md")]
    dist_licenses = [path for path in dist_licenses if path.is_file()]
    text = (metadata_text or metadata(version)).replace("Metadata-Version: 2.1\n", "Metadata-Version: 2.4\n", 1)
    text = text.replace("License: Apache-2.0\n", "License: Apache-2.0\n" + "".join(
        f"License-File: {path.name}\n" for path in dist_licenses), 1)
    for path in dist_licenses:
        files.append((f"{dist_info}/licenses/{path.name}", path))
    files.append((f"{dist_info}/METADATA", text.encode()))
    files.append((f"{dist_info}/WHEEL", (
        "Wheel-Version: 1.0\nGenerator: prismrt tools/build_wheel.py\nRoot-Is-Purelib: false\n"
        f"Tag: {tag}\n").encode()))
    files.append((f"{dist_info}/top_level.txt", f"{name}\n".encode()))
    # The `prismrt` command (prismrt/_cli.py, packaged with the USD module).
    if name == "prismrt" and (stage / "prismrt/_cli.py").is_file():
        files.append((f"{dist_info}/entry_points.txt", b"[console_scripts]\nprismrt = prismrt._cli:main\n"))
    timestamp = time.gmtime(max(epoch, 315532800))[:6]
    out.mkdir(parents=True, exist_ok=True)
    target = out / wheel_name
    record = io.StringIO()
    writer = csv.writer(record, lineterminator="\n")
    temporary = target.with_suffix(".tmp")
    with zipfile.ZipFile(temporary, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as archive:
        for arcname, content in files:
            data = content.read_bytes() if isinstance(content, Path) else content
            info = zipfile.ZipInfo(arcname, date_time=timestamp)
            info.compress_type = zipfile.ZIP_DEFLATED
            # Executables (DXC on macOS and Linux) keep their execute bit: pip
            # sets it for regular files (S_IFREG) whose recorded mode has one.
            executable = sys.platform != "win32" and isinstance(content, Path) and os.access(content, os.X_OK)
            info.external_attr = (0o100755 if executable else 0o644) << 16
            archive.writestr(info, data, compresslevel=6)
            digest = base64.urlsafe_b64encode(hashlib.sha256(data).digest()).rstrip(b"=").decode()
            writer.writerow([arcname, f"sha256={digest}", len(data)])
        writer.writerow([f"{dist_info}/RECORD", "", ""])
        info = zipfile.ZipInfo(f"{dist_info}/RECORD", date_time=timestamp)
        info.external_attr = 0o644 << 16
        archive.writestr(info, record.getvalue().encode(), compress_type=zipfile.ZIP_DEFLATED)
    os.replace(temporary, target)
    return target


def split_destination(relative: Path) -> list[str]:
    """The split packages a file of the single wheel's prismrt/ goes to."""
    parts = relative.parts
    if parts[0] == "bin":
        name = parts[1]
        if name.lower() in ("prism.dll", "prism_usd.dll", "prism_paths.txt", SHADER_PACK):
            return ["prismrt"]
        if name.lower() in (n.lower() for n in MDL_LIBRARIES):
            return [SPLIT_MDL[0]]
        if name == "vk_oidn" or OIDN_LIBRARY.match(name):
            return [SPLIT_DENOISER[0]]
        return [SPLIT_CORE[0]]
    if parts[0] in ("usd", "materialx"):
        return [SPLIT_CORE[0]]
    if parts[0] == "licenses":
        name = parts[1]
        if name.startswith(("PrismRT", "THIRD_PARTY_NOTICES")):
            return ["prismrt", SPLIT_CORE[0], SPLIT_MDL[0], SPLIT_DENOISER[0]]
        packages = [package for package, prefixes in SPLIT_LICENSES.items() if name.startswith(prefixes)]
        if parts[1:3] == ("image-libraries", "robin-map"):
            packages.append("prismrt")   # compiled into the extension module (nanobind)
        if not name.startswith(SPLIT_LICENSES_NOT_CORE):
            packages.append(SPLIT_CORE[0])
        return packages
    return ["prismrt"]   # the Python package, the extensions, resources/


def add_prism_library_licenses(packages: list[Path], licenses: Path) -> None:
    """Copies PRISM_LIBRARY_LICENSES from `licenses` into the licenses/ of each
    split package folder (the one holding bin/ and licenses/) whose bin/ holds
    the prism library."""
    for package in packages:
        if not any(PRISM_LIBRARY.match(path.name) for path in (package / "bin").glob("*")):
            continue
        for name in PRISM_LIBRARY_LICENSES:
            if not (licenses / name).is_file():
                raise SystemExit(f"{licenses / name}: missing (a licence of the prism library)")
            copy(licenses / name, package / "licenses" / name)


def write_split_wheels(stage: Path, split: Path, out: Path, version: str, platform: str) -> list[tuple[Path, Path]]:
    """--split: distributes the single wheel's files (`stage`) over prismrt
    and its companion packages, one stage each under `split`, and writes
    their wheels. Returns (wheel, stage) pairs."""
    if split.exists():
        shutil.rmtree(split)
    package = stage / "prismrt"
    for path in sorted(package.rglob("*")):
        if not path.is_file():
            continue
        relative = path.relative_to(package)
        for target in split_destination(relative):
            copy(path, split / target / target / relative)
    for name, distribution, summary in (SPLIT_CORE, SPLIT_MDL, SPLIT_DENOISER):
        (split / name / name / "__init__.py").write_text(
            f'"""{summary}.\n\nPart of the prismrt package, which finds these files (prismrt/_dll.py);\n'
            'not meant to be imported directly."""\n\n'
            f'__version__ = "{version}"\n', encoding="utf-8")
    if not (split / SPLIT_DENOISER[0] / SPLIT_DENOISER[0] / "bin").is_dir():
        raise SystemExit("--split: the build has no OIDN for prismrt-denoiser")
    stages = [split / name for name in ("prismrt", SPLIT_CORE[0], SPLIT_MDL[0], SPLIT_DENOISER[0])]
    add_prism_library_licenses([folder / folder.name for folder in stages], package / "licenses")
    write_path_marker(stages, split / "prismrt/prismrt/bin/prism_paths.txt")
    epoch = source_date_epoch()
    pin = f"=={version}"
    wheels = [(write_wheel(split / "prismrt", out, version, wheel_tag("prismrt", platform), epoch, "prismrt", metadata(
        version, requires=("numpy>=1.24", SPLIT_CORE[1] + pin, SPLIT_MDL[1] + pin,
                           SPLIT_DENOISER[1] + pin))), split / "prismrt")]
    for name, distribution, summary in (SPLIT_CORE, SPLIT_MDL, SPLIT_DENOISER):
        wheels.append((write_wheel(split / name, out, version, wheel_tag(name, platform), epoch, name,
                                   metadata(version, distribution, summary, requires=())), split / name))
    check_split_sizes([wheel for wheel, _ in wheels])
    return wheels


SPLIT_SIZE_LIMIT = 100 * 2**20


def check_split_sizes(wheels: list[Path]) -> None:
    """Fails the build when a split wheel is over PyPI's default file limit
    (100 MiB): the point of the split is that every wheel can be uploaded."""
    over = [f"{wheel.name} ({wheel.stat().st_size / 2**20:.1f} MiB)" for wheel in wheels
            if wheel.stat().st_size > SPLIT_SIZE_LIMIT]
    if over:
        raise SystemExit("--split: over PyPI's 100 MiB file limit: " + ", ".join(over))


def check_no_embedded_build_paths(build: Path, what: str) -> None:
    """Refuse a build that compiles the configured DXC path, a folder of the build machine, into
    libprism: a wheel or a package from it would carry that path (CMakeLists.txt,
    PRISM_EMBED_BUILD_PATHS)."""
    if cmake_cache(build).get("PRISM_EMBED_BUILD_PATHS", "ON").upper() not in ("OFF", "FALSE", "NO", "0"):
        raise SystemExit(f"The build embeds its configured DXC path: configure with "
                         f"-DPRISM_EMBED_BUILD_PATHS=OFF for a {what}")


def remove_bytecode(root: Path) -> None:
    """Deletes the __pycache__ folders and .pyc files under a staged package. The checks that run
    the package's own Python write them (its launchers clear PYTHONDONTWRITEBYTECODE with the
    other PYTHON* settings), and each records the absolute path it was compiled from: the
    staging folder on the build machine."""
    for folder in sorted(root.rglob("__pycache__"), reverse=True):
        if folder.is_dir() and not folder.is_symlink():
            shutil.rmtree(folder)
    for path in root.rglob("*.py[co]"):
        if path.is_file() or path.is_symlink():
            path.unlink()


def check_no_local_paths(root: Path, folders, what: str) -> None:
    """Refuses a staged package whose files name one of the given folders of the build machine
    (the staging folder, the build folder): the archive would ship that path. A folder matches only
    as a whole path component: a short build folder such as /build must not match the relative
    tools/build_wheel.py or a toolchain's /builddir/build/BUILD."""
    needles = set()
    for folder in folders:
        for form in (Path(folder), Path(folder).resolve()):
            if len(form.parts) > 1:
                # Windows binaries record paths with either separator.
                needles.add(os.fsencode(str(form)))
                needles.add(os.fsencode(form.as_posix()))
    patterns = {needle: re.compile(rb"(?<![\w.-])" + re.escape(needle) + rb"(?![\w.-])") for needle in needles}
    found = []
    for path in sorted(root.rglob("*")):
        if not path.is_file() or path.is_symlink():
            continue
        data = path.read_bytes()
        hits = sorted(needle.decode(errors="replace") for needle, pattern in patterns.items()
                      if needle in data and pattern.search(data))
        if hits:
            found.append(f"{path.relative_to(root)}: {', '.join(hits)}")
    if found:
        raise SystemExit(f"The {what} names folders of the build machine ({len(found)} files):\n  "
                         + "\n  ".join(found[:20]) + ("\n  ..." if len(found) > 20 else ""))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--build-dir", required=True, type=Path)
    parser.add_argument("--config", default="RelWithDebInfo")
    parser.add_argument("--out", type=Path, help="output directory (default <build>/python_wheel/dist)")
    parser.add_argument("--no-usd", action="store_true", help="leave prismrt.usd and USD out")
    parser.add_argument("--split", action="store_true",
                        help="four wheels, each under PyPI's default size limit: prismrt, prismrt-core, "
                             "prismrt-mdl and prismrt-denoiser; prismrt requires the other three")
    parser.add_argument("--allow-build-paths", action="store_true",
                        help="build from a tree configured with PRISM_EMBED_BUILD_PATHS on (a development build); "
                             "the wheel then names the build machine's DXC path and is for local tests only")
    parser.add_argument("--fetch-default-dome", action="store_true",
                        help="only download USD's default dome texture into the build directory, which need not be "
                             "configured yet: a wheel build with a USD without GPU imaging then needs no network")
    args = parser.parse_args()
    if args.fetch_default_dome:
        fetch_default_dome(fetched_default_dome(args.build_dir.resolve()))
        return 0
    if not args.allow_build_paths:
        check_no_embedded_build_paths(args.build_dir.resolve(), "wheel")
    if sys.platform == "darwin":
        # The Mach-O walk, rpaths and layout of the macOS wheel.
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        import wheel_macos
        return wheel_macos.main(args, sys.modules[__name__])
    if sys.platform.startswith("linux"):
        # The ELF walk, run paths and layout of the Linux wheel.
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        import wheel_linux
        return wheel_linux.main(args, sys.modules[__name__])
    if sys.platform != "win32":
        print(f"build_wheel.py: no wheel for {sys.platform}", file=sys.stderr)
        return 2

    build = args.build_dir.resolve()
    out = (args.out or build / "python_wheel/dist").resolve()
    stage = build / "python_wheel/stage"
    package_build = build / "python/prismrt"
    runtime = json.loads((build / "prism-runtime.json").read_text(encoding="utf-8"))
    cache = cmake_cache(build)
    config = load_build_config(build / "python_config" / args.config / "_build_config.py")
    version = read_version()
    with_usd = not args.no_usd
    extensions = sorted(package_build.glob("_prism*.pyd"))
    if not extensions:
        raise SystemExit(f"no extension modules in {package_build}: build the prismrt_python target")
    check_stable_abi(extensions)
    if not with_usd:
        extensions = [e for e in extensions if not e.name.startswith("_prism_usd")]

    if stage.exists():
        shutil.rmtree(stage)
    package = stage / "prismrt"

    # 1. The package.
    for path in sorted(package_build.iterdir()):
        # DLLs there are copies of dependencies; the import walk places them in bin.
        if path.name in ("_build_config.py", "__pycache__") or \
                path.suffix.lower() in (".pdb", ".lib", ".exp", ".dll"):
            continue
        if not with_usd and path.name.startswith(("_prism_usd", "usd.py", "_cli.py")):
            continue
        if path.is_file():
            copy(path, package / path.name)
    usd_version = config.get("USD_VERSION", ())

    # 2. Native libraries: walk the imports from the extensions and the
    #    libraries loaded by name at run time.
    usd_root = Path(runtime["usdRoot"])
    usd_lib = usd_root / "lib"
    directories = [Path(d) for d in config["DLL_DIRECTORIES"]]
    mdl_bin = next(d for d in (Path(runtime["mdlSdkRoot"]) / "bin", Path(runtime["mdlSdkRoot"]) / "nt-x86-64/lib")
                   if (d / "libmdl_sdk.dll").exists())
    oidn = Path(runtime["oidnRuntime"]) if runtime.get("oidnRuntime") else None
    dxc = Path(cache.get("PRISM_DXC_EXECUTABLE", ""))
    directories += [mdl_bin] + ([oidn] if oidn else []) + ([dxc.parent] if dxc.is_file() else [])
    scene = scene_plugins(cache, ".dll") if with_usd else []
    directories += scene_plugin_library_folders(scene)
    resolver = Resolver(directories, msvc_redist_directory())
    # The core first: everything it reaches goes to bin, and none of it may
    # come from the USD build (bin is all `import prismrt` adds).
    roots = [e for e in extensions if not e.name.startswith("_prism_usd")] + [mdl_bin / n for n in MDL_LIBRARIES]
    if oidn:
        # In the bundle, the one oneTBB is beside every other library.
        if not dependency_bundle(cache) and list(oidn.glob("tbb*.dll")):
            raise SystemExit(f"{oidn} holds a tbb DLL: use OIDN built against PrismRT's oneTBB (tools/ci/build_oidn.ps1)")
        roots += sorted(oidn.glob("OpenImageDenoise*.dll"))
    if dxc.is_file():
        roots += [dxc, dxc.parent / "dxcompiler.dll"]
    usd_roots = [e for e in extensions if e.name.startswith("_prism_usd")]
    plugins = usd_root / "plugin/usd"
    unused_usd = {name.lower() for name in USD_UNUSED}
    if with_usd:
        # The libraries of the USD build but USD_UNUSED: USD loads plug-in
        # libraries (file formats such as usdMtlx, schemas) by name on
        # demand, beyond what prism_usd imports. Of plugin/usd only
        # USD_PLUGINS (Storm and the other Hio image readers are usdview's,
        # not ours).
        usd_roots += sorted(p for p in usd_lib.glob("*.dll") if p.stem.lower() not in unused_usd)
        usd_roots += [plugins / f"{name}.dll" for name in USD_PLUGINS if (plugins / f"{name}.dll").is_file()]
        # The scene plugins, placed beside USD's own (3.).
        usd_roots += [library for _, library in scene]
    scene_dirs = {library.parent for _, library in scene}

    placed: dict[str, Path] = {}

    def place(core: bool) -> None:
        for key, source in sorted(resolver.found.items()):
            if key in placed:
                continue
            from_usd = source.parent.resolve() == usd_lib.resolve()
            if core and from_usd:
                raise SystemExit(f"{source.name} (imported by {resolver.parents.get(key)}) comes from the USD build: "
                                 "the core must not need USD")
            destination = package / ("usd/lib" if from_usd else "bin") / source.name
            copy(source, destination)
            placed[key] = destination

    for core, files in ((True, roots), (False, usd_roots)):
        for root_file in files:
            if not root_file.is_file():
                raise SystemExit(f"missing {root_file}")
            resolver.walk(root_file)
            if root_file.suffix.lower() != ".pyd" and root_file.parent.resolve() != plugins.resolve() and \
                    root_file.parent.resolve() not in scene_dirs:
                resolver.found.setdefault(root_file.name.lower(), root_file)
        if resolver.missing:
            details = ", ".join(f"{name} (imported by {parent})" for name, parent in sorted(resolver.missing.items()))
            raise SystemExit(f"unresolved imports: {details}")
        place(core)
    tbb = [k for k in placed if k.startswith("tbb12")]
    if len(tbb) != 1:
        raise SystemExit(f"expected one tbb12.dll, found {tbb}")
    unused = sorted(f"{key} (imported by {resolver.parents.get(key)})" for key in placed
                    if Path(key).stem in unused_usd)
    if unused:
        raise SystemExit("libraries left out as unused are imported: " + ", ".join(unused))

    # vk_oidn's prefilter weights, which the build puts beside prism.dll.
    prism_dll = resolver.found.get("prism.dll")
    weights = prism_dll.parent / "vk_oidn" if prism_dll else None
    if weights and weights.is_dir():
        for model in VK_OIDN_WEIGHTS:
            if not (weights / f"{model}.vkoidnw").is_file():
                raise SystemExit(f"missing {weights / model}.vkoidnw: rebuild the prism target")
            copy(weights / f"{model}.vkoidnw", package / "bin/vk_oidn" / f"{model}.vkoidnw")
    elif runtime.get("vkOidnRoot"):
        raise SystemExit(f"no vk_oidn weights beside {prism_dll}: rebuild the prism target")
    shader_pack = prism_dll.parent / SHADER_PACK if prism_dll else None
    if shader_pack and shader_pack.is_file():
        copy(shader_pack, package / "bin" / SHADER_PACK)

    # 3. USD's plug-in resources and plug-ins, beside its DLLs (USD finds
    #    lib/usd and plugin/usd relative to usd_plug.dll).
    if with_usd:
        copy_tree(usd_lib / "usd", package / "usd/lib/usd", skip_dirs=USD_UNUSED_RESOURCES)
        copy_default_dome_texture(usd_lib, package, build)
        if plugins.is_dir():
            if (plugins / "plugInfo.json").is_file():
                copy(plugins / "plugInfo.json", package / "usd/plugin/usd/plugInfo.json")
            for name in USD_PLUGINS:
                if (plugins / name).is_dir():
                    copy_tree(plugins / name, package / "usd/plugin/usd" / name)
                if (plugins / f"{name}.dll").is_file():
                    copy(plugins / f"{name}.dll", package / "usd/plugin/usd" / f"{name}.dll")
        for _, library in scene:
            copy(library, package / "usd/plugin/usd" / library.name)
        copy_scene_plugin_resources(scene, package / "usd/plugin/usd")

    # 4. Data.
    copy_tree(Path(runtime["materialXLibraries"]), package / "materialx/libraries")
    copy_resources(package, with_usd)

    # 5. The packaged configuration.
    (package / "_build_config.py").write_text(
        packaged_config(with_usd, config.get("MSVC_RUNTIME_MINIMUM"), usd_version, args.split, version),
        encoding="utf-8")

    # 6. Licences.
    image_bin = Path(cache.get("PRISM_IMAGE_DEPS_BIN") or runtime["imageDepsRuntime"])
    licenses(stage, runtime, cache, image_bin.parent, with_usd).check()
    check_no_versioned_python(package, pe_dependencies)

    tag = wheel_tag("prismrt", TAG_PLATFORM)
    if args.split:
        wheels = write_split_wheels(stage, build / "python_wheel/stage_split", out, version, TAG_PLATFORM)
    else:
        # 7. The longest installed paths, read by prismrt at import against
        #    Windows' 260-character limit (src/renderer/install_paths.h,
        #    docs/python.md).
        write_path_marker([stage], package / "bin" / "prism_paths.txt")
        wheels = [(write_wheel(stage, out, version, tag, source_date_epoch()), stage)]
    for wheel, root in wheels:
        size = wheel.stat().st_size
        unpacked = sum(p.stat().st_size for p in root.rglob("*") if p.is_file())
        print(f"wheel: {wheel}")
        print(f"size: {size / 2**20:.1f} MiB (unpacked {unpacked / 2**20:.1f} MiB)")
    print("DLLs: " + ", ".join(sorted(p.relative_to(package).as_posix() for p in placed.values())))
    return 0


if __name__ == "__main__":
    sys.exit(main())
