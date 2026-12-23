"""Scenes, the files they read, images, the caches, the OpenColorIO config and
messages in a folder whose name has characters outside ASCII, some of them
outside the Windows code page, which is the one of this Python: exactly the
images of a folder with a plain name."""

from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

import numpy as np
import pytest

import prismrt as prism

from conftest import SOURCE

sys.path.insert(0, str(SOURCE / "tests/unit/cli"))
from non_ascii_folders import COLOR_CONFIG, NAMES, make_scenes  # noqa: E402

SCENES = {"usd": "scene.usda", "gltf": "scene.gltf", "obj": "textured.obj"}


@pytest.fixture(scope="module")
def folder_renderer(tmp_path_factory):
    """The process's first renderer, whose cache folder every other one shares."""
    folder = tmp_path_factory.mktemp("renderer") / NAMES[1]
    folder.mkdir()
    (folder / "config.ocio").write_text(COLOR_CONFIG, encoding="utf-8")
    yield prism.Renderer(cache_directory=folder / "cache", color_config=str(folder / "config.ocio"),
                         disable_vulkan=True, log=False)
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


def test_errors_name_the_file(folder_renderer, tmp_path):
    for loader, file in ((prism.gltf, "missing.gltf"), (prism.obj, "missing.obj")):
        with pytest.raises(prism.NotFoundError, match=NAMES[1]):
            loader.load(folder_renderer.create_scene(), tmp_path / NAMES[1] / file)


def run_python(program, code, *arguments, **environment):
    result = subprocess.run([str(program), "-c", code, *map(str, arguments)], capture_output=True, encoding="utf-8",
                            errors="backslashreplace", env={**os.environ, **environment,
                                                            "PYTHONPATH": os.environ.get("PRISM_TEST_PXR", "")})
    assert result.returncode == 0, result.stdout + result.stderr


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
assert Usd.Stage.Open(sys.argv[1]).GetPrimAtPath("/World/Looks/Emitter").GetChildren()
"""


@pytest.mark.skipif(sys.platform != "win32", reason="the Python of the Windows package's launchers")
def test_package_python_opens_every_reference(tmp_path):
    """Its code page is UTF-8, so OpenUSD's own functions open the MaterialX documents a stage references."""
    make_scenes(tmp_path / NAMES[1], SOURCE)
    run_python(Path(os.environ["PRISM_TEST_PACKAGE"]) / "prism_python.exe", LAUNCHER,
               tmp_path / NAMES[1] / "scene.usda", PYTHONHOME=sys.base_prefix,
               PATH=sys.base_prefix + os.pathsep + os.environ["PATH"])
