"""The caustic pass's light paths from distant lights (causticSunStart,
shaders/integrator/caustic.h) through a session: with a wide one the image is
the path tracer's, wherever the scene lies, in small and large units, on a
ground much larger than the glass and behind a pane with cutouts; one without
a size, which no camera path finds, doubles the light where a perfect mirror
sends it. CPU only."""

from __future__ import annotations

import numpy as np
import pytest

import prismrt as prism
from test_caustic import assert_consistent, block_stats, render

usd = pytest.importorskip("prismrt.usd")


def load(renderer, path):
    scene = renderer.create_scene()
    usd.load(scene, path)
    scene.commit()
    return scene


@pytest.fixture(scope="module")
def variant(renderer, source_dir, tmp_path_factory):
    """The fixture caustic_sun, its parts replaced and the world moved and scaled."""
    text = (source_dir / "tests" / "hydra" / "fixtures" / "caustic_sun.usda").read_text()

    def make(translate=(0, 0, 0), scale=1.0, replace=()):
        world = 'def Xform "World"\n{\n'
        assert world in text
        made = text.replace(world, world + f"    double3 xformOp:translate = {tuple(translate)}\n"
                            f"    float3 xformOp:scale = ({scale}, {scale}, {scale})\n"
                            '    uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:scale"]\n')
        for old, new in replace:
            assert made.count(old) == 1, old
            made = made.replace(old, new)
        path = tmp_path_factory.mktemp("caustic_sun") / "scene.usda"
        path.write_text(made)
        return load(renderer, path)

    return make


FLOOR = "point3f[] points = [(-3, 0, -3), (-3, 0, 3), (3, 0, 3), (3, 0, -3)]"
CLIP = "float2 clippingRange = (0.01, 100)"


def wide_floor(size):
    return FLOOR, f"point3f[] points = [(-{size}, 0, -{size}), (-{size}, 0, {size}), ({size}, 0, {size}), ({size}, 0, -{size})]"


# Half of the light passes a pane above both balls, without a vertex there.
LOOKS = '''    def Scope "Looks"
    {
'''
PANE = '''    def Mesh "Pane" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-2, 1.4, -2), (-2, 1.4, 1), (2, 1.4, 1), (2, 1.4, -2)]
        uniform token subdivisionScheme = "none"
        rel material:binding = </World/Looks/Pane>
    }
''' + LOOKS + '''        def Material "Pane"
        {
            token outputs:mtlx:surface.connect = </World/Looks/Pane/Surface.outputs:out>
            def Shader "Surface"
            {
                uniform token info:id = "ND_open_pbr_surface_surfaceshader"
                color3f inputs:base_color = (0.5, 0.5, 0.5)
                float inputs:specular_weight = 0
                float inputs:geometry_opacity = 0.5
                token outputs:out
            }
        }
'''


@pytest.mark.parametrize("name, options", [
    ("as it is", {}),
    ("small", dict(scale=0.01, replace=[(CLIP, "float2 clippingRange = (0.0001, 100)")])),
    ("large", dict(scale=1000.0, replace=[(CLIP, "float2 clippingRange = (0.01, 1000000)")])),
    ("1,000 units away", dict(translate=(1000, 0, -1000))),
    ("10,000 units away", dict(translate=(10000, 0, 0))),
    ("under a pane with cutouts", dict(replace=[(LOOKS, PANE)])),
    ("on a wide floor", dict(replace=[wide_floor(30)])),
    ("on a huge floor", dict(replace=[wide_floor(100000)])),
])
def test_consistent_with_path_tracing(renderer, variant, name, options):
    scene = variant(**options)
    reference = block_stats([render(renderer, scene, caustic="off", samples=512, seed=s) for s in range(1, 17)])
    images = [render(renderer, scene, caustic="on", samples=128, seed=s) for s in range(1, 17)]
    # A huge floor leaves the glass no light paths: camera paths keep all the weight.
    if name != "on a huge floor":
        assert not np.array_equal(images[0], render(renderer, scene, caustic="off", samples=128, seed=1)), name
    assert_consistent(reference, block_stats(images), name)


def test_consistent_beside_lamps(renderer, source_dir):
    # Two suns that overlap, a lamp and an emissive mesh over a wide floor.
    scene = load(renderer, source_dir / "tests" / "hydra" / "fixtures" / "caustic_sun_lamps.usda")
    reference = block_stats([render(renderer, scene, caustic="off", samples=1024, seed=s) for s in range(1, 17)])
    test = block_stats([render(renderer, scene, caustic="on", samples=256, seed=s) for s in range(1, 17)])
    assert_consistent(reference, test, "suns beside lamps")

    # The weights add up to 1 with any chances of the lights that both kinds of
    # paths agree on; only those the light paths are drawn with lower the noise.
    def variance(caustic):
        images = [render(renderer, scene, caustic=caustic, samples=64, seed=s) for s in range(1, 17)]
        return np.median(np.var(np.array(images), axis=0, ddof=1))

    assert variance("on") < 0.8 * variance("off")


