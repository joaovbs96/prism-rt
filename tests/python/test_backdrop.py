"""The studio backdrop (docs/backdrop.md): prismrt.render_backdrop
matches PrismRT --backdrop bit for bit for a glTF, an OBJ and a USD file (CPU,
fixed seed and sample count, no adaptive sampling), and add_backdrop's names,
bounds, removal and errors."""

from __future__ import annotations

import os
import subprocess

import numpy as np
import pytest

import prismrt as prism

CLI = os.environ.get("PRISM_TEST_CLI")
COMPARE = os.environ.get("PRISM_TEST_COMPARE")
GLTF = "tests/gltf/features.gltf"
CASES = [(GLTF, "light", 0), ("tests/obj/pbr.obj", "dark", 0), ("tests/hydra/fixtures/backdrop.usda", "light", 0),
         (GLTF, "dark", 135), (GLTF, "light", 0, "wall")]


@pytest.mark.skipif(not CLI or not COMPARE, reason="needs PRISM_TEST_CLI and PRISM_TEST_COMPARE (CTest)")
@pytest.mark.parametrize("scene,style,azimuth,shape", [(*case, *(("cyclorama",) if len(case) == 3 else ())) for case in CASES])
def test_backdrop_matches_cli(scene, style, azimuth, shape, source_dir, output_dir):
    if scene.endswith(".usda"):
        pytest.importorskip("prismrt.usd")
    width, height, samples, seed = 96, 64, 8, 5
    stem = os.path.splitext(os.path.basename(scene))[0] + f"_{azimuth}" + ("" if shape == "cyclorama" else f"_{shape}")
    cli_output = output_dir / f"backdrop_{stem}_cli.exr"
    python_output = output_dir / f"backdrop_{stem}_python.exr"
    for path in (cli_output, python_output):
        path.unlink(missing_ok=True)
    command = [CLI, "--scene", str(source_dir / scene), "--backdrop", style, "--width", str(width), "--height",
               str(height), "--spp", str(samples), "--adaptive-threshold", "0", "--seed", str(seed), "--device", "cpu",
               "--backdrop-azimuth", str(azimuth), "--backdrop-shape", shape, "--output", str(cli_output)]
    completed = subprocess.run(command, capture_output=True, text=True, timeout=600)
    assert completed.returncode == 0, completed.stdout + completed.stderr
    assert f"Backdrop: {style}" in completed.stdout

    renderer = prism.Renderer(disable_vulkan=True)
    result = prism.render_backdrop(source_dir / scene, style, width=width, height=height, samples=samples, seed=seed,
                                   azimuth=azimuth, shape=shape,
                                   adaptive_threshold=0.0, device="cpu", allow_fallback=False, renderer=renderer)
    assert result.write(str(python_output), renderer._native) == []
    compared = subprocess.run([COMPARE, str(cli_output), str(python_output), "--exact"], capture_output=True,
                              text=True, timeout=120)
    assert compared.returncode == 0, compared.stdout + compared.stderr
    pixels = np.asarray(result.aovs["color"])
    assert pixels.shape == (height, width, 4) and np.isfinite(pixels).all() and pixels.max() > 0


def test_add_backdrop(renderer, source_dir):
    scene = renderer.create_scene()
    assert prism.scene_bounds(scene) is None
    with pytest.raises(prism.InvalidArgumentError):
        prism.add_backdrop(scene)
    prism.gltf.load(scene, source_dir / GLTF)
    low, high = prism.scene_bounds(scene)
    assert all(a < b for a, b in zip(low, high))
    with pytest.raises(prism.InvalidArgumentError, match="backdrop style"):
        prism.add_backdrop(scene, "grey")
    with pytest.raises(prism.InvalidArgumentError, match="up axis"):
        prism.add_backdrop(scene, up_axis="x")
    with pytest.raises(prism.InvalidArgumentError, match="backdrop shape"):
        prism.add_backdrop(scene, shape="curved")
    with pytest.raises(prism.InvalidArgumentError, match="light bounce"):
        prism.add_backdrop(scene, light_bounce="grey")

    backdrop = prism.add_backdrop(scene, "dark", aspect_ratio=2.0)
    assert backdrop.style == "dark" and backdrop.up_axis == "y" and backdrop.azimuth == 0.0
    assert backdrop.shape == "cyclorama"
    assert backdrop.bounds == (low, high)
    for name in ("backdrop", "backdrop.instance", "backdrop.material", "backdrop.key", "backdrop.dome",
                 "backdrop.camera"):
        assert name in scene, name
    assert prism.scene_bounds(scene) == (low, high), "the backdrop is not part of the bounds"
    camera = backdrop.camera
    assert abs(camera.horizontal_aperture / camera.vertical_aperture - 2.0) < 1e-4
    with pytest.raises(prism.InvalidArgumentError):
        prism.add_backdrop(scene, name="second")
    assert scene.commit().lights == 1

    prism.remove_backdrop(scene, backdrop)
    for name in ("backdrop", "backdrop.key", "backdrop.camera"):
        assert name not in scene, name
    scene.commit()
    # Explicit bounds, without the backdrop's dome.
    again = prism.add_backdrop(scene, bounds=((0, 0, 0), (1, 2, 3)), up_axis="z", dome=False, azimuth=30)
    assert again.azimuth == 30.0
    assert again.bounds == ((0.0, 0.0, 0.0), (1.0, 2.0, 3.0)) and "backdrop.dome" not in scene
    scene.commit()
    prism.remove_backdrop(scene, again)
    walled = prism.add_backdrop(scene, shape="Wall")
    assert walled.shape == "wall"
    prism.remove_backdrop(scene, walled)
    for bounce in ("color", "neutral"):
        bounced = prism.add_backdrop(scene, light_bounce=bounce)
        assert bounced.light_bounce == bounce
        prism.remove_backdrop(scene, bounced)
    # A camera behind the wall's side (Z up: +Y): the open side turns to it, then the azimuth.
    facing = prism.add_backdrop(scene, bounds=((0, 0, 0), (1, 2, 3)), up_axis="z", azimuth=30, facing=(0.5, 50, 1))
    assert facing.azimuth == 210.0
