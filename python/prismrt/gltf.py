"""glTF 2.0 files into a prismrt scene (prism_gltf; docs/gltf.md)."""

from __future__ import annotations

import os

from . import _prism
from ._scene_files import usd_loader

__all__ = ["load", "camera", "GltfCameraInfo"]

GltfCameraInfo = _prism.GltfCameraInfo


def load(scene, path, *, name: str | None = None, light_scale: float = 1.0,
         variant: str = "") -> _prism.GltfLoadResult:
    """Adds the default scene of a .gltf or .glb file: the mesh of its triangles
    placed once (``name``, default ``gltf<N>``), an instance of it
    (``<name>.instance``), its materials (compiled at commit) and its
    KHR_lights_punctual lights. Meshes that several nodes place are further
    meshes with instances in the scene, not registered by name here. As in the
    command line, the file loads through OpenUSD's plugin for glTF when there is
    one, else through the built-in loader (docs/gltf.md).
    ``light_scale`` multiplies the lights (--gltf-light-scale; 1 / 683 gives the
    Blender importer's lumens-to-watts conversion); ``variant``
    draws a KHR_materials_variants variant by name (--gltf-variant). The
    result's ``cameras`` lists the file's cameras (not added to the scene; see
    ``camera``). Raises NotFoundError or InvalidArgumentError."""
    result = _load(scene, path, light_scale, variant)
    _register(scene, "gltf", result, name)
    return result


def _load(scene, path, light_scale=1.0, variant="", merge=True):
    path = os.fspath(path)
    usd = usd_loader(path, (".gltf", ".glb"))
    if usd is not None:
        return usd.load_gltf(scene._native, path, float(light_scale), str(variant), merge)
    return _prism.load_gltf(scene._native, path, float(light_scale), str(variant))


def camera(result, name, width: int, height: int) -> _prism.CameraDesc:
    """The camera of a load's result that the command line's ``--camera``
    names (by name, else by index; ``name`` may be an int), for a ``width`` x
    ``height`` image: the file's vertical field of view (or magnification)
    with the image's aspect ratio. Pass it as a session's ``camera``. Raises
    NotFoundError listing the cameras."""
    cameras = result.cameras if hasattr(result, "cameras") else list(result)
    info = _prism.find_gltf_camera(cameras, str(name))
    return _prism.gltf_camera_for_image(info, int(width), int(height))


def _register(scene, prefix: str, result, name) -> None:
    if name is None:
        n = 0
        while f"{prefix}{n}" in scene:
            n += 1
        name = f"{prefix}{n}"
    if result.mesh:  # a file of lines has none
        scene._register("mesh", result.mesh, None, name)
    scene._register("instance", result.instance, None, f"{name}.instance")
