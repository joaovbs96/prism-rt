"""Scenes, the files they read, volumes, images, the caches, the OpenColorIO config and
messages in a folder whose name has characters outside ASCII, some of them
outside the Windows code page, which is the one of this Python: exactly the
images of a folder with a plain name."""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
from pathlib import Path

import numpy as np
import pytest

import prismrt as prism

from conftest import SOURCE

sys.path.insert(0, str(SOURCE / "tests/unit/cli"))
from non_ascii_folders import NAMES, make_scenes, write_color_config  # noqa: E402

SCENES = {"usd": "scene.usda", "gltf": "scene.gltf", "obj": "textured.obj"}
VOLUMES = Path(os.environ.get("PRISM_TEST_PACKAGE", "")).parent / "volume_fixture"


@pytest.fixture(scope="module")
def folder_renderer(tmp_path_factory):
    """The process's first renderer, whose cache folder every other one shares."""
    folder = tmp_path_factory.mktemp("renderer") / NAMES[1]
    folder.mkdir()
    yield prism.Renderer(cache_directory=folder / "cache", color_config=write_color_config(folder), disable_vulkan=True,
                         log=False)
    assert any(path.is_file() for path in (folder / "cache").rglob("*.exr")), "no texture in the cache folder"


@pytest.mark.parametrize("kind", SCENES)
def test_scene_and_image(kind, folder_renderer, tmp_path):
    if kind == "usd":
        pytest.importorskip("pxr.Usd", reason="the build's USD Python bindings (pxr) are not importable")
    loader = pytest.importorskip(f"prismrt.{kind}")
    images = []
    for name in reversed(NAMES):
        folder = tmp_path / name
        make_scenes(folder, SOURCE)
        # Only the OBJ scene has no other light.
        scene = folder_renderer.create_scene(default_dome_texture=str(folder / name / "dome_orientation.hdr"))
        loader.load(scene, folder / SCENES[kind])
        camera = "/World/Camera"
        if kind != "usd":
            camera = "camera"
            if kind == "gltf":
                scene.add_environment(color=(0.5, 0.5, 0.5), name="sky")
            scene.add_camera(camera_to_world=prism.translate(0, 0, 6), focal_length=35, near_clip=0.1, far_clip=100,
                             name=camera)
        scene.commit()
        problems = [d.message for d in scene.diagnostics() if d.level != prism.DiagnosticLevel.Info]
        assert not problems
        result = folder_renderer.create_session(scene, device="cpu", allow_fallback=False, width=48, height=48,
                                                camera=camera, samples=4, adaptive_threshold=0.0).render()
        prism.io.write(folder / "image.exr", result, folder_renderer)
        assert (folder / "image.exr").is_file()
        images.append(np.array(result.aovs["color"]))
    assert np.array_equal(*images)


SMOKE = """<?xml version="1.0"?>
<materialx version="1.39">
  <absorption_vdf name="Vdf" type="VDF">
    <input name="absorption" type="vector3" value="0.5, 1, 1.5" />
  </absorption_vdf>
  <volume name="Shader" type="volumeshader">
    <input name="vdf" type="VDF" nodename="Vdf" />
  </volume>
  <volumematerial name="Smoke" type="material">
    <input name="volumeshader" type="volumeshader" nodename="Shader" />
  </volumematerial>
</materialx>"""


@pytest.mark.skipif(not (VOLUMES / "volume_material.usda").exists(),
                    reason="needs the volume fixture (CTest, PRISM_ENABLE_OPENVDB)")
@pytest.mark.parametrize("kind", ["usd", "scene"])
def test_volume(kind, folder_renderer, tmp_path):
    """An OpenVDB file and a volume material's document, from a stage and through the scene."""
    images = []
    for name in reversed(NAMES):
        folder = tmp_path / name
        folder.mkdir()
        shutil.copy(VOLUMES / "volume_cloud.vdb", folder / f"{name}.vdb")
        scene = folder_renderer.create_scene()
        if kind == "usd":
            loader = pytest.importorskip("prismrt.usd")
            text = (VOLUMES / "volume_material.usda").read_text(encoding="utf-8")
            (folder / "scene.usda").write_text(text.replace("volume_cloud.vdb", f"{name}.vdb"), encoding="utf-8")
            assert loader.load(scene, folder / "scene.usda").volumes == 1
        else:
            (folder / f"{name}.mtlx").write_text(SMOKE, encoding="utf-8")
            scene.add_environment(color=(0.5, 0.5, 0.5))
            scene.add_material(mtlx_file=folder / f"{name}.mtlx", name="smoke")
            scene.add_volume(str(folder / f"{name}.vdb"), name="cloud")
            scene.add_instance("cloud", materials=["smoke"])
        scene.commit()
        problems = [d.message for d in scene.diagnostics() if d.level != prism.DiagnosticLevel.Info]
        assert not problems
        camera = prism.Camera.look_at((0, 0, 6), (0, 0, 0), vertical_fov=40, aspect=1.0)
        result = folder_renderer.create_session(scene, device="cpu", allow_fallback=False, width=32, height=32,
                                                camera=camera, samples=4, adaptive_threshold=0.0).render()
        images.append(np.array(result.aovs["color"]))
    assert np.array_equal(*images)
    assert images[0].std() > 0.01  # the volume is in the image


