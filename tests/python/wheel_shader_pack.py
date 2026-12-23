"""A Vulkan render of a scene whose raygen shader the shader pack holds
(prism_python_wheel_install --vulkan, tests/python/wheel_install_test.py, which
reads the device's log).

    python -I wheel_shader_pack.py --cache <dir>
"""

from __future__ import annotations

import argparse

import numpy as np
import prismrt as prism

MATERIAL = """<?xml version="1.0"?><materialx version="1.39">
<open_pbr_surface name="S" type="surfaceshader"><input name="base_color" type="color3" value="0.7, 0.4, 0.2" />
</open_pbr_surface><surfacematerial name="M" type="material">
<input name="surfaceshader" type="surfaceshader" nodename="S" /></surfacematerial></materialx>"""


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--cache", required=True)
    renderer = prism.Renderer(cache_directory=parser.parse_args().cache)
    scene = renderer.create_scene()
    points = np.array([[-1, -1, 0], [1, -1, 0], [1, 1, 0], [-1, 1, 0]], np.float32)
    scene.add_material(mtlx_string=MATERIAL, name="clay")
    scene.add_mesh(points, indices=np.array([0, 1, 2, 3], np.int32), counts=np.array([4], np.int32), name="quad")
    scene.add_instance("quad", materials=["clay"], name="quad_instance")
    scene.add_environment(color=(0.25, 0.5, 0.75), name="sky")
    scene.add_light("sphere", transform=prism.translate(0, 0, 3), intensity=10, name="key")
    scene.add_camera(camera_to_world=prism.translate(0, 0, 4), focal_length=20, near_clip=0.1, far_clip=100,
                     name="camera")
    scene.commit()
    session = renderer.create_session(scene, device="vulkan", allow_fallback=False, width=32, height=24,
                                      camera="camera", samples=4, adaptive_threshold=0.0)
    pixels = np.asarray(session.render().aovs["color"])
    assert np.isfinite(pixels).all() and pixels.max() > 0
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
