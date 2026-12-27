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


# A script with a loop of renders, each on a Vulkan device of its own: the same
# GPU every time. NVIDIA's Linux driver stopped loading after some twenty of
# them, and another driver took its place (vulkan_device.cpp, KeepDriverLoaded).
# A new process, so that its first device loads the driver.
MANY_DEVICES = """
import sys
sys.path.insert(0, sys.argv[1])
from conftest import quad_scene
import prismrt as prism
renderer = prism.Renderer(working_space="lin_rec709")
scene = quad_scene(renderer)
scene.commit()
names = []
for _ in range(40):
    session = renderer.create_session(scene, device="vulkan", allow_fallback=False, width=32, height=24,
                                      camera="camera", samples=1, adaptive_threshold=0.0)
    names.append(session.device.name)
    assert names[-1] == names[0], f"device {len(names)} is {names[-1]}, not {names[0]}"
    session.render()
    del session
"""


@pytest.mark.skipif(not sys.platform.startswith("linux"), reason="only NVIDIA's Linux driver has the fault")
def test_many_devices_in_one_process():
    if os.environ.get("PRISM_DISABLE_VULKAN"):
        pytest.skip("PRISM_DISABLE_VULKAN is set")
    if not any(d.kind == prism.DeviceKind.Vulkan and d.hardware_ray_tracing for d in prism.Renderer().devices()):
        pytest.skip("no Vulkan device, or only a CPU implementation")
    # Each device goes before the next one comes, so that the driver is closed in between.
    result = subprocess.run([sys.executable, "-c", MANY_DEVICES, os.path.dirname(__file__)], capture_output=True,
                            text=True, timeout=300, env={**os.environ, "PRISM_GPU_BACKGROUND_TEARDOWN": "0"})
    assert result.returncode == 0, result.stdout[-2000:] + result.stderr[-2000:]