def test_errors_name_the_file(folder_renderer, tmp_path):
    for loader, file in ((prism.gltf, "missing.gltf"), (prism.obj, "missing.obj")):
        with pytest.raises(prism.NotFoundError, match=NAMES[1]):
            loader.load(folder_renderer.create_scene(), tmp_path / NAMES[1] / file)


def run_python(program, code, *arguments, **environment):
    result = subprocess.run([str(program), "-c", code, *map(str, arguments)], capture_output=True, encoding="utf-8",
                            errors="backslashreplace", env={**os.environ, **environment,
                                                            "PYTHONPATH": os.environ.get("PRISM_TEST_PXR", "")})
    assert result.returncode == 0, result.stdout + result.stderr


LIBRARY = """<?xml version="1.0"?>
<materialx version="1.39">
  <nodedef name="ND_in_a_folder" node="in_a_folder">
    <output name="out" type="float" value="0" />
  </nodedef>
</materialx>"""

REGISTRY = """
import sys
sys.path.insert(0, sys.argv[1])
import prismrt as prism
import prismrt.usd
prism.usd.load(prism.Renderer(disable_vulkan=True, log=False).create_scene(), sys.argv[2])
from pxr import Sdr
assert Sdr.Registry().GetShaderNodeByIdentifier("ND_in_a_folder")
"""


def test_materialx_libraries_of_usd(tmp_path):
    """OpenUSD's shader registry reads the libraries, here for a stage that references no MaterialX document."""
    pytest.importorskip("pxr.Sdr", reason="the build's USD Python bindings (pxr) are not importable")
    folder = tmp_path / "Bibliothek \u00e9"
    folder.mkdir()
    (folder / "library.mtlx").write_text(LIBRARY, encoding="utf-8")
    path = str(folder)
    if sys.platform == "win32":  # OpenUSD takes the variable's bytes in the system's code page for UTF-8
        path = path.encode("utf-8").decode("mbcs")
    run_python(sys.executable, REGISTRY, os.environ["PRISM_TEST_PACKAGE"], SOURCE / "assets/scenes/CornellBox.usda",
               PXR_MTLX_PLUGIN_SEARCH_PATHS=path, PRISM_CACHE_DIR=str(tmp_path / "cache"))


HOST = """
import sys
from pxr import Sdf, Usd, UsdAppUtils, UsdGeom
stage = Usd.Stage.Open(sys.argv[1])
stage.SetEditTarget(stage.GetSessionLayer())
settings = stage.DefinePrim("/Settings", "RenderSettings")
for name, value in (("samples", 4), ("seed", 0), ("adaptiveThreshold", 0.0)):
    kind = Sdf.ValueTypeNames.Float if isinstance(value, float) else Sdf.ValueTypeNames.Int
    settings.CreateAttribute("prism:sampling:" + name, kind).Set(value)
recorder = UsdAppUtils.FrameRecorder(UsdAppUtils.rendererArgs.GetPluginIdFromArgument("PrismRT"), False)
recorder.SetActiveRenderSettingsPrimPath("/Settings")
recorder.SetImageWidth(48)
recorder.SetColorCorrectionMode("disabled")
assert recorder.Record(stage, UsdGeom.Camera(stage.GetPrimAtPath("/World/Camera")), Usd.TimeCode.Default(), sys.argv[2])
"""


@pytest.mark.skipif(sys.platform != "win32", reason="elsewhere every host has UTF-8 file names")
def test_hydra_in_a_host(tmp_path):
    """The delegate in a host with the system's code page: UDIM tiles and the caches."""
    for name in NAMES:
        folder = tmp_path / name
        make_scenes(folder, SOURCE)
        run_python(sys.executable, HOST, folder / name / "udim_tiles.usda", folder / "image.exr",
                   PRISM_CACHE_DIR=str(folder / "cache"), PRISM_DEVICE="cpu")
        assert any(path.is_file() for path in (folder / "cache").rglob("*.exr"))
    result = subprocess.run([os.environ["PRISM_TEST_COMPARE"], *(str(tmp_path / n / "image.exr") for n in NAMES),
                             "--exact"], capture_output=True, encoding="utf-8")
    assert result.returncode == 0, result.stdout + result.stderr


LAUNCHER = """
import ctypes, sys
from pxr import Usd
assert ctypes.windll.kernel32.GetACP() == 65001
stage = Usd.Stage.Open(sys.argv[1])
assert stage.GetPrimAtPath("/World/Looks/Emitter").GetChildren()
"""


@pytest.mark.skipif(sys.platform != "win32", reason="the Python of the Windows package's launchers")
def test_package_python_opens_every_reference(tmp_path):
    """Its code page is UTF-8, so OpenUSD's own functions open the MaterialX documents a stage references."""
    make_scenes(tmp_path / NAMES[1], SOURCE)
    run_python(Path(os.environ["PRISM_TEST_PACKAGE"]) / "prism_python.exe", LAUNCHER,
               tmp_path / NAMES[1] / "scene.usda", PYTHONHOME=sys.base_prefix,
               PATH=sys.base_prefix + os.pathsep + os.environ["PATH"])
