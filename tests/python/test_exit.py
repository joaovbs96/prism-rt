"""The interpreter exits cleanly while sessions run: the atexit hook cancels
and joins them (docs/python.md). Each case is a fresh Python
process that starts rendering and exits without stopping it."""

from __future__ import annotations

import os
import subprocess
import sys
import textwrap

import pytest

PRELUDE = """
import os, sys, time
sys.path.insert(0, os.environ["PRISM_TEST_PACKAGE_DIR"])
sys.path.insert(0, os.environ["PRISM_TEST_DIR"])
import prismrt as prism
from conftest import cpu_session, quad_scene
renderer = prism.Renderer(working_space="lin_rec709", disable_vulkan=True)
scene = quad_scene(renderer)
scene.commit()
"""

CASES = {
    # A progressive session with a Python callback that keeps being called.
    "progressive_callback": """
session = cpu_session(renderer, scene, samples=1_000_000, adaptive_threshold=0.0)
calls = []
session.start(lambda info: calls.append(info.samples) or True)
while len(calls) < 2:
    time.sleep(0.05)
print("exiting", flush=True)
""",
    # A progressive session without a callback, dropped from Python first.
    "progressive_dropped": """
session = cpu_session(renderer, scene, samples=1_000_000, adaptive_threshold=0.0)
session.start()
time.sleep(0.5)
del session
print("exiting", flush=True)
""",
    # Two sessions of one scene, one paused.
    "two_sessions": """
a = cpu_session(renderer, scene, samples=1_000_000, adaptive_threshold=0.0)
b = cpu_session(renderer, scene, samples=1_000_000, adaptive_threshold=0.0, width=16, height=16)
a.start(lambda info: True)
b.start()
time.sleep(0.5)
b.pause()
print("exiting", flush=True)
""",
    # A session the atexit hook does not stop (taken out of its registry):
    # its thread keeps calling Python until the interpreter finalizes, so the
    # callbacks must stop taking the GIL once the interpreter exits.
    "unstopped_callbacks": """
import prismrt._session
logged = []
renderer = prism.Renderer(working_space="lin_rec709", disable_vulkan=True,
                          log=lambda level, category, message: logged.append(message))
scene = quad_scene(renderer)
scene.commit()
session = cpu_session(renderer, scene, samples=1_000_000, adaptive_threshold=0.0)
prismrt._session._sessions.discard(session)
calls = []
session.start(lambda info: calls.append(info.samples) or True)
while len(calls) < 2:
    time.sleep(0.05)
print("exiting", flush=True)
""",
    # sys.exit with a non-zero code is kept.
    "exit_code": """
session = cpu_session(renderer, scene, samples=1_000_000, adaptive_threshold=0.0)
session.start(lambda info: True)
time.sleep(0.3)
print("exiting", flush=True)
sys.exit(3)
""",
}


@pytest.mark.parametrize("case", sorted(CASES))
def test_exit_with_running_session(case):
    script = textwrap.dedent(PRELUDE) + textwrap.dedent(CASES[case])
    env = dict(os.environ)
    import prismrt
    env["PRISM_TEST_PACKAGE_DIR"] = os.path.dirname(os.path.dirname(prismrt.__file__))
    env["PRISM_TEST_DIR"] = os.path.dirname(os.path.abspath(__file__))
    completed = subprocess.run([sys.executable, "-c", script], capture_output=True, text=True, timeout=180,
                               env=env)
    expected = 3 if case == "exit_code" else 0
    output = completed.stdout + completed.stderr
    assert completed.returncode == expected, output
    assert "exiting" in completed.stdout
    assert "leaked" not in output and "Traceback" not in output, output


# No materials: nothing waits for the MDL pre-warm before the render ends.
NO_MATERIAL_STAGE = """#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Y"
)
def Xform "World"
{
    def Sphere "Ball"
    {
        double radius = 1
    }
    def Camera "Camera"
    {
        matrix4d xformOp:transform = ( (1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 1, 0), (0, 0, 5, 1) )
        uniform token[] xformOpOrder = ["xformOp:transform"]
    }
}
"""

