"""Checks that an installed prismrt lights a scene without lights with the
default dome (prism_python_wheel_install, tests/python/wheel_install_test.py).

    python -I wheel_default_dome.py --cache <dir> [--usd]

With --usd (a wheel with prismrt.usd) the dome's texture is USD's, which the
wheel carries without hdx; without it, PrismRT's own (resources/default_dome).
On the CPU: a grey sphere with no lights, emitters or
environment must render without the "no default dome texture" diagnostic and
not black. Prints one line: DEFAULT_DOME <mean>.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--cache", required=True)
    parser.add_argument("--usd", action="store_true")
    args = parser.parse_args()

    import numpy as np
    import prismrt as prism

    texture = ""
    if args.usd:
        import prismrt.usd

        texture = prismrt.usd.default_dome_texture()
        installed = Path(prismrt.__file__).resolve().parents[1]
        assert Path(texture).name == "StinsonBeach.hdr" and Path(texture).resolve().is_relative_to(installed), \
            f"default dome texture: {texture!r}, not USD's in {installed}"

    renderer = prism.Renderer(disable_vulkan=True, cache_directory=args.cache)

    def render(**options):
        scene = renderer.create_scene(**options)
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
        return np.asarray(session.render().aovs["color"])[..., :3]

    pixels = render()
    if texture:
        assert np.array_equal(pixels, render(default_dome_texture=texture)), "the default dome is not USD's texture"
    mean = float(pixels.mean())
    assert np.isfinite(pixels).all() and mean > 0.01, f"default dome: mean {mean} (black: no dome texture)"
    print(f"DEFAULT_DOME {mean}")
    sys.stdout.flush()
    return 0


if __name__ == "__main__":
    sys.exit(main())
