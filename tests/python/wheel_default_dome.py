"""Checks that an installed prismrt lights a scene without lights with the
default dome (prism_python_wheel_install_split, tests/python/wheel_install_test.py).

    python -I wheel_default_dome.py --cache <dir>

The package carries the dome texture (resources/default_dome) for installs
without USD's. On the CPU: a grey sphere with no lights, emitters or
environment must render without the "no default dome texture" diagnostic and
not black. Prints one line: DEFAULT_DOME <mean>.
"""

from __future__ import annotations

import argparse
import sys


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--cache", required=True)
    args = parser.parse_args()

    import numpy as np
    import prismrt as prism

    renderer = prism.Renderer(disable_vulkan=True, cache_directory=args.cache)
    scene = renderer.create_scene()
    scene.add_material(diffuse=(0.8, 0.8, 0.8), name="grey")
    scene.add_spheres(np.array([[0, 0, 0]], np.float32), np.array([1.0], np.float32), name="ball")
    scene.add_instance("ball", materials=["grey"], name="ball_instance")
    scene.add_camera(camera_to_world=prism.translate(0, 0, 4), focal_length=20, near_clip=0.1, far_clip=100,
                     name="camera")
    scene.commit()
    missing = [d.message for d in scene.diagnostics() if "no default dome texture" in d.message]
    assert not missing, missing
    session = renderer.create_session(scene, device="cpu", allow_fallback=False, width=32, height=32,
                                      camera="camera", samples=4, adaptive_threshold=0.0, seed=17)
    pixels = np.asarray(session.render().aovs["color"])[..., :3]
    mean = float(pixels.mean())
    assert np.isfinite(pixels).all() and mean > 0.01, f"default dome: mean {mean} (black: no dome texture)"
    print(f"DEFAULT_DOME {mean}")
    sys.stdout.flush()
    return 0


if __name__ == "__main__":
    sys.exit(main())
