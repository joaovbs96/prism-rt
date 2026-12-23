"""A scene that does not fit in the GPU's memory, through the session API
(CTest label gpu, RESOURCE_LOCK gpu): OutOfMemoryError from the device that
was asked for, the CPU's image when fallback is allowed. No memory is taken:
PRISM_GPU_SIMULATE_ALLOCATION_FAILURE=<n> fails the n-th GPU allocation and
every later one, PRISM_GPU_FREE_MEMORY_MIB lowers the free memory a scene is
checked against. PRISM_TEST_GPU_DEVICE names the device (vulkan or metal)."""

from __future__ import annotations

import os

import numpy as np
import pytest

import prismrt as prism
from conftest import quad_scene

DEVICE = os.environ.get("PRISM_TEST_GPU_DEVICE", "vulkan")
FAILURE = "PRISM_GPU_SIMULATE_ALLOCATION_FAILURE"


@pytest.fixture
def renderer():
    renderer = prism.Renderer(working_space="lin_rec709")
    if not any(d.kind.name.lower() == DEVICE for d in renderer.devices()):
        pytest.skip(f"no {DEVICE} device")
    return renderer


def gpu_session(renderer, scene, **options) -> prism.Session:
    scene.commit()
    settings = dict(device=DEVICE, allow_fallback=False, width=32, height=24, camera="camera", samples=4,
                    adaptive_threshold=0.0)
    settings.update(options)
    return renderer.create_session(scene, **settings)


def render(session, progressive):
    if not progressive:
        return session.render()
    session.start()
    return session.wait(120)


@pytest.mark.parametrize("hook, value", [(FAILURE, "1"), (FAILURE, "12"), ("PRISM_GPU_FREE_MEMORY_MIB", "0")])
def test_scene(renderer, monkeypatch, hook, value):
    scene = quad_scene(renderer)
    monkeypatch.setenv(hook, value)
    with pytest.raises(prism.OutOfMemoryError, match="out of device memory"):
        gpu_session(renderer, scene).render()
    session = gpu_session(renderer, scene, allow_fallback=True)
    color = np.asarray(session.render().aovs["color"])
    assert np.isfinite(color).all() and color.max() > 0
    assert "renders on the CPU device: out of device memory" in session.device_note


@pytest.mark.parametrize("progressive", [False, True])
def test_render_buffers(renderer, monkeypatch, progressive):
    session = gpu_session(renderer, quad_scene(renderer))
    session.prepare()
    monkeypatch.setenv(FAILURE, "1")
    with pytest.raises(prism.OutOfMemoryError, match="out of device memory: cannot allocate a render buffer"):
        render(session, progressive)


@pytest.mark.parametrize("progressive", [False, True])
def test_motion_blur(renderer, monkeypatch, progressive):
    scene = quad_scene(renderer)
    scene.add_instance("quad", transform=[(0.0, prism.translate(-1, 0, 1)), (1.0, prism.translate(1, 0, 1))],
                       materials=["red"], name="moving")
    session = gpu_session(renderer, scene)
    render(session, progressive)
    # The render buffers are there: the blurring render's own scene buffers fail.
    monkeypatch.setenv(FAILURE, "1")
    session.set_settings(shutter=prism.Shutter(open=0, close=1))  # restarts a progressive render
    with pytest.raises(prism.OutOfMemoryError, match="shutter time: out of device memory"):
        session.wait(120) if progressive else session.render()
