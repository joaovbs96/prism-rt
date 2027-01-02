"""The shader pack of a wheel (tests/python/wheel_install_test.py) or a package
(tools/package_windows.ps1, tools/package_linux.py), run with its Python: its
library accepts the pack, and its DXC is the one that wrote it. Needs no GPU.

    python -I wheel_shader_pack.py [--vulkan --cache <dir>]

--vulkan: instead, a Vulkan render of a scene whose raygen shader the pack
holds; the caller reads the device's log.
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess

import prismrt as prism

MATERIAL = """<?xml version="1.0"?><materialx version="1.39">
<open_pbr_surface name="S" type="surfaceshader"><input name="base_color" type="color3" value="0.7, 0.4, 0.2" />
</open_pbr_surface><surfacematerial name="M" type="material">
<input name="surfaceshader" type="surfaceshader" nodename="S" /></surfacematerial></materialx>"""


def check() -> int:
    status = prism._prism._shader_pack_status()
    version = subprocess.run([os.environ["PRISM_DXC_DEFAULT"], "--version"], capture_output=True, text=True,
                             check=True).stdout
    # As cmake/PrismCore.cmake writes it, without the DXIL signer, which a wheel leaves out.
    compiler = re.split(r" (?:lib)?dxil\b", re.sub(r"[^A-Za-z0-9._-]+", " ", version).strip())[0]
    print(f"shader pack: {status}; DXC: {compiler}")
    accepted = compiler and re.match(rf"[1-9][0-9]* shaders \({re.escape(compiler)}[ )]", status)
    return 0 if accepted else 1


def render(cache: str) -> int:
    import numpy as np
    renderer = prism.Renderer(cache_directory=cache)
    scene = renderer.create_scene()
    points = np.array([[-1, -1, 0], [1, -1, 0], [1, 1, 0], [-1, 1, 0]], np.float32)
    scene.add_material(mtlx_string=MATERIAL, name="clay")
    scene.add_mesh(points, indices=np.array([0, 1, 2, 3], np.int32), counts=np.array([4], np.int32), name="quad")
    scene.add_instance("quad", materials=["clay"], name="quad_instance")
    scene.add_environment(color=(0.25, 0.5, 0.75), name="sky")
    scene.add_camera(camera_to_world=prism.translate(0, 0, 4), focal_length=20, near_clip=0.1, far_clip=100,
                     name="camera")
    scene.commit()
    session = renderer.create_session(scene, device="vulkan", allow_fallback=False, width=32, height=24,
                                      camera="camera", samples=4, adaptive_threshold=0.0)
    pixels = np.asarray(session.render().aovs["color"])
    assert np.isfinite(pixels).all() and pixels.max() > 0
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--vulkan", action="store_true")
    parser.add_argument("--cache")
    arguments = parser.parse_args()
    return render(arguments.cache) if arguments.vulkan else check()


if __name__ == "__main__":
    raise SystemExit(main())
