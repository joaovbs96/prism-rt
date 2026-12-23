"""A scene that does not fit in the GPU's memory, through the session API
(CTest label gpu, RESOURCE_LOCK gpu): OutOfMemoryError from the device that
was asked for, the CPU's image when fallback is allowed. No memory is taken:
PRISM_GPU_SIMULATE_ALLOCATION_FAILURE=<n> fails the n-th GPU allocation and
every later one, PRISM_GPU_FREE_MEMORY_MIB lowers the free memory a scene is
checked against. Also a submission that fails while the GPU stays in use.
PRISM_TEST_GPU_DEVICE names the device (vulkan or metal)."""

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


def gpu_session(renderer, scene, progressive=None, **options) -> prism.Session:
    scene.commit()
    # While the GPU prepares, the CPU's preview could take its passes: it is off.
    progressive = progressive or prism.ProgressiveOptions()
    progressive.gpu_preparation_preview = False
    settings = dict(device=DEVICE, allow_fallback=False, width=32, height=24, camera="camera", samples=4,
                    adaptive_threshold=0.0, progressive=progressive)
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


def moving_scene(renderer):
    scene = quad_scene(renderer)
    scene.add_instance("quad", transform=[(0.0, prism.translate(-1, 0, 1)), (1.0, prism.translate(1, 0, 1))],
                       materials=["red"], name="moving")
    return scene


@pytest.mark.parametrize("progressive", [False, True])
def test_motion_blur(renderer, monkeypatch, progressive):
    session = gpu_session(renderer, moving_scene(renderer))
    render(session, progressive)
    # The render buffers are there: the blurring render's own scene buffers fail.
    monkeypatch.setenv(FAILURE, "1")
    session.set_settings(shutter=prism.Shutter(open=0, close=1))  # restarts a progressive render
    with pytest.raises(prism.OutOfMemoryError, match="shutter time: out of device memory"):
        session.wait(120) if progressive else session.render()


@pytest.mark.parametrize("samples", [2, 4])
def test_motion_blur_fallback(renderer, monkeypatch, samples):
    # Without a preview the first pass meets the shortage: it is no sample, the CPU renders them all.
    progressive = prism.ProgressiveOptions()
    progressive.preview_enabled = False
    images = []
    for device in ("cpu", DEVICE):
        session = gpu_session(renderer, moving_scene(renderer), device=device, allow_fallback=True, samples=samples,
                              progressive=progressive)
        render(session, True)
        if device != "cpu":
            monkeypatch.setenv(FAILURE, "1")
        session.set_settings(shutter=prism.Shutter(open=0, close=1))
        assert session.wait(120).samples == samples
        images.append(np.array(session.aov("color"))[..., :3])
    assert "out of device memory" in session.device_note
    assert images[1].mean() == pytest.approx(images[0].mean(), rel=1e-4)
    np.testing.assert_array_equal(images[1], images[0])


@pytest.mark.parametrize("allow_fallback", [False, True])
@pytest.mark.parametrize("submission", [1, 2, 3, 5])
def test_failed_submission(renderer, monkeypatch, submission, allow_fallback):
    # The GPU could fail it for ever: an error, not a black sample. A new start renders.
    progressive = prism.ProgressiveOptions()
    progressive.preview_enabled = False
    session = gpu_session(renderer, quad_scene(renderer), allow_fallback=allow_fallback, samples=8,
                          progressive=progressive)
    render(session, True)
    expected = np.array(session.aov("color"))
    monkeypatch.setenv("PRISM_GPU_SIMULATE_SUBMISSION_FAILURE", str(submission))
    session.restart()
    with pytest.raises(RuntimeError, match="simulated submission failure"):
        session.wait(120)
    assert session.status().state == prism.SessionState.Failed and session.status().samples < 5
    monkeypatch.delenv("PRISM_GPU_SIMULATE_SUBMISSION_FAILURE")
    assert render(session, True).samples == 8
    np.testing.assert_array_equal(np.array(session.aov("color")), expected)
