"""The studio backdrop (prism/backdrop.h; docs/backdrop.md): a curved
floor-to-wall sweep under a scene's geometry, with its own key light, dome and
framing camera, as ``PrismRT --backdrop``."""

from __future__ import annotations

import importlib
import os

from . import _prism

__all__ = ["add_backdrop", "remove_backdrop", "render_backdrop", "scene_bounds"]

_GLTF = (".gltf", ".glb")
_OBJ = (".obj",)


def scene_bounds(scene):
    """The world bounds of the scene's visible geometry, volumes left out, as
    ``((x0, y0, z0), (x1, y1, z1))``, or None for a scene without any."""
    return _prism.scene_bounds(scene._native)


def add_backdrop(scene, style: str = "light", *, up_axis: str = "y", bounds=None, aspect_ratio: float = 1.5,
                 dome: bool = True, azimuth: float = 0.0, facing=None, shape: str = "cyclorama",
                 light_bounce: str = "color", name: str = "backdrop") -> _prism.Backdrop:
    """Adds the studio backdrop under the scene's geometry. ``style``:
    "light" (light grey, cool key light) or "dark" (charcoal, warm key light).
    ``shape``: "cyclorama" (the default: the floor curves up into the wall) or
    "wall" (a flat vertical wall in a sharp corner, standing where the
    cyclorama's curve would start).
    ``light_bounce``: "color" (light the subject bounces to the backdrop keeps
    the subject's colour) or "neutral" (as bright, without that colour).
    ``up_axis``: "y" or "z", the scene's. ``bounds``: the subject's world
    bounds ``((x0, y0, z0), (x1, y1, z1))`` (default: scene_bounds). While it
    is on, only its key light and dome light the scene (``dome=False`` keeps
    the scene's environments). ``azimuth``: degrees the backdrop, its key
    light and its camera turn about the up axis, counter-clockwise seen from
    above (0: the wall at -Z, or +Y when Z is up). ``facing``: a point
    ``(x, y, z)``, usually your render camera's position; the backdrop first
    takes the quarter turn whose open side faces it, so its wall stays behind
    the subject, then turns by ``azimuth``. The backdrop's objects are named ``name``,
    ``<name>.instance``, ``<name>.material``, ``<name>.key`` and
    ``<name>.dome``; its framing camera, for ``aspect_ratio`` (width /
    height), is added as ``<name>.camera``. Call it once the scene is
    complete. Raises InvalidArgumentError for an empty scene or a second
    backdrop."""
    for suffix in ("", ".instance", ".material", ".key", ".dome", ".camera"):
        scene._check_name(name + suffix)
    backdrop = _prism.add_backdrop(scene._native, style, up_axis, bounds, float(aspect_ratio), bool(dome),
                                   float(azimuth), None if facing is None else tuple(float(c) for c in facing),
                                   shape, light_bounce)
    scene._register("mesh", backdrop.mesh, None, name)
    scene._register("instance", backdrop.instance, None, f"{name}.instance")
    scene._register("material", backdrop.material, None, f"{name}.material")
    for light in backdrop.lights:
        scene._register("light", light, None, f"{name}.key")
    if backdrop.environment.value:
        scene._register("environment", backdrop.environment, None, f"{name}.dome")
    scene.add_camera(backdrop.camera, name=f"{name}.camera")
    return backdrop


def remove_backdrop(scene, backdrop: _prism.Backdrop, *, name: str = "backdrop") -> None:
    """Removes a backdrop of add_backdrop and its camera; the scene's own
    lights and environments render again from the next commit."""
    _prism.remove_backdrop(scene._native, backdrop)
    handles = [backdrop.mesh, backdrop.instance, backdrop.material, *backdrop.lights, backdrop.environment]
    for entry in list(scene._entries.values()):
        if any(type(entry.handle) is type(h) and entry.handle.value == h.value for h in handles):
            del scene._entries[entry.name]
            del scene._by_handle[(entry.kind, entry.handle.value)]
    if f"{name}.camera" in scene:
        scene.remove(f"{name}.camera")


def render_backdrop(path, style: str = "light", *, width: int = 768, height: int = 512, samples: int | None = None,
                    device=None, renderer=None, up_axis: str | None = None, bounds=None, azimuth: float = 0.0,
                    shape: str = "cyclorama", light_bounce: str = "color", aovs=("color",), progress=None, **kwargs):
    """Renders a scene file (USD, .gltf/.glb or .obj) on the studio backdrop
    from its framing camera and returns the RenderResult: ``PrismRT --scene
    <path> --backdrop <style>`` in Python, with the CLI's defaults. A USD
    stage loads without its domes and cameras, and stands on its upAxis;
    glTF and OBJ on y. ``up_axis``, ``bounds``, ``azimuth``, ``shape`` and
    ``light_bounce``: as for add_backdrop. ``renderer``: a Renderer to reuse (default: a new one from
    the environment). Other keywords are create_session's
    (``seed=1, adaptive_threshold=0``, ...)."""
    from ._api import Renderer
    renderer = renderer if renderer is not None else Renderer()
    renderer.prepare_device(device)
    scene = renderer.create_scene()
    path = os.fspath(path)
    extension = os.path.splitext(path)[1].lower()
    axis = "y"
    # Unmerged, so that the scene's bounds are the command line's to the bit.
    if extension in _GLTF:
        importlib.import_module(".gltf", __package__)._load(scene, path, merge=False)
    elif extension in _OBJ:
        importlib.import_module(".obj", __package__)._load(scene, path, merge=False)
    else:
        usd = importlib.import_module(".usd", __package__)
        usd.load(scene, path, domes=False, cameras=False)
        axis = usd.stage_up_axis(path)
    add_backdrop(scene, style, up_axis=up_axis or axis, bounds=bounds, aspect_ratio=width / height, azimuth=azimuth,
                 shape=shape, light_bounce=light_bounce)
    scene.commit()
    if samples is not None:
        kwargs["samples"] = samples
    session = renderer.create_session(scene, device=device, width=width, height=height, camera="backdrop.camera",
                                      aovs=aovs, **kwargs)
    return session.render(progress)
