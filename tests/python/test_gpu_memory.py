"""A GPU device out of memory, through the session API (CTest label gpu,
RESOURCE_LOCK gpu), with the test hooks PRISM_TEST_GPU_ALLOCATION_FAILURE and
PRISM_TEST_GPU_MEMORY_BUDGET_MIB: a scene that does not fit fails the render
with OutOfMemoryError when the device is required, and renders on the CPU when
fallback is allowed; a GPU denoiser out of memory keeps the render and
denoises on the CPU, as PRISM_GPU_DENOISER=cpu would. The device is
PRISM_TEST_GPU_DEVICE (metal or vulkan); skipped without it."""

from __future__ import annotations

import os

import numpy as np
import pytest

import prismrt as prism
from conftest import quad_scene

DEVICE = os.environ.get("PRISM_TEST_GPU_DEVICE", "metal")


def _session(renderer, scene, **options):
    settings = dict(device=DEVICE, allow_fallback=False, width=32, height=24, camera="camera", samples=4,
                    adaptive_threshold=0.0)
    settings.update(options)
    return renderer.create_session(scene, **settings)


@pytest.fixture
def setup():
    renderer = prism.Renderer(working_space="lin_rec709")
    if not any(d.kind.name.lower() == DEVICE for d in renderer.devices()):
        pytest.skip(f"no {DEVICE} device")
    scene = quad_scene(renderer)
    scene.commit()
    return renderer, scene


@pytest.mark.parametrize("hook, value", [("PRISM_TEST_GPU_ALLOCATION_FAILURE", "scene"),
                                         ("PRISM_TEST_GPU_ALLOCATION_FAILURE", "structure"),
                                         ("PRISM_TEST_GPU_MEMORY_BUDGET_MIB", "0")])
def test_scene_out_of_memory(setup, monkeypatch, hook, value):
    renderer, scene = setup
    monkeypatch.setenv(hook, value)
    with pytest.raises(prism.OutOfMemoryError, match="out of device memory"):
        _session(renderer, scene).render()
    # With fallback allowed, the CPU renders the scene.
    result = _session(renderer, scene, allow_fallback=True).render()
    color = np.asarray(result.aovs["color"])
    assert np.isfinite(color).all() and color.max() > 0


def test_denoiser_out_of_memory_denoises_on_the_cpu(setup, monkeypatch):
    renderer, scene = setup
    monkeypatch.setenv("PRISM_GPU_DENOISER", "cpu")
    expected = _session(renderer, scene, denoise=True, aovs=["color", "denoised"]).render()
    monkeypatch.delenv("PRISM_GPU_DENOISER")
    monkeypatch.setenv("PRISM_TEST_GPU_ALLOCATION_FAILURE", "denoise")
    result = _session(renderer, scene, denoise=True, aovs=["color", "denoised"]).render()
    assert result.denoiser == expected.denoiser and "CPU" in result.denoiser
    assert np.array_equal(np.asarray(result.aovs["denoised"]), np.asarray(expected.aovs["denoised"]))
