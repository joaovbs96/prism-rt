"""The pixel filter (prism:sampling:pixelFilter, shaders/integrator/pixel_filter.h)
through a session, on the CPU: Blackman-Harris, the default, spreads an edge
over the pixels as the filter's integral says and box over the edge's own
pixel; ids, depth and normals stay those of the pixel centre with either; and
the caustic pass renders the same filtered image as the path tracer, also at
the image's border."""

from __future__ import annotations

import numpy as np
import pytest

import prismrt as prism

from conftest import cpu_session
from test_caustic import assert_consistent, block_stats

FILTERS = ["blackman_harris", "box"]
WIDTH = 3.0  # pixels


def share(x):
    """The share of the Blackman-Harris filter below x pixels from its centre."""
    a = (0.35875, 0.48829, 0.14128, 0.01168)
    x = np.clip(np.asarray(x, np.float64), -WIDTH / 2, WIDTH / 2)
    total = a[0] * (x + WIDTH / 2)
    for i in range(1, 4):
        total += a[i] * WIDTH / (2 * np.pi * i) * np.sin(2 * np.pi * i * x / WIDTH)
    return total / (a[0] * WIDTH)


# The corner of a white quad on black, in pixels from the image's top left:
# the quad covers what is left of it and below it.
CORNER = (4.8, 2.6)
SIZE = (8, 6)


@pytest.fixture(scope="module")
def corner(renderer):
    scene = renderer.create_scene(default_dome=False)
    x, y = CORNER[0] - SIZE[0] / 2, SIZE[1] / 2 - CORNER[1]
    points = np.array([[-20, -20, 0], [x, -20, 0], [x, y, 0], [-20, y, 0]], np.float32)
    scene.add_material(emissive=(1, 1, 1), name="white")
    scene.add_mesh(points, indices=np.array([0, 1, 2, 3], np.int32), counts=np.array([4], np.int32), name="quad")
    scene.add_instance("quad", materials=["white"], prim_id=7, name="instance")
    # One unit per pixel.
    scene.add_camera(camera_to_world=prism.translate(0, 0, 4), projection="orthographic",
                     horizontal_aperture=10.0 * SIZE[0], vertical_aperture=10.0 * SIZE[1], near_clip=0.1,
                     far_clip=100, name="camera")
    scene.commit()
    return scene


def render(renderer, scene, **options):
    settings = dict(width=SIZE[0], height=SIZE[1], samples=4096)
    settings.update(options)
    result = cpu_session(renderer, scene, **settings).render()
    return {name: np.array(image) for name, image in result.aovs.items()}


def coverage(name):
    """The quad's share of each pixel, exactly."""
    column, row = np.arange(SIZE[0]), np.arange(SIZE[1])
    if name == "box":
        return np.outer(1 - np.clip(CORNER[1] - row, 0, 1), np.clip(CORNER[0] - column, 0, 1))
    return np.outer(1 - share(CORNER[1] - row - 0.5), share(CORNER[0] - column - 0.5))


def test_option():
    settings = prism.RenderSettings.built_in()
    assert settings.pixel_filter == prism.PixelFilter.BlackmanHarris
    assert prism.defaults()["pixel_filter"] == "blackmanHarris"
    for name in ("box", "Box", prism.PixelFilter.Box):
        assert prism.RenderSettings(pixel_filter=name).pixel_filter == prism.PixelFilter.Box
    # The spelling of the setting and the flag too.
    for name in ("blackmanHarris", "blackman_harris"):
        assert prism.RenderSettings(pixel_filter=name).pixel_filter == prism.PixelFilter.BlackmanHarris
    with pytest.raises(ValueError, match="BlackmanHarris, Box"):
        prism.RenderSettings(pixel_filter="gaussian")


@pytest.mark.parametrize("name", FILTERS)
def test_edge(renderer, corner, name):
    images = render(renderer, corner, pixel_filter=name, aovs=["color", "emission"])
    expected = coverage(name)
    # The alpha is filtered as the colour is, and so are the light outputs.
    assert np.abs(images["color"][..., 3] - expected).max() < 0.003
    assert np.abs(images["color"][..., 0] - expected).max() < 0.003
    assert np.abs(images["emission"][..., 0] - expected).max() < 0.003


def test_centre_outputs_are_not_filtered(renderer, corner):
    aovs = ["color", "primId", "instanceId", "elementId", "depth", "normal", "P"]
    images = {name: render(renderer, corner, pixel_filter=name, samples=16, aovs=aovs) for name in FILTERS}
    assert not np.array_equal(images["box"]["color"], images["blackman_harris"]["color"])
    names = [name for name in images["box"] if name != "color"]
    assert len(names) == len(aovs) - 1
    for name in names:
        assert np.array_equal(images["box"][name], images["blackman_harris"][name]), name
    ids = images["blackman_harris"]["primId"].reshape(SIZE[1], SIZE[0])
    column, row = np.meshgrid(np.arange(SIZE[0]) + 0.5, np.arange(SIZE[1]) + 0.5)
    inside = (column < CORNER[0]) & (row > CORNER[1])
    assert np.all((ids == 7) == inside) and np.all(ids[~inside] == ids[0, 0])


def test_pixel_centres_win(renderer, corner):
    images = [render(renderer, corner, pixel_filter=name, pixel_sampling="center", samples=16)["color"]
              for name in FILTERS]
    assert np.array_equal(*images)
    assert set(np.unique(images[0][..., 3])) == {0.0, 1.0}


