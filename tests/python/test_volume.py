"""Volumes through the package: a UsdVol volume loaded from a stage, and
Scene.add_volume (an OpenVDB file, a dense grid). CPU device only."""

from __future__ import annotations

import os
from pathlib import Path

import numpy as np
import pytest

import prismrt as prism

usd = pytest.importorskip("prismrt.usd")

FIXTURE = Path(os.environ.get("PRISM_TEST_PACKAGE", "")).parent / "volume_fixture"
needs_fixture = pytest.mark.skipif(not (FIXTURE / "volume_cloud.usda").exists(),
                                   reason="needs the volume fixture (CTest, PRISM_ENABLE_OPENVDB)")


def render(renderer, scene, camera, size=16):
    scene.commit()
    session = renderer.create_session(scene, device="cpu", allow_fallback=False, width=size, height=size,
                                      camera=camera, samples=4, adaptive_threshold=0.0)
    return session.render().aov("color").numpy()[..., :3]


@needs_fixture
def test_usd_volume_loads_and_renders(renderer):
    path = str(FIXTURE / "volume_cloud.usda")
    scene = renderer.create_scene()
    loaded = usd.load(scene, path)
    assert loaded.volumes == 1 and loaded.renderable_placements >= 2
    image = render(renderer, scene, usd.load_camera(path, "/World/Camera"))
    # A stage with a missing file loads no volume.
    other = renderer.create_scene()
    missing = usd.load(other, str(Path(__file__).resolve().parents[1] / "hydra" / "fixtures" / "volume_missing_file.usda"))
    assert missing.volumes == 0
    assert not np.allclose(image, render(renderer, other, usd.load_camera(path, "/World/Camera")))


@needs_fixture
def test_add_volume_from_file(renderer):
    scene = renderer.create_scene()
    scene.add_environment(color=(0.2, 0.2, 0.2))
    scene.add_light("sphere", transform=prism.translate(2, 3, 4), intensity=300)
    volume = scene.add_volume(str(FIXTURE / "volume_cloud.vdb"), grid_name="density", extinction=(1, 1, 1), name="cloud")
    placed = scene.add_instance("cloud")
    camera = prism.Camera.look_at((0, 0, 5), (0, 0, 0), vertical_fov=40, aspect=1.0)
    with_volume = render(renderer, scene, camera)
    scene.update_volume("cloud", extinction=(0, 0, 0))
    without = render(renderer, scene, camera)
    assert not np.allclose(with_volume, without)
    scene.update_volume("cloud", extinction=(1, 1, 1))
    scene.set_visible(placed, False)
    assert not np.allclose(with_volume, render(renderer, scene, camera))
    scene.remove(placed)
    scene.remove(volume)


def test_add_volume_dense(renderer):
    if not renderer.capabilities().volumes:
        pytest.skip("this build reads no volume grids")
    scene = renderer.create_scene()
    scene.add_environment(color=(0.5, 0.5, 0.5))
    values = np.full((4, 4, 4), 2.0, np.float32)
    scene.add_instance(scene.add_volume(values=values, index_to_object=prism.scale(0.5), albedo=(0, 0, 0)))
    camera = prism.Camera.look_at((0, 0, 5), (1, 1, 1), vertical_fov=30, aspect=1.0)
    image = render(renderer, scene, camera)
    assert image.min() < 0.5  # the slab absorbs the environment behind it
    with pytest.raises(prism.InvalidArgumentError):
        scene.add_volume(values=np.zeros((4, 4), np.float32))


def test_volume_material(renderer):
    if not renderer.capabilities().volumes:
        pytest.skip("this build reads no volume grids")
    def absorbing(density):
        return f"""<?xml version="1.0"?>
<materialx version="1.39">
  <geompropvalue name="Density" type="float">
    <input name="geomprop" type="string" value="density" />
  </geompropvalue>
  <multiply name="Scaled" type="vector3">
    <input name="in1" type="vector3" value="{density}, {density}, {density}" />
    <input name="in2" type="float" nodename="Density" />
  </multiply>
  <absorption_vdf name="Vdf" type="VDF">
    <input name="absorption" type="vector3" nodename="Scaled" />
  </absorption_vdf>
  <volume name="Shader" type="volumeshader">
    <input name="vdf" type="VDF" nodename="Vdf" />
  </volume>
  <volumematerial name="Smoke" type="material">
    <input name="volumeshader" type="volumeshader" nodename="Shader" />
  </volumematerial>
</materialx>"""

    scene = renderer.create_scene()
    scene.add_environment(color=(1, 1, 1))
    values = np.ones((8, 8, 8), np.float32)
    scene.add_material(mtlx_string=absorbing(1.0), name="smoke")
    volume = scene.add_volume(values=values, index_to_object=prism.scale(0.25))
    placed = scene.add_instance(volume, materials=["smoke"])
    # Through the middle of the box: 8 voxels of density along the ray.
    camera = prism.Camera.look_at((0.875, 0.875, 50), (0.875, 0.875, 0), vertical_fov=0.2, aspect=1.0)

    def middle():
        scene.commit()
        session = renderer.create_session(scene, device="cpu", allow_fallback=False, width=8, height=8, camera=camera,
                                          samples=1024, adaptive_threshold=0.0)
        return session.render().aov("color").numpy()[..., :3].mean()

    assert middle() == pytest.approx(np.exp(-2.0), abs=0.01)
    scene.update_material("smoke", document=absorbing(0.25))
    assert middle() == pytest.approx(np.exp(-0.5), abs=0.01)
    scene.set_materials(placed, [])
    assert middle() > np.exp(-0.5)  # the default volume scatters the white environment


def test_add_volume_without_openvdb(renderer):
    # A build without PRISM_ENABLE_OPENVDB says so up front.
    if renderer.capabilities().volumes:
        pytest.skip("this build reads volume grids")
    with pytest.raises(prism.UnsupportedError, match="PRISM_ENABLE_OPENVDB"):
        renderer.create_scene().add_volume(values=np.ones((2, 2, 2), np.float32))
