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
    """The mean of each channel in the image's quadrants (or halves' halves)."""
    h, w, _ = image.shape
    return image.reshape(2, h // 2, 2, w // 2, 3).mean(axis=(1, 3))


def block_stats(images, part=lambda image: image):
    """The mean of each block and channel over the images, and its standard error."""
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


@pytest.fixture(scope="module")
def path_traced(renderer, scenes):
    """A scene's images from the path tracer alone, at many samples."""
    images = {}

    def get(name, mnee="off"):
        if (name, mnee) not in images:
            images[name, mnee] = [render(renderer, scenes(name), caustic="off", mnee=mnee, samples=1024, seed=s)
                                  for s in range(1, 17)]
        return images[name, mnee]

    return get


# Ordinary glass whose paths MNEE connects beside dispersive glass, which it
# leaves alone; a mesh prism that reflects an emissive triangle's light totally.
@pytest.mark.parametrize("name, mnee", [("caustic_dispersive_tumbler", "off"), ("caustic_mixed_glass", "off"),
                                        ("caustic_mixed_glass", "on"), ("caustic_prism", "off")])
def test_consistent_with_dispersion(renderer, scenes, path_traced, name, mnee):
    # Light paths through dispersive glass carry one wavelength each, as the
    # path tracer's do: the same light in every channel.
    scene = scenes(name)
    # MNEE finds the ordinary glass's caustic with the least noise.
    mr, sr = block_stats(path_traced(name, "on" if name == "caustic_mixed_glass" else "off"))
    mt, st = block_stats([render(renderer, scene, caustic="on", mnee=mnee, samples=128, seed=s) for s in range(1, 17)])
    bound = 4.0 * np.sqrt(sr ** 2 + st ** 2) + 0.002 * np.abs(mr)
    assert np.all(np.abs(mt - mr) <= bound), (mr, mt, bound)
    plain = render(renderer, scene, caustic="off", mnee=mnee)
    assert not np.array_equal(render(renderer, scene, caustic="on", mnee=mnee), plain)
    if mnee == "on":
        assert not np.array_equal(render(renderer, scene, caustic="off", mnee="off"), plain), "MNEE found no glass"


def test_dispersion_spreads_the_colours(renderer, scenes, path_traced):
    # The prism bends blue more than red: on the floor beside it (the columns
    # from 13 on hold no glass) the blue light's centre lies further to the
    # right, by the same distance as in the path tracer's image.
    def spread(images):
        light = np.array(images)[:, :, 13:].sum(axis=1)
        centre = (light * np.arange(light.shape[1])[:, None]).sum(axis=1) / light.sum(axis=1)
        values = centre[:, 2] - centre[:, 0]
        return values.mean(), values.std(ddof=1) / np.sqrt(len(values))

    on, on_error = spread([render(renderer, scenes("caustic_prism"), caustic="on", samples=128, seed=s)
                           for s in range(1, 17)])
    off, off_error = spread(path_traced("caustic_prism"))
    assert on > 0.1 and on > 5.0 * on_error, (on, on_error)
    assert abs(on - off) <= 4.0 * np.hypot(on_error, off_error), (on, on_error, off, off_error)


def test_clamp_spares_the_light_paths(renderer, scenes):
    # An indirect clamp limits each contribution. The path tracer finds the
    # small lamp through the glass in few, bright ones and loses most of the
    # caustic; the light paths bring it in many small ones below the limit. So
    # a clamped image with the pass is brighter than one without, on purpose.
    # (How much of each channel dispersive glass loses to a clamp, more than
    # ordinary glass and most in blue: tests/unit/integrator/caustic.cpp.)
    def lost(caustic):
        # One seed: the same paths, clamped or not.
        light = [np.mean([render(renderer, scenes("caustic_prism"), caustic=caustic, samples=128, seed=s,
                                 indirect_clamp=clamp) for s in range(1, 9)], axis=(0, 1, 2)) for clamp in (0.0, 10.0)]
        return 1.0 - light[1] / light[0]

    without, with_pass = lost("off"), lost("on")
    assert np.all(without > 0.25), without
    assert np.all(np.abs(with_pass) < 0.01), with_pass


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