def test_crop(renderer, corner):
    # A crop's samples reach past its edge: the corner outside it still shows.
    crop = render(renderer, corner, pixel_filter="blackman_harris",
                  data_window=prism.Window(x=5, y=1, width=2, height=4))["color"]
    assert np.abs(crop[..., 3] - coverage("blackman_harris")[1:5, 5:7]).max() < 0.003
    assert crop[-1, 0, 3] > 0.03


# ---- the caustic pass --------------------------------------------------------


@pytest.fixture(scope="module")
def caustics(renderer, source_dir, tmp_path_factory):
    usd = pytest.importorskip("prismrt.usd")
    scenes = {}
    for name in ("caustic_mirror", "caustic_point"):
        text = (source_dir / "tests" / "hydra" / "fixtures" / f"{name}.usda").read_text(encoding="utf-8")
        if name == "caustic_mirror":
            # The same light from a larger bulb, which the path tracer hits more often.
            assert text.count("inputs:radius = 0.05") == text.count("inputs:intensity = 600") == 1
            text = text.replace("inputs:radius = 0.05", "inputs:radius = 0.3")
            text = text.replace("inputs:intensity = 600", f"inputs:intensity = {600 * (0.05 / 0.3) ** 2}")
        path = tmp_path_factory.mktemp("caustics") / f"{name}.usda"
        path.write_text(text, encoding="utf-8")
        scene = renderer.create_scene()
        usd.load(scene, path)
        # The caustic's sharp upper edge crosses the image, and the caustic the
        # other borders. "wider" sees a pixel more on every side.
        for label, extra in (("close", 0), ("wider", 2)):
            aperture = 20.0 * (CLOSE_SIZE + extra) / CLOSE_SIZE
            tilt = np.radians(-42)
            pose = np.eye(4)
            pose[1, 1:3], pose[2, 1:3] = (np.cos(tilt), np.sin(tilt)), (-np.sin(tilt), np.cos(tilt))
            pose[3, :3] = (0.0, 2.6, 3.0)
            scene.add_camera(camera_to_world=pose, focal_length=24, horizontal_aperture=aperture,
                             vertical_aperture=aperture, near_clip=0.01, far_clip=100, name=label)
        scene.commit()
        scenes[name] = scene
    return scenes


CLOSE_SIZE = 16
BORDERS = {"bottom": np.s_[-1:, :], "left": np.s_[4:, :1], "right": np.s_[4:, -1:]}


def caustic_render(renderer, scene, caustic, pixel_filter="blackman_harris", size=CLOSE_SIZE, **options):
    nee = prism.NeeSettings()
    nee.caustic_pass = caustic
    settings = dict(width=size, height=size, camera="close", nee=nee, indirect_clamp=0.0, pixel_filter=pixel_filter)
    settings.update(options)
    return render(renderer, scene, **settings)["color"][..., :3].astype(np.float64)


def test_caustic_pass_matches_the_path_tracer(renderer, caustics):
    scene = caustics["caustic_mirror"]
    off = [caustic_render(renderer, scene, "off", samples=4096, seed=s) for s in range(1, 17)]
    on = [caustic_render(renderer, scene, "on", samples=256, seed=s) for s in range(1, 9)]
    assert_consistent(block_stats(off), block_stats(on), "quadrants")
    for label, border in BORDERS.items():
        stats = []
        for images in (off, on):
            values = np.array([image[border].sum(-1).mean() for image in images])
            stats.append((values.mean(), values.std(ddof=1) / np.sqrt(len(values))))
        print(f"{label}: path tracer {stats[0]}, pass {stats[1]}")
        assert_consistent(*stats, label)


def test_caustic_pass_filters_its_image(renderer, caustics):
    # A point light's caustic comes from the light paths alone (on minus off).
    # The box's image at 16 times the resolution, over a pixel more on every
    # side, filtered here, is the image of each filter: its sharp edge, its
    # brightness and its border.
    scene = caustics["caustic_point"]
    fine = 16

    def caustic(**options):
        return (caustic_render(renderer, scene, "on", **options) -
                caustic_render(renderer, scene, "off", **options)).sum(-1)

    detail = np.mean([caustic(pixel_filter="box", size=(CLOSE_SIZE + 2) * fine, camera="wider", samples=32, seed=s)
                      for s in (1, 2)], axis=0)
    # The detail's columns and rows from each pixel's centre, in pixels.
    edges = (np.arange(detail.shape[0] + 1) / fine - 1.0)[None, :] - (np.arange(CLOSE_SIZE)[:, None] + 0.5)
    weights = {"blackman_harris": np.diff(share(edges), axis=1), "box": np.diff(np.clip(edges + 0.5, 0, 1), axis=1)}
    expected = {name: w @ detail @ w.T for name, w in weights.items()}
    for name, other in zip(FILTERS, reversed(FILTERS)):
        image = np.mean([caustic(pixel_filter=name, samples=4096, seed=s) for s in (11, 12, 13)], axis=0)
        error, wrong = (np.sqrt(((image - expected[n]) ** 2).mean()) for n in (name, other))
        print(f"{name}: mean {image.mean():.5f}, expected {expected[name].mean():.5f}; "
              f"error {error:.5f}, against the other filter {wrong:.5f}")
        assert error < 0.4 * wrong, name
        assert image.mean() == pytest.approx(expected[name].mean(), rel=0.01), name
        for label, border in BORDERS.items():
            assert image[border].mean() == pytest.approx(expected[name][border].mean(), rel=0.04), (name, label)
