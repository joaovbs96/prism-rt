"""RenderSettings.texture_size_limit on the CPU: a scene limited to 256 texels
renders as the same scene with a picture of 256 texels, no limit (and one that
every picture fits) renders as before, bit for bit, and a RenderSettings prim
sets it (prism:materials:textureSizeLimit)."""

from __future__ import annotations

import numpy as np
import pytest

import prismrt as prism

usd = pytest.importorskip("prismrt.usd")

SCENE = """#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Y"
    renderSettingsPrimPath = "/Render/Settings"
)
def Xform "World"
{
    # Unlit, half magnified (one texel over several pixels) and half receding.
    def Mesh "Plane" ( prepend apiSchemas = ["MaterialBindingAPI"] )
    {
        int[] faceVertexCounts = [4, 4]
        int[] faceVertexIndices = [0, 1, 2, 3, 4, 5, 6, 7]
        point3f[] points = [(-1, 0, 0), (1, 0, 0), (1, 1, 0), (-1, 1, 0),
                            (-1, -0.4, 1), (1, -0.4, 1), (1, -0.4, -30), (-1, -0.4, -30)]
        texCoord2f[] primvars:st = [(0.1, 0.1), (0.2, 0.1), (0.2, 0.15), (0.1, 0.15),
                                    (0, 0), (1, 0), (1, 8), (0, 8)] ( interpolation = "vertex" )
        uniform token subdivisionScheme = "none"
        rel material:binding = </World/Look>
    }
    def Material "Look"
    {
        token outputs:mtlx:surface.connect = </World/Look/Surface.outputs:out>
        def Shader "Image"
        {
            uniform token info:id = "ND_image_color3"
            asset inputs:file = @./%s@ ( colorSpace = "lin_rec709" )
            color3f outputs:out
        }
        def Shader "Surface"
        {
            uniform token info:id = "ND_standard_surface_surfaceshader"
            float inputs:base = 0
            float inputs:specular = 0
            float inputs:emission = 1
            color3f inputs:emission_color.connect = </World/Look/Image.outputs:out>
            token outputs:out
        }
    }
    def Camera "Camera"
    {
        float2 clippingRange = (0.1, 1000)
        float focalLength = 35
        float horizontalAperture = 28
        float verticalAperture = 28
        double3 xformOp:translate = (0, 0, 2.2)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}
def Scope "Render"
{
    def RenderSettings "Settings"
    {
        int prism:materials:textureSizeLimit = 256
    }
}
"""


def write_ppm(path, pixels):
    height, width, _ = pixels.shape
    path.write_bytes(b"P6\n%d %d\n255\n" % (width, height) + pixels.astype(np.uint8).tobytes())


def checker(size, cell):
    """A checker of `size` texels with cells of `cell` texels, different per channel."""
    y, x = np.mgrid[0:size, 0:size]
    return np.stack([255 * (((x // (cell * k)) + (y // cell)) % 2) for k in (1, 2, 4)], axis=-1)


@pytest.fixture(scope="module")
def scenes(output_dir):
    folder = output_dir / "texture_size_limit"
    folder.mkdir(exist_ok=True)
    # Cells of 12 texels: 3 texels at level 2, so its box-filtered level is again
    # a checker of 0 and 255 and the small picture holds it without rounding.
    large = checker(1024, 12)
    small = large.reshape(256, 4, 256, 4, 3).mean(axis=(1, 3))
    assert set(np.unique(small)) == {0.0, 255.0}
    paths = {}
    for name, pixels in (("large", large), ("small", small)):
        write_ppm(folder / f"checker_{name}.ppm", pixels)
        paths[name] = folder / f"scene_{name}.usda"
        paths[name].write_text(SCENE % f"checker_{name}.ppm", encoding="utf-8")
    return paths


def session_of(renderer, path, limit=None):
    scene = renderer.create_scene()
    usd.load(scene, str(path))
    scene.commit()
    options = prism.SessionOptions()
    options.device = prism.DevicePreference.Cpu
    options.width = options.height = 96
    options.camera_desc = usd.load_camera(str(path), "/World/Camera")
    settings = options.settings
    settings.samples = 32
    settings.seed = 3
    settings.adaptive_threshold = 0.0
    if limit is not None:
        settings.texture_size_limit = limit
    options.settings = settings
    return renderer.create_session(scene, options)


def color(session):
    return np.array(session.render().aovs["color"])[..., :3]


def render(renderer, path, limit=None):
    return color(session_of(renderer, path, limit))


def test_limited_equals_a_picture_of_that_size(renderer, scenes):
    small = render(renderer, scenes["small"])
    limited = render(renderer, scenes["large"], 256)
    full = render(renderer, scenes["large"])
    assert small.std() > 0.1
    # The filter's probe count along the longer axis follows the picture's own
    # size (OpenImageIO's rule), so magnified texels differ in rounding only.
    assert np.abs(limited - small).max() < 2e-3
    assert np.abs(full - small).max() > 0.05


def test_no_limit_is_unchanged(renderer, scenes):
    full = render(renderer, scenes["large"])
    for limit in (0, 1024, 8192):
        assert np.array_equal(render(renderer, scenes["large"], limit), full)


def test_live_change(renderer, scenes):
    session = session_of(renderer, scenes["large"])
    full = color(session)
    settings = session.options.settings
    for limit, expected in ((256, render(renderer, scenes["large"], 256)), (0, full)):
        settings.texture_size_limit = limit
        session.set_settings(settings)
        assert np.array_equal(color(session), expected)


def test_settings(scenes):
    assert prism.defaults()["texture_size_limit"] == 0
    assert prism.RenderSettings.built_in().texture_size_limit == 0
    resolved = usd.resolve_render_settings(scenes["large"])
    assert resolved.texture_size_limit == 256
    options = prism.SessionOptions.built_in()
    resolved.apply_to(options)
    assert options.settings.texture_size_limit == 256


def test_negative_is_refused(renderer, scenes):
    with pytest.raises(prism.InvalidArgumentError):
        render(renderer, scenes["small"], -1)
