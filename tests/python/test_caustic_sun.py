"""The caustic pass's light paths from distant lights (causticSunStart,
shaders/integrator/caustic.h) through a session: with a wide one the image is
the path tracer's, wherever the scene lies, in small and large units, on a
ground much larger than the glass and behind a pane with cutouts; one without
a size, which no camera path finds, doubles the light where a perfect mirror
sends it; and edits of the scene leave nothing of the state before. On the CPU,
and on a GPU device with PRISM_TEST_DEVICE, whose noise is then the CPU's, for
renders in parts, progressive ones and adaptive ones too."""

from __future__ import annotations

import numpy as np
import pytest

import prismrt as prism
from conftest import DEVICE, cpu_session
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


# The GPU devices start the rays that leave a triangle off it by 2^-20 of its
# size, on the CPU's floor by half a ball's radius. That darkens the floor near
# the ball with or without the pass, and more with it: the light paths' rays to
# the camera start there too, and some of them meet the ball.
HUGE = 100000 if DEVICE == "cpu" else 10000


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
    ("on a huge floor", dict(replace=[wide_floor(HUGE)])),
])
def test_consistent_with_path_tracing(renderer, variant, name, options):
    scene = variant(**options)
    reference = block_stats([render(renderer, scene, caustic="off", samples=512, seed=s) for s in range(1, 17)])
    images = [render(renderer, scene, caustic="on", samples=128, seed=s) for s in range(1, 17)]
    # A huge floor leaves the glass few or no light paths: camera paths keep most of the weight.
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


GLASS = """<?xml version="1.0"?>
<materialx version="1.39" colorspace="lin_rec709">
  <open_pbr_surface name="surface" type="surfaceshader">
    <input name="base_weight" type="float" value="0" />
    <input name="specular_ior" type="float" value="1.5" />
    <input name="specular_roughness" type="float" value="0" />
    <input name="transmission_weight" type="float" value="1" />
  </open_pbr_surface>
  <surfacematerial name="Glass" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="surface" />
  </surfacematerial>
</materialx>"""


def sun_over_glass(renderer, state):
    """A glass ball at the height `ball` over a floor under a sun of the size `angle` and
    the strength `sun`, with a lamp of the strength `lamp` (0: none)."""
    scene = renderer.create_scene()
    scene.add_material(diffuse=(0.5, 0.5, 0.5), name="white")
    scene.add_material(mtlx_string=GLASS, name="glass")
    scene.add_mesh(np.array([[-3, 0, -3], [-3, 0, 3], [3, 0, 3], [3, 0, -3]], np.float32),
                   indices=np.array([0, 1, 2, 3], np.int32), counts=np.array([4], np.int32), name="floor")
    scene.add_instance("floor", materials=["white"])
    scene.add_spheres([[0, 0, 0]], [0.4], name="ball")
    scene.add_instance("ball", prism.translate(0, state["ball"], 0), materials=["glass"], name="placed")
    above = prism.look_at((0, 8, 0), (0, 0, 0), up=(0, 0, -1))
    scene.add_light("distant", transform=above, angle=state["angle"], intensity=state["sun"], normalize=True, name="sun")
    if state["lamp"]:
        add_lamp(scene, state["lamp"])
    scene.add_camera(camera_to_world=above, focal_length=60, near_clip=0.1, far_clip=100,
                     name="camera")
    return scene


def add_lamp(scene, intensity):
    scene.add_light("sphere", transform=prism.translate(1.5, 2, 0), radius=0.2, intensity=intensity, name="lamp")


def test_edits_match_a_fresh_scene(renderer):
    # What the light paths start from belongs to a state of the scene: its box,
    # the discs around its glass and the lights' shares.
    options = dict(camera="camera", samples=16, seed=1, indirect_clamp=0.0, width=32, height=32)

    def session_of(scene, caustic="on"):
        nee = prism.NeeSettings()
        nee.caustic_pass = caustic
        return cpu_session(renderer, scene, nee=nee, **options)

    def image(session):
        return np.array(session.render().aovs["color"])

    state = dict(ball=0.6, angle=10.0, sun=3.0, lamp=0.0)
    scene = sun_over_glass(renderer, state)
    scene.commit()
    session = session_of(scene)
    before = image(session)
    assert before[..., :3].mean() > 0.1 and not np.array_equal(before, image(session_of(scene, "off"))), "no light paths"
    for what, change in [
        ("the glass leaves the box the scene had", dict(ball=3.0)),
        ("and comes back", dict(ball=0.8)),
        ("a wider sun", dict(angle=30.0)),
        ("a stronger sun", dict(sun=9.0)),
        ("a lamp", dict(lamp=20.0)),
        ("a weaker sun beside the lamp", dict(sun=0.5)),
        ("the glass moves beside the lamp", dict(ball=1.5)),
        ("a narrow sun", dict(angle=0.0)),
        ("no lamp", dict(lamp=0.0)),
        ("all at once", dict(ball=0.6, angle=20.0, sun=2.0, lamp=5.0)),
    ]:
        if change.get("lamp") and not state["lamp"]:
            add_lamp(scene, change["lamp"])
        elif "lamp" in change and not change["lamp"]:
            scene.remove("lamp")
        state.update(change)
        if "ball" in change:
            scene.set_transform("placed", prism.translate(0, state["ball"], 0))
        if "angle" in change or "sun" in change:
            scene.update_light("sun", angle=state["angle"], intensity=state["sun"])
        scene.commit()
        after = image(session)
        assert not np.array_equal(before, after), f"{what}: nothing changed"
        fresh = sun_over_glass(renderer, state)
        fresh.commit()
        assert np.array_equal(after, image(session_of(fresh))), f"{what}: not the image of a scene built fresh"
        before = after