USD_RENDER_AND_EXIT = """
import os, sys
sys.path.insert(0, os.environ["PRISM_TEST_PACKAGE_DIR"])
import prismrt as prism
import prismrt.usd
renderer = prism.Renderer(working_space="lin_rec709", disable_vulkan=True)
scene = renderer.create_scene()
prism.usd.load(scene, sys.argv[1])
scene.commit()
session = renderer.create_session(scene, device="cpu", width=16, height=16, camera="/World/Camera",
                                  samples=1, adaptive_threshold=0.0, seed=1)
session.render()
print("exiting", flush=True)
"""


def test_exit_while_material_prewarm_runs(tmp_path):
    """A render that ends before the MDL pre-warm (no materials, a cold cache)
    exits cleanly: prismrt.usd's atexit hook waits for the pre-warm, which
    exit() on macOS and Linux would otherwise tear the SDK down under."""
    pytest.importorskip("prismrt.usd")
    import prismrt
    stage = tmp_path / "no_materials.usda"
    stage.write_text(NO_MATERIAL_STAGE)
    # Several runs: one cold start can finish the pre-warm in time by chance.
    for run in range(3):
        env = dict(os.environ)
        env["PRISM_TEST_PACKAGE_DIR"] = os.path.dirname(os.path.dirname(prismrt.__file__))
        env["PRISM_CACHE_DIR"] = str(tmp_path / f"cache{run}")
        completed = subprocess.run([sys.executable, "-c", USD_RENDER_AND_EXIT, str(stage)],
                                   capture_output=True, text=True, timeout=180, env=env)
        output = completed.stdout + completed.stderr
        assert completed.returncode == 0, f"run {run}: exit code {completed.returncode}\n{output}"
        assert "exiting" in completed.stdout, output


# The search for a file format plugin of the scene puts oneTBB's worker threads
# to work and leaves the scheduler to exit(), as a program that loads a scene does.
OBJ_LOAD_AND_EXIT = """
import os, sys
sys.path.insert(0, os.environ["PRISM_TEST_PACKAGE_DIR"])
import prismrt as prism
scene = prism.Renderer(disable_vulkan=True).create_scene(default_dome=False)
prism.obj.load(scene, sys.argv[1])
print("exiting", flush=True)
"""


def test_exit_while_tbb_closes_its_libraries():
    """oneTBB opens libtcm.so.1 where a system has it, and its last worker
    thread closes it during exit(), while the library's own exit handler may
    still run on the main thread. The stand-in's handler takes long enough to
    crash every time the library is closed under it."""
    if not sys.platform.startswith("linux"):
        pytest.skip("Linux only")
    library = os.environ["PRISM_TEST_SLOW_EXIT_TCM"]
    tbb_version = tuple(int(part) for part in os.environ["PRISM_TEST_TBB_VERSION"].split(".")[:2])
    import prismrt
    env = dict(os.environ)
    env["PRISM_TEST_PACKAGE_DIR"] = os.path.dirname(os.path.dirname(prismrt.__file__))
    env["LD_LIBRARY_PATH"] = os.pathsep.join(
        path for path in (os.path.dirname(library), env.get("LD_LIBRARY_PATH")) if path)
    scene = os.path.join(os.environ["PRISM_TEST_SOURCE"], "tests", "obj", "pbr.obj")
    completed = subprocess.run([sys.executable, "-c", OBJ_LOAD_AND_EXIT, scene],
                               capture_output=True, text=True, timeout=180, env=env)
    output = completed.stdout + completed.stderr
    assert "exiting" in completed.stdout, output
    if tbb_version < (2021, 11):
        pytest.skip("oneTBB opens libtcm.so.1 from 2021.11 on")
    assert "tcm exit handler starts" in output, f"oneTBB did not open the stand-in\n{output}"
    assert completed.returncode == 0, f"exit code {completed.returncode}\n{output}"
    assert "tcm exit handler ends" in output, output
