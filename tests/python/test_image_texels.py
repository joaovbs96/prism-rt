"""Single texels of an image that does not fit the texture budget.

A custom MaterialX node fetches one texel per patch of a quad grid, either at
fixed coordinates of the image's full size or at a place in units of the size
that the material reads. A GPU device holds an image over the budget at a lower
resolution, by streamed levels or by halving it at the upload; a fetch must
still return the colour at that place, up to the last row and column. The
image's side is odd, so that a halved coordinate can fall behind the last texel
of a coarser level. The image has flat blocks: a coarser level has the same
colours. PRISM_TEST_DEVICE: the device (default cpu, which reads all texels).
"""

from __future__ import annotations

import os

import numpy as np
import pytest

import prismrt as prism

DEVICE = os.environ.get("PRISM_TEST_DEVICE", "cpu")
SIDE = 4097  # with its levels, as RGBA bytes, over the smallest budget (64 MiB)
BLOCKS = 4
TEXELS = (0, 1300, 2800, SIDE - 1)  # one in each block, the first and the last of the image
PIXELS = 4  # per patch

FETCHES = {
    # The coordinates of the full image, written into the material.
    "fixed": "int2(int({{place}}.x), int({{place}}.y))",
    # A share of the size the material reads.
    "size": "int2(int({{place}}.x * float(::tex::width({{file}}))), int({{place}}.y * float(::tex::height({{file}}))))",
}

DOCUMENT = """<?xml version="1.0"?>
<materialx version="1.39" colorspace="lin_rec709">
  <nodedef name="ND_test_texel" node="test_texel">
    <input name="file" type="filename" value="" uniform="true" />
    <input name="place" type="vector2" value="0, 0" />
    <output name="out" type="color3" value="0, 0, 0" />
  </nodedef>
  <implementation name="IM_test_texel_genmdl" nodedef="ND_test_texel" target="genmdl"
                  sourcecode="::tex::texel_color({{file}}, FETCH)" />
  <texcoord name="place" type="vector2" />
  <test_texel name="texel" type="color3">
    <input name="file" type="filename" value="blocks.exr" />
    <input name="place" type="vector2" nodename="place" />
  </test_texel>
  <standard_surface name="surface" type="surfaceshader">
    <input name="base" type="float" value="0" />
    <input name="specular" type="float" value="0" />
    <input name="emission" type="float" value="1" />
    <input name="emission_color" type="color3" nodename="texel" />
  </standard_surface>
  <surfacematerial name="mat" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="surface" />
  </surfacematerial>
</materialx>"""


def block_colors() -> np.ndarray:
    """BLOCKS x BLOCKS different colours, none of them dark (bytes)."""
    i, j = np.meshgrid(np.arange(BLOCKS), np.arange(BLOCKS))
    return np.stack([60 + 50 * i, 60 + 50 * j, 220 - 20 * (i + j)], axis=-1).astype(np.uint8)


@pytest.fixture(scope="module")
def device_renderer() -> prism.Renderer:
    return prism.Renderer(working_space="lin_rec709", log=True, disable_vulkan=DEVICE != "vulkan")


def texel_scene(renderer: prism.Renderer, fetch: str) -> prism.Scene:
    """A patch per pair of TEXELS, with the same texture coordinate at its four corners."""
    scene = renderer.create_scene()
    points, uvs = [], []
    n = len(TEXELS)
    for row in range(n):
        for column in range(n):
            x, y = column - n / 2, row - n / 2
            points += [[x, y, 0], [x + 1, y, 0], [x + 1, y + 1, 0], [x, y + 1, 0]]
            place = np.array([TEXELS[column], TEXELS[row]], np.float32) + 0.5
            uvs += [place if fetch == "fixed" else place / SIDE] * 4
    patches = n * n
    scene.add_mesh(np.array(points, np.float32), indices=np.arange(4 * patches, dtype=np.int32),
                   counts=np.full(patches, 4, np.int32), uvs=np.array(uvs, np.float32), name="patches")
    index = np.arange(SIDE) * BLOCKS // SIDE
    scene.set_image("blocks.exr", block_colors()[index][:, index])
    scene.add_material(mtlx_string=DOCUMENT.replace("FETCH", FETCHES[fetch]), name="texels")
    scene.add_instance("patches", materials=["texels"], name="patches_instance")
    scene.add_camera(camera_to_world=prism.translate(0, 0, 5), projection="orthographic", horizontal_aperture=10 * n,
                     vertical_aperture=10 * n, near_clip=0.1, far_clip=100, name="camera")
    return scene


@pytest.mark.parametrize("fetch", FETCHES)
@pytest.mark.parametrize("streaming, budget", [(True, 1024), (False, 1024), (True, 64), (False, 64)],
                         ids=["streamed-fits", "whole-fits", "streamed-over-budget", "whole-over-budget"])
def test_texels(device_renderer, fetch, streaming, budget):
    scene = texel_scene(device_renderer, fetch)
    scene.commit()
    assert not [d.message for d in scene.diagnostics() if d.level == prism.DiagnosticLevel.Error]
    side = PIXELS * len(TEXELS)
    session = device_renderer.create_session(
        scene, device=DEVICE, allow_fallback=False, width=side, height=side, camera="camera", samples=4,
        adaptive_threshold=0.0, pixel_sampling="center", texture_streaming=streaming, gpu_texture_budget_mib=budget)
    image = np.array(session.render().aovs["color"])[..., :3]
    # The middle of each patch; rows of the picture and of the image count from the top.
    got = image[PIXELS // 2::PIXELS, PIXELS // 2::PIXELS]
    expected = block_colors() / 255.0
    wrong = [f"texel ({TEXELS[c]}, {TEXELS[len(TEXELS) - 1 - r]}) is {np.round(got[r, c], 3).tolist()}, "
             f"not {np.round(expected[r, c], 3).tolist()}"
             for r in range(BLOCKS) for c in range(BLOCKS) if np.abs(got[r, c] - expected[r, c]).max() > 0.01]
    assert not wrong, "\n".join(wrong)