def test_targets_lights_and_path_count_change_together(renderer):
    # Beside a lamp the number of light paths follows from how near the glass
    # is and from the lights' shares: a list, a choice of lights or a number
    # that an edit leaves behind changes the image.
    options = dict(camera="camera", samples=16, seed=1, indirect_clamp=0.0, width=32, height=32)

    def add_sun(scene, intensity):
        scene.add_light("distant", transform=prism.look_at((0, 8, 0), (0, 0, 0), up=(0, 0, -1)), angle=10.0,
                        intensity=intensity, normalize=True, name="sun")

    def scene_of(state):
        scene = sun_over_glass(renderer, dict(ball=0.5, angle=10.0, sun=1.0, lamp=20.0))
        scene.remove("sun")
        if state["sun"]:
            add_sun(scene, state["sun"])  # after the lamp, as the edits do
        scene.set_transform("placed", prism.translate(*state["ball"]))
        scene.commit()
        return scene

    def session_of(scene):
        nee = prism.NeeSettings()
        nee.caustic_pass = "on"
        return cpu_session(renderer, scene, nee=nee, **options)

    def image(session):
        return np.array(session.render().aovs["color"])

    state = dict(ball=(0, 0.5, 0), sun=0.0)
    scene = scene_of(state)
    session = session_of(scene)
    before = image(session)
    for what, change in [
        ("the glass moves to the lamp", dict(ball=(0.9, 2.0, 0))),
        ("and away from it", dict(ball=(0, 4.0, 0))),
        ("a sun is added", dict(sun=3.0)),
        ("the glass moves under both", dict(ball=(0, 0.6, 0))),
        ("a stronger sun", dict(sun=9.0)),
        ("the sun is removed", dict(sun=0.0)),
        ("the glass moves and a sun is added", dict(ball=(0.9, 2.0, 0), sun=2.0)),
        ("the glass moves and the sun is removed", dict(ball=(0, 0.5, 0), sun=0.0)),
    ]:
        if "sun" in change:
            if change["sun"] and not state["sun"]:
                add_sun(scene, change["sun"])
            elif change["sun"]:
                scene.update_light("sun", intensity=change["sun"])
            else:
                scene.remove("sun")
        if "ball" in change:
            scene.set_transform("placed", prism.translate(*change["ball"]))
        state.update(change)
        scene.commit()
        after = image(session)
        assert not np.array_equal(before, after), f"{what}: nothing changed"
        assert np.array_equal(after, image(session_of(scene_of(state)))), f"{what}: not the image of a scene built fresh"
        before = after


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


def variance_of(renderer, scene, **options):
    images = [render(renderer, scene, seed=s, **options) for s in range(1, 33)]
    assert np.isfinite(images).all()
    return np.mean(images, axis=0), np.var(images, axis=0, ddof=1)


@pytest.mark.skipif(DEVICE == "cpu", reason="against the CPU device")
@pytest.mark.parametrize("name", ["caustic_sun", "caustic_sun_lamps"])
def test_the_noise_is_the_cpus(renderer, source_dir, name):
    # Weights, shares and directions that are off leave more noise long before
    # they show in a mean.
    scene = load(renderer, source_dir / "tests" / "hydra" / "fixtures" / f"{name}.usda")
    gpu_mean, gpu = variance_of(renderer, scene, caustic="on", samples=64)
    cpu_mean, cpu = variance_of(renderer, scene, caustic="on", samples=64, device="cpu")
    error = np.sqrt((gpu + cpu) / 32)
    assert np.mean(np.abs(gpu_mean - cpu_mean) <= 4.0 * error + 1e-4) > 0.99, name
    assert abs(gpu_mean.mean() / cpu_mean.mean() - 1.0) < 0.003, (gpu_mean.mean(), cpu_mean.mean())
    ratio = np.median(gpu) / np.median(cpu)
    assert 0.85 < ratio < 1.18, (name, ratio)


@pytest.mark.skipif(DEVICE == "cpu", reason="dispatches of the GPU devices")
def test_a_render_in_parts(renderer, source_dir, monkeypatch):
    scene = load(renderer, source_dir / "tests" / "hydra" / "fixtures" / "caustic_sun_lamps.usda")
    options = dict(caustic="on", samples=32, width=128, height=128)
    whole = render(renderer, scene, **options)
    monkeypatch.setenv("PRISM_GPU_BATCH_TARGET_MS", "0.01")
    assert np.array_equal(whole, render(renderer, scene, **options))


@pytest.mark.parametrize("adaptive", [0.0, 0.05])
def test_a_progressive_render(renderer, source_dir, adaptive):
    # Passes over the pixels still active, each with light paths for these.
    scene = load(renderer, source_dir / "tests" / "hydra" / "fixtures" / "caustic_sun_lamps.usda")
    reference = block_stats([render(renderer, scene, caustic="on", samples=512, seed=s) for s in range(1, 9)])
    nee = prism.NeeSettings()
    nee.caustic_pass = "on"

    def image(seed):
        session = cpu_session(renderer, scene, camera="/World/Camera", width=32, height=32, samples=256, seed=seed,
                              nee=nee, indirect_clamp=0.0, adaptive_threshold=adaptive)
        session.start()
        session.wait(120)
        return np.array(session.aov("color"))[..., :3].astype(np.float64)

    assert_consistent(reference, block_stats([image(s) for s in range(101, 117)]), f"adaptive {adaptive}")
