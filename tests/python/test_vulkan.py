"""A render on the Vulkan device from Python (CTest label gpu, RESOURCE_LOCK
gpu): a small scene with allow_fallback=False, against the CPU's image within
the noise of 64 samples. Skipped without a Vulkan device."""

from __future__ import annotations

import os
import subprocess
import sys

import numpy as np
import pytest

import prismrt as prism
from conftest import quad_scene


def test_vulkan_render_matches_cpu():
    if os.environ.get("PRISM_DISABLE_VULKAN"):
        pytest.skip("PRISM_DISABLE_VULKAN is set")
    renderer = prism.Renderer(working_space="lin_rec709")
    if not any(d.kind == prism.DeviceKind.Vulkan for d in renderer.devices()):
        pytest.skip("no Vulkan device")
    scene = quad_scene(renderer)
    scene.commit()
    images = {}
    for device in ("cpu", "vulkan"):
        session = renderer.create_session(scene, device=device, allow_fallback=False, width=32, height=24,
                                          camera="camera", samples=64, adaptive_threshold=0.0)
        assert session.device.kind.name.lower() == device and session.device_note == ""
        images[device] = np.asarray(session.render().aovs["color"]).copy()
        del session
    cpu, gpu = images["cpu"], images["vulkan"]
    assert np.isfinite(gpu).all() and gpu.max() > 0
    assert abs(gpu.mean() - cpu.mean()) < 0.05 * cpu.mean()


# A chosen device whose only pass fails: an error, not a black image. A new
# process, since each hook fails the first submission of its process. While the
# GPU prepares, the CPU's preview could take that pass: it is off.
FAILED_PASS = """
import sys
sys.path.insert(0, sys.argv[1])
from conftest import quad_scene
import prismrt as prism
renderer = prism.Renderer(working_space="lin_rec709")
scene = quad_scene(renderer)
scene.commit()
progressive = prism.ProgressiveOptions()
progressive.preview_enabled = False
progressive.gpu_preparation_preview = False
session = renderer.create_session(scene, device="vulkan", allow_fallback=False, width=32, height=24, camera="camera",
                                  samples=1, adaptive_threshold=0.0, progressive=progressive)
session.start()
try:
    print("ended:", session.wait(120).state)
except Exception as error:
    print("error:", error)
"""


@pytest.mark.parametrize("hook, message", [("PRISM_GPU_SIMULATE_DEVICE_LOST", "device lost"),
                                           ("PRISM_GPU_SIMULATE_TIMEOUT", "did not finish a submission")])
def test_failed_only_pass(hook, message):
    if os.environ.get("PRISM_DISABLE_VULKAN"):
        pytest.skip("PRISM_DISABLE_VULKAN is set")
    if not any(d.kind == prism.DeviceKind.Vulkan for d in prism.Renderer().devices()):
        pytest.skip("no Vulkan device")
    completed = subprocess.run([sys.executable, "-c", FAILED_PASS, os.path.dirname(__file__)], capture_output=True,
                               text=True, timeout=180, env={**os.environ, hook: "1"})
    result = [line for line in completed.stdout.splitlines() if line.startswith(("ended:", "error:"))]
    log = completed.stdout + completed.stderr
    assert len(result) == 1 and result[0].startswith("error:") and message in result[0], log


def test_prepared_device_gives_the_same_image():
    if os.environ.get("PRISM_DISABLE_VULKAN"):
        pytest.skip("PRISM_DISABLE_VULKAN is set")
    images = []
    for prepared in (False, True):
        renderer = prism.Renderer(working_space="lin_rec709")
        if not any(d.kind == prism.DeviceKind.Vulkan for d in renderer.devices()):
            pytest.skip("no Vulkan device")
        if prepared:
            renderer.prepare_device("vulkan", samples=16)
        scene = quad_scene(renderer)
        scene.commit()
        session = renderer.create_session(scene, device="vulkan", allow_fallback=False, width=32, height=24,
                                          camera="camera", samples=16, adaptive_threshold=0.0)
        images.append(np.asarray(session.render().aovs["color"]).copy())
    assert np.array_equal(*images)