def test_a_far_away_object_changes_nothing(renderer, variant):
    # The scene's box, where light paths start, reaches a million units towards
    # the sun: they must still find the small glass, and leave it, as from near.
    # A sun without a size: its caustic is all that the pass adds.
    sun = ("float inputs:angle = 40", "float inputs:angle = 0")
    far = '''    def Mesh "Far"
    {
        int[] faceVertexCounts = [3]
        int[] faceVertexIndices = [0, 1, 2]
        point3f[] points = [(300000, 1000000, 600000), (300001, 1000000, 600000), (300000, 1000000, 600001)]
        uniform token subdivisionScheme = "none"
    }
'''

    def caustic(scene):
        return np.array([render(renderer, scene, caustic="on", samples=256, seed=s).mean() -
                         render(renderer, scene, caustic="off", samples=256, seed=s).mean() for s in range(1, 9)])

    near = caustic(variant(replace=[sun]))
    away = caustic(variant(replace=[sun, (LOOKS, far + LOOKS)]))
    assert near.std(ddof=1) / np.sqrt(len(near)) < 0.01 * near.mean()
    # The same light paths, which agree far better than their noise.
    assert abs(away.mean() / near.mean() - 1.0) < 0.005, (near.mean(), away.mean())


MIRROR = '''#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Y"
)
def Xform "World"
{
    def Mesh "Floor" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-3, 0, -3), (-3, 0, 3), (3, 0, 3), (3, 0, -3)]
        uniform token subdivisionScheme = "none"
        rel material:binding = </World/Looks/Floor>
    }
    # Its lit side faces +X.
    def Mesh "Mirror" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-1, 0, 2), (-1, 0, -2), (-1, 4, -2), (-1, 4, 2)]
        uniform token subdivisionScheme = "none"
        rel material:binding = </World/Looks/Mirror>
    }
    def Scope "Looks"
    {
        def Material "Floor"
        {
            token outputs:mtlx:surface.connect = </World/Looks/Floor/Surface.outputs:out>
            def Shader "Surface"
            {
                uniform token info:id = "ND_open_pbr_surface_surfaceshader"
                color3f inputs:base_color = (0.5, 0.5, 0.5)
                float inputs:specular_weight = 0
                token outputs:out
            }
        }
        def Material "Mirror"
        {
            token outputs:mtlx:surface.connect = </World/Looks/Mirror/Surface.outputs:out>
            def Shader "Surface"
            {
                uniform token info:id = "ND_open_pbr_surface_surfaceshader"
                color3f inputs:base_color = (1, 1, 1)
                float inputs:base_metalness = 1
                float inputs:specular_roughness = 0
                token outputs:out
            }
        }
    }
    # Straight down on the floor in front of the mirror.
    def Camera "Camera"
    {
        float focalLength = 50
        float horizontalAperture = 10
        float verticalAperture = 10
        float2 clippingRange = (0.01, 100)
        double3 xformOp:translate = (0.5, 3, 0)
        float3 xformOp:rotateXYZ = (-90, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateXYZ"]
    }
    # From +X, 45 degrees high.
    def DistantLight "Sun"
    {
        float inputs:angle = ANGLE
        float inputs:intensity = 3
        bool inputs:normalize = 1
        float3 xformOp:rotateXYZ = (-45, 90, 0)
        uniform token[] xformOpOrder = ["xformOp:rotateXYZ"]
    }
}
'''


@pytest.mark.parametrize("angle", [0, 0.53])
def test_a_perfect_mirror_doubles_the_light(renderer, tmp_path, angle):
    path = tmp_path / "scene.usda"
    path.write_text(MIRROR.replace("ANGLE", str(angle)))
    scene = load(renderer, path)
    # Next-event estimation alone (paths of one bounce): the sun's own light, 3 cos(45) 0.5 / pi.
    direct = render(renderer, scene, caustic="off", max_depth=2, samples=64)
    expected = 3.0 * np.sqrt(0.5) * 0.5 / np.pi
    assert np.allclose(direct.mean(axis=(0, 1)), expected, rtol=0.01), direct.mean(axis=(0, 1))
    means = np.array([render(renderer, scene, caustic="on", samples=256, seed=s).mean() for s in range(1, 17)])
    error = means.std(ddof=1) / np.sqrt(len(means))
    assert error < 0.01 * expected
    assert abs(means.mean() - 2.0 * expected) < 4.0 * error + 0.003 * expected, (means.mean(), error, 2.0 * expected)
