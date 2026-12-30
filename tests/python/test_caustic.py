"""The caustic pass (prism:paths:causticPass, shaders/integrator/caustic.h)
through a session: off is the default and renders as before; on renders
the same image as the path tracer alone (block means over several seeds,
against path tracing at many more samples), with manifold next-event
estimation on or off; it stays off where it does not apply; and the light
paths change with the seed. CPU only."""

from __future__ import annotations

import numpy as np
import pytest

import prismrt as prism

from conftest import cpu_session

usd = pytest.importorskip("prismrt.usd")


@pytest.fixture(scope="module")
def scenes(renderer, source_dir):
    loaded = {}

    def get(name):
        if name not in loaded:
            scene = renderer.create_scene()
            usd.load(scene, source_dir / "tests" / "hydra" / "fixtures" / f"{name}.usda")
            scene.commit()
            loaded[name] = scene
        return loaded[name]

    return get


def render(renderer, scene, caustic=None, mnee=None, aovs=None, **options):
    nee = prism.NeeSettings()
    if caustic is not None:
        nee.caustic_pass = caustic
    if mnee is not None:
        nee.mnee = mnee
    settings = dict(width=32, height=32, camera="/World/Camera", samples=16, seed=1, nee=nee, indirect_clamp=0.0)
    settings.update(options)
    if aovs is not None:
        settings["aovs"] = aovs
    return np.array(cpu_session(renderer, scene, **settings).render().aovs["color"])[..., :3].astype(np.float64)


def blocks(image):
    """The means of the image's quadrants (or halves' halves), channels summed."""
    h, w, _ = image.shape
    return image.reshape(2, h // 2, 2, w // 2, 3).mean(axis=(1, 3)).sum(-1)


def block_stats(images, part=lambda image: image):
    values = np.array([blocks(part(image)) for image in images])
    return values.mean(0), values.std(0, ddof=1) / np.sqrt(len(values))


def assert_consistent(reference, test, label):
    (mr, sr), (mt, st) = reference, test
    bound = 3.0 * np.sqrt(sr ** 2 + st ** 2) + 0.002 * np.abs(mr)
    assert np.all(np.abs(mt - mr) <= bound), f"{label}: reference {mr.ravel()}, pass {mt.ravel()}, bound {bound.ravel()}"


def test_off_is_the_default(renderer, scenes):
    scene = scenes("caustic_mirror")
    assert str(prism.NeeSettings().caustic_pass).endswith("Off")
    default = render(renderer, scene)
    assert np.array_equal(render(renderer, scene, caustic="off"), default)
    assert not np.array_equal(render(renderer, scene, caustic="on"), default)


def test_frames_it_does_not_apply_to(renderer, scenes):
    scene = scenes("caustic_mirror")
    # Pixel-centre sampling and light AOVs render as off.
    centres = dict(pixel_sampling="center")
    assert np.array_equal(render(renderer, scene, caustic="on", **centres),
                          render(renderer, scene, caustic="off", **centres))
    aovs = ["color", "diffuse"]
    assert np.array_equal(render(renderer, scene, caustic="on", aovs=aovs),
                          render(renderer, scene, caustic="off", aovs=aovs))


@pytest.mark.parametrize("name", ["caustic_mirror", "caustic_tumbler"])
def test_consistent_with_path_tracing(renderer, scenes, name):
    scene = scenes(name)
    reference = block_stats([render(renderer, scene, caustic="off", samples=1024, seed=s) for s in range(1, 17)])
    test = block_stats([render(renderer, scene, caustic="on", samples=64, seed=s) for s in range(1, 9)])
    assert_consistent(reference, test, name)


def channel_stats(images):
    """The mean of each quadrant and channel over the images, and its standard error."""
    values = np.array([i.reshape(2, i.shape[0] // 2, 2, i.shape[1] // 2, 3).mean(axis=(1, 3)) for i in images])
    return values.mean(0), values.std(0, ddof=1) / np.sqrt(len(values))


def test_consistent_with_dispersion(renderer, scenes):
    # Light paths through dispersive glass carry one wavelength each, as the
    # path tracer's do: the same light in every channel.
    scene = scenes("caustic_dispersive_tumbler")
    mr, sr = channel_stats([render(renderer, scene, caustic="off", samples=1024, seed=s) for s in range(1, 17)])
    mt, st = channel_stats([render(renderer, scene, caustic="on", samples=128, seed=s) for s in range(1, 17)])
    bound = 4.0 * np.sqrt(sr ** 2 + st ** 2) + 0.002 * np.abs(mr)
    assert np.all(np.abs(mt - mr) <= bound), (mr, mt, bound)
    assert not np.array_equal(render(renderer, scene, caustic="on"), render(renderer, scene, caustic="off"))


@pytest.mark.parametrize("mnee", ["off", "on"])
def test_consistent_with_mnee(renderer, scenes, mnee):
    # Paths through the glass ball that MNEE connects stay with it.
    scene = scenes("mnee_caustic")
    reference = block_stats([render(renderer, scene, caustic="off", mnee="on", samples=1024, seed=s)
                             for s in range(1, 17)])
    test = block_stats([render(renderer, scene, caustic="on", mnee=mnee, samples=64, seed=s) for s in range(1, 9)])
    assert_consistent(reference, test, f"mnee {mnee}")


def test_point_light(renderer, scenes):
    # The path tracer never reaches a point light: its caustic comes from the
    # light paths alone. The floor (the bottom half) matches a small sphere
    # light's of the same power.
    bottom = lambda image: image[image.shape[0] // 2:]  # noqa: E731
    reference = block_stats([render(renderer, scenes("caustic_mirror"), caustic="on", samples=64, seed=s)
                             for s in range(1, 9)], bottom)
    test = block_stats([render(renderer, scenes("caustic_point"), caustic="on", samples=64, seed=s)
                        for s in range(1, 9)], bottom)
    (mr, sr), (mt, st) = reference, test
    assert np.all(np.abs(mt - mr) <= 3.0 * np.sqrt(sr ** 2 + st ** 2) + 0.01 * mr), (mr, mt)
    off = render(renderer, scenes("caustic_point"), caustic="off", samples=64)
    assert bottom(render(renderer, scenes("caustic_point"), caustic="on", samples=64)).sum() > 1.01 * bottom(off).sum()


def test_light_paths_change_with_the_seed(renderer, scenes):
    # The path tracer never reaches the point light: on minus off at one seed
    # is the light paths' image alone, a different one at another seed.
    scene = scenes("caustic_point")
    caustic = [render(renderer, scene, caustic="on", seed=s) - render(renderer, scene, caustic="off", seed=s)
               for s in (1, 2)]
    assert caustic[0].sum() > 0 and caustic[1].sum() > 0
    assert np.abs(caustic[0] - caustic[1]).sum() > 0.2 * np.abs(caustic[0]).sum()
