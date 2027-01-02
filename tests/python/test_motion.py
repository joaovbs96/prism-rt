"""Motion blur from Python (docs/motion_blur.md, docs/python.md): the shutter
(RenderSettings.shutter, CameraDesc.shutter), sampled transforms and points,
the capabilities, and the USD loader's shutter. CPU only."""

from __future__ import annotations

import numpy as np
import pytest

import prismrt as prism

from conftest import cpu_session


def emissive_quad(renderer, transform=None, points=None):
    """A unit emissive quad (sampled transform or points) seen by an
    orthographic camera over [-1, 1]^2."""
    scene = renderer.create_scene()
    if points is None:
        points = np.array([[-0.25, -0.25, 0], [0.25, -0.25, 0], [0.25, 0.25, 0], [-0.25, 0.25, 0]], np.float32)
    scene.add_mesh(points, indices=np.array([0, 1, 2, 3], np.int32), counts=np.array([4], np.int32), name="quad")
    scene.add_material(emissive=(1, 1, 1), name="light")
    scene.add_instance("quad", transform=transform, materials=["light"], name="quad_instance")
    scene.add_camera(camera_to_world=prism.translate(0, 0, 5), projection="orthographic", horizontal_aperture=20,
                     vertical_aperture=20, near_clip=0.1, far_clip=100, name="camera")
    return scene


def color(renderer, scene, **settings):
    scene.commit()
    options = dict(width=32, height=32, samples=64, max_depth=2)
    options.update(settings)
    return np.array(cpu_session(renderer, scene, **options).render().aovs["color"])[..., :3]


def test_capabilities_and_fields(renderer):
    assert renderer.capabilities().motion_blur
    assert [d.motion_blur for d in renderer.devices() if d.kind == prism.DeviceKind.Cpu] == [True]
    camera = prism.CameraDesc()
    assert camera.shutter is None
    camera.shutter = prism.Shutter(open=-0.25, close=0.25)
    assert camera.shutter.close == 0.25
    assert prism.RenderSettings().shutter.open == 0 and prism.RenderSettings().shutter.close == 0


def test_sampled_transform_blurs(renderer):
    moving = [(0.0, prism.translate(-0.5, 0, 0)), (1.0, prism.translate(0.5, 0, 0))]
    still = color(renderer, emissive_quad(renderer, prism.translate(-0.5, 0, 0)))
    # A closed shutter renders the frame time's instant, bit for bit.
    closed = color(renderer, emissive_quad(renderer, moving))
    assert np.array_equal(closed, still)
    # An open one blurs and keeps the energy.
    blurred = color(renderer, emissive_quad(renderer, moving), shutter=prism.Shutter(open=0, close=1))
    assert not np.array_equal(blurred, still)
    assert (blurred.sum(axis=2) > 0.01).sum() > (still.sum(axis=2) > 0.01).sum()
    assert abs(blurred.sum() / still.sum() - 1) < 0.02
    # The camera's own shutter overrides the settings'.
    scene = emissive_quad(renderer, moving)
    scene.update_camera("camera", shutter=prism.Shutter(open=0, close=1))
    assert np.array_equal(color(renderer, scene), blurred)


def test_sampled_points_deform(renderer):
    small = np.array([[-0.1, -0.25, 0], [0.1, -0.25, 0], [0.1, 0.25, 0], [-0.1, 0.25, 0]], np.float32)
    wide = np.array([[-0.5, -0.25, 0], [0.5, -0.25, 0], [0.5, 0.25, 0], [-0.5, 0.25, 0]], np.float32)
    scene = emissive_quad(renderer, points=[(0.0, small), (1.0, wide)])
    deformed = color(renderer, scene, shutter=prism.Shutter(open=0, close=1), samples=256)
    area = deformed[..., 0].sum() * (2.0 / 32) ** 2
    assert abs(area - 0.6 * 0.5) < 0.01   # the mean of 0.2 and 1.0 wide, 0.5 high


def test_sampled_normals_deform(renderer):
    """A white quad under a light along its first normal: it darkens as its normals turn away."""
    quad = np.array([[-2, -2, 0], [2, -2, 0], [2, 2, 0], [-2, 2, 0]], np.float32)
    facing, turned = np.array([0, 0, 1], np.float32), np.array([0.96, 0, 0.28], np.float32)

    def brightness(**fields):
        scene = renderer.create_scene()
        scene.add_mesh([(0.0, quad), (1.0, quad)], indices=np.array([0, 1, 2, 3], np.int32),
                       counts=np.array([4], np.int32), normals=np.tile(facing, (4, 1)), name="quad", **fields)
        scene.add_instance("quad", name="quad_instance")
        scene.add_light("distant", intensity=1, name="light")
        scene.add_camera(camera_to_world=prism.translate(0, 0, 5), projection="orthographic", horizontal_aperture=20,
                         vertical_aperture=20, near_clip=0.1, far_clip=100, name="camera")
        return color(renderer, scene, shutter=prism.Shutter(open=0, close=1), samples=256).mean()

    samples = [(0.0, np.tile(facing, (4, 1))), (1.0, np.tile(turned, (4, 1)))]
    times = np.linspace(0, 1, 1001)[:, None]
    normals = facing * (1 - times) + turned * times
    expected = (normals[:, 2] / np.linalg.norm(normals, axis=1)).mean()
    assert abs(brightness(normal_samples=samples) / brightness() - expected) < 0.01
    # As many normals at every time as at the frame time.
    with pytest.raises(prism.InvalidArgumentError):
        brightness(normal_samples=[(0.0, facing[None]), (1.0, turned[None])])


def test_usd_loader_shutter(renderer, source_dir):
    usd = pytest.importorskip("prismrt.usd")
    fixture = source_dir / "tests" / "hydra" / "fixtures"
    camera = usd.load_camera(fixture / "motion_camera.usda", "/World/Camera", time=1, shutter=(-0.25, 0.25))
    assert camera.shutter.open == -0.25 and len(camera.camera_to_world) > 1
    assert len(usd.load_camera(fixture / "motion_camera.usda", "/World/Camera", time=1).camera_to_world) == 1

    def render(path, time=1, **load):
        scene = renderer.create_scene()
        usd.load(scene, path, time=time, **load)
        return color(renderer, scene, camera="/World/Camera", samples=8)

    static = render(fixture / "motion_transform_static.usda")
    # At a time without a shutter, motion is read over the camera's authored
    # shutter, as the CLI's --time renders it.
    assert not np.array_equal(render(fixture / "motion_transform.usda"), static)
    # With one, moving prims are time-sampled and blur (the camera's shutter).
    assert not np.array_equal(render(fixture / "motion_transform.usda", shutter=(0, 0.5)), static)
