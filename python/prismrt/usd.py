"""USD stages into a prismrt scene (prism_usd; docs/python.md).

``load(scene, source)`` takes a file path, or a ``pxr.Usd.Stage`` of the
same USD build that prismrt.usd links (in a build tree: the build's USD,
whose Python bindings ``prism_env.ps1`` puts on PYTHONPATH). Unsaved edits
of a stage render:

- a stage in ``UsdUtils.StageCache`` is looked up there by its id (the
  StageCache path of docs/python.md; the caller owns the entry);
- any other stage is read through a second stage over its open layers (root
  and session layer, found with their edits in the layer registry). prismrt
  does not insert it into the cache: USD's Python bindings hand a stage's
  ownership to the cache on insert, so erasing it again would close it.

The USD libraries are shared with ``pxr`` in one process, so a ``pxr`` of
another USD build would crash rather than fail: importing this module checks
that an already-imported ``pxr`` reports the version prismrt.usd was built
with and loaded the same ``usd_usd`` library, and raises ImportError
otherwise. Import ``pxr`` before PySide6 (PySide6 ships an old msvcp140.dll).

The wheel carries its own USD build (not namespaced yet; docs/python.md):
pass file paths, and do not import another ``pxr`` in the same process.
"""

from __future__ import annotations

import importlib.util
import os
import sys

from . import _dll  # DLL directories first
from ._api import Scene

__all__ = ["load", "load_cached", "load_camera", "default_dome_texture", "check_pxr", "LoadResult",
           "load_material_preview", "material_preview_scene", "preview_material", "MaterialPreview",
           "stage_up_axis", "resolve_render_settings", "ResolvedRenderSettings", "RenderProductSpec",
           "RenderVarSpec", "data_window_pixels", "write_product"]


def _loaded_module(name: str) -> str | None:
    """The file of a loaded module (Windows, macOS and Linux), or None."""
    if sys.platform.startswith("linux"):
        # The mapped files of this process.
        try:
            with open("/proc/self/maps", encoding="utf-8", errors="replace") as maps:
                for line in maps:
                    fields = line.split(None, 5)
                    if len(fields) == 6:
                        path = fields[5].strip()
                        if path.startswith("/") and os.path.basename(path) == name:
                            return path
        except OSError:
            pass
        return None
    if sys.platform == "darwin":
        import ctypes
        process = ctypes.CDLL(None)
        process._dyld_image_count.restype = ctypes.c_uint32
        process._dyld_get_image_name.restype = ctypes.c_char_p
        process._dyld_get_image_name.argtypes = [ctypes.c_uint32]
        for index in range(process._dyld_image_count()):
            image = process._dyld_get_image_name(index)
            if image and os.path.basename(os.fsdecode(image)) == name:
                return os.fsdecode(image)
        return None
    if sys.platform != "win32":
        return None
    import ctypes
    from ctypes import wintypes
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.GetModuleHandleW.restype = wintypes.HMODULE
    kernel32.GetModuleHandleW.argtypes = [wintypes.LPCWSTR]
    kernel32.GetModuleFileNameW.restype = wintypes.DWORD
    kernel32.GetModuleFileNameW.argtypes = [wintypes.HMODULE, wintypes.LPWSTR, wintypes.DWORD]
    handle = kernel32.GetModuleHandleW(name)
    if not handle:
        return None
    buffer = ctypes.create_unicode_buffer(32768)
    length = kernel32.GetModuleFileNameW(handle, buffer, len(buffer))
    return buffer.value[:length] if length else None


def _same_file(a: str, b: str) -> bool:
    try:
        return os.path.samefile(a, b)
    except OSError:
        return os.path.normcase(os.path.abspath(a)) == os.path.normcase(os.path.abspath(b))


def check_pxr() -> None:
    """Raises ImportError when an imported ``pxr`` is not the USD build
    prismrt.usd links (version, and on Windows, macOS and Linux the loaded usd_usd library)."""
    if "pxr" not in sys.modules:
        return
    try:
        from . import _build_config
    except ImportError:
        _build_config = None
    from pxr import Usd
    found = tuple(Usd.GetVersion())
    expected = tuple(getattr(_build_config, "USD_VERSION", ())) or (
        tuple(_native.pxr_version()) if "_native" in globals() else ())
    if expected and found != expected:
        raise ImportError(
            f"prismrt.usd was built with USD {'.'.join(map(str, expected))} but the imported pxr is USD "
            f"{'.'.join(map(str, found))} ({os.path.dirname(sys.modules['pxr'].__file__)}): both must be the "
            "same USD build in one process (docs/python.md)")
    library = getattr(_build_config, "USD_LIBRARY", "")
    library = _dll.package_path(library) if library else ""
    if not library or not sys.platform.startswith(("win32", "darwin", "linux")):
        return
    loaded = _loaded_module(os.path.basename(library))
    if loaded is None:
        # `from pxr import Usd` above loads the usd library of a split USD build: a pxr that did
        # not is another build, for example usd-core's single monolithic library, whose symbols
        # would clash with prismrt.usd's USD in one process.
        raise ImportError(
            f"the imported pxr ({os.path.dirname(sys.modules['pxr'].__file__)}) did not load "
            f"{os.path.basename(library)}: it is another USD build, and prismrt.usd links {library}: both "
            "must be the same USD build in one process (docs/python.md)")
    if not _same_file(loaded, library):
        raise ImportError(
            f"the imported pxr loaded {loaded}, but prismrt.usd links {library}: both must be the same USD "
            "build in one process (docs/python.md)")


def _add_usd_directories() -> None:
    """A wheel's private USD (its DLLs and plug-in resources) is found only
    once prismrt.usd is imported, so ``import prismrt`` loads no USD."""
    try:
        from . import _build_config
    except ImportError:
        return
    _dll.add_directories(getattr(_build_config, "USD_DLL_DIRECTORIES", ()))


check_pxr()  # before prism_usd.dll loads (it would reuse an already-loaded usd_usd.dll)
_add_usd_directories()
from . import _prism_usd as _native  # noqa: E402
# A wheel ships USD without its Python bindings (pxr): OpenUSD would warn
# once per USD library that pxr is missing whenever a USD plug-in loads.
if importlib.util.find_spec("pxr") is None:
    _native.filter_missing_pxr_warnings()

LoadResult = _native.LoadResult
MaterialPreview = _native.MaterialPreview
ResolvedRenderSettings = _native.ResolvedRenderSettings
RenderProductSpec = _native.RenderProductSpec
RenderVarSpec = _native.RenderVarSpec
data_window_pixels = _native.data_window_pixels
write_product = _native.write_product
default_dome_texture = _native.default_dome_texture
material_preview_scene = _native.material_preview_scene


def _time(time):
    """None (USD's default time), a number, or a pxr Usd.TimeCode."""
    if time is None:
        return None
    if hasattr(time, "IsDefault"):
        return None if time.IsDefault() else float(time.GetValue())
    return float(time)


def _purposes(values) -> list[str]:
    return [str(v) for v in (values or [])]


def _shutter(shutter):
    """None, a Shutter, or an (open, close) pair."""
    if shutter is None:
        return None
    from . import _prism
    if isinstance(shutter, _prism.Shutter):
        return shutter
    open_, close = shutter
    return _prism.Shutter(open=float(open_), close=float(close))


def load(scene: Scene, source, *, time=None, binding_purposes=(), included_purposes=(), domes: bool = True,
         cameras: bool = True, shutter=None, camera_shutters: bool = True,
         material_overrides=None, shadow_catchers=()) -> "LoadResult":
    """Adds a USD stage to ``scene``: its gprims (meshes, implicit surfaces,
    spheres; instancing, skinning, GeomSubsets, primvars), UsdShade
    materials (compiled here), UsdLux lights with linking, domes (``domes``)
    and cameras (``cameras``; named by prim path, see ``result.cameras``).
    ``source``: a file path or a pxr ``Usd.Stage`` (through
    UsdUtils.StageCache). ``time``: a time code (default: USD's default).
    ``shutter``: an open shutter (a Shutter or ``(open, close)`` time code
    offsets, with a numeric ``time``) also reads the transforms, points and
    instances that move over it, and the cameras' motion, as time samples
    (motion blur, docs/motion_blur.md); None: with a numeric ``time``,
    motion over the union of the stage's cameras' authored shutters (one
    instant when they author none). ``camera_shutters`` False: the one
    instant instead (C++ ``LoadOptions::cameraShutters``).
    ``material_overrides``: a mapping from a prim path to a material of
    ``scene`` (a handle or its name) that replaces the bound material of the
    gprims at or under that path, their GeomSubsets too; the longest
    matching path wins (C++ ``LoadOptions::materialOverrides``).
    ``shadow_catchers``: prim paths whose gprims, at or under them, are
    shadow catchers (``InstanceDesc.shadow_catcher``), as
    ``primvars:prism:shadowCatcher = true`` makes them.

    The stage's UsdRenderSettings are never read here (camera, resolution,
    purposes, ``prism:*`` settings): resolve_render_settings gives them, as
    the command line applies them, to pass on."""
    if isinstance(source, (str, os.PathLike)):
        def call(arguments):
            return _native.load(scene._native, os.fspath(source), *arguments)
    else:
        def call(arguments):
            return _with_stage(source, lambda stage_id: _native.load_cached(scene._native, stage_id, *arguments),
                               lambda root, session: _native.load_layers(scene._native, root, session, *arguments))
    return _load(scene, call, time=time, binding_purposes=binding_purposes, included_purposes=included_purposes,
                 domes=domes, cameras=cameras, shutter=shutter, camera_shutters=camera_shutters,
                 material_overrides=material_overrides, shadow_catchers=shadow_catchers)


def _overrides(scene, overrides) -> list:
    """[(prim path, MaterialId)] of a mapping (or pairs) of paths and materials."""
    from . import _prism
    pairs = overrides.items() if hasattr(overrides, "items") else (overrides or ())
    return [(str(path), scene._handle(material, _prism.MaterialId)) for path, material in pairs]


def _load(scene, call, *, time=None, binding_purposes=(), included_purposes=(), domes=True, cameras=True,
          shutter=None, camera_shutters=True, material_overrides=None, shadow_catchers=()):
    result = call((_time(time), _purposes(binding_purposes), _purposes(included_purposes), domes, cameras,
                   _shutter(shutter), bool(camera_shutters), _overrides(scene, material_overrides),
                   [str(path) for path in shadow_catchers]))
    for path, camera in result.cameras.items():
        if path not in scene:
            scene._register("camera", camera, scene._native.camera(camera), path)
    return result


def resolve_render_settings(source, *, settings_prim: str | None = None, output_directory=None,
                            strict: bool = False) -> "ResolvedRenderSettings":
    """A USD stage's RenderSettings prim as the command line applies it:
    the prim's view (camera, resolution, data window), its raster products,
    purposes, rendering colour space and ``prism:*`` settings.
    ``source``: a file path or a pxr ``Usd.Stage`` (as load()).
    ``settings_prim``: the prim's path (default: the stage's
    renderSettingsPrimPath); a stage without one gives an empty
    ``settings_prim`` and no settings. ``output_directory``: what relative
    product names resolve against. ``strict``: an attribute no setting uses
    raises instead of a warning (``result.warnings``).

    The fields that the prim does not author are None. ``apply_to`` writes
    the authored ones into a RendererOptions, SceneOptions, RenderSettings or
    SessionOptions; start from their ``from_environment()`` values and set
    your own choices after it (the command line's precedence: flag >
    RenderSettings prim > environment > default). Pass
    ``included_purposes`` and ``material_binding_purposes`` to load() and
    load the view's camera with load_camera(source, result.view.camera).
    Raises InvalidArgumentError for a settings_prim that is not a
    RenderSettings prim or an unusable setting value."""
    prim = "" if settings_prim is None else str(settings_prim)
    directory = "" if output_directory is None else os.fspath(output_directory)
    if isinstance(source, (str, os.PathLike)):
        return _native.resolve_render_settings(os.fspath(source), prim, directory, strict)
    return _with_stage(source,
                       lambda stage_id: _native.resolve_render_settings_cached(stage_id, prim, directory, strict),
                       lambda root, session: _native.resolve_render_settings_layers(root, session, prim, directory,
                                                                                    strict))


def stage_up_axis(path) -> str:
    """A USD file's upAxis: "y" or "z" (USD's fallback, y, when unauthored)."""
    return _native.stage_up_axis(os.fspath(path))


def load_camera(source, camera: str, *, time=None, shutter=None):
    """A USD camera (prim path) of a file or stage as a CameraDesc, with its
    exposure and authored shutter; with an open ``shutter`` (and a numeric
    ``time``), a moving camera's transform samples over it."""
    s = _shutter(shutter)
    if isinstance(source, (str, os.PathLike)):
        return _native.load_camera(os.fspath(source), str(camera), _time(time), s)
    return _with_stage(source, lambda stage_id: _native.load_camera_cached(stage_id, str(camera), _time(time), s),
                       lambda root, session: _native.load_camera_layers(root, session, str(camera), _time(time), s))


def _with_stage(stage, cached, layers):
    """``cached(stage_id)`` for a stage in UsdUtils.StageCache, else
    ``layers(root_identifier, session_identifier)``."""
    check_pxr()
    from pxr import Usd, UsdUtils
    if not isinstance(stage, Usd.Stage):
        raise TypeError(f"expected a file path or a pxr Usd.Stage, got {type(stage).__name__}")
    stage_id = UsdUtils.StageCache.Get().GetId(stage)
    if stage_id.IsValid():
        return cached(stage_id.ToLongInt())
    session = stage.GetSessionLayer()
    return layers(stage.GetRootLayer().identifier, session.identifier if session else "")


def _material_desc(material, material_name, search_path):
    """A MaterialDesc of a .mtlx path, MaterialX XML text or a ``MaterialX.Document``."""
    from . import _prism
    desc = _prism.MaterialDesc()
    if isinstance(material, _prism.MaterialDesc):
        desc = material
    elif hasattr(material, "getMaterialNodes"):
        import MaterialX  # the caller's MaterialX; serialised here (as Scene.add_material)
        desc.kind, desc.document = "materialx_string", MaterialX.writeToXmlString(material)
        # Textures resolve against the document's own file, when it has one.
        source = material.getSourceUri() if hasattr(material, "getSourceUri") else ""
        if search_path is None and source and os.path.isfile(source):
            search_path = os.path.dirname(os.path.abspath(source))
    elif isinstance(material, str) and material.lstrip().startswith("<"):
        desc.kind, desc.document = "materialx_string", material
    elif isinstance(material, (str, os.PathLike)):
        desc.kind, desc.path = "materialx_file", os.fspath(material)
    else:
        raise TypeError("expected a .mtlx or .mtl path, MaterialX XML text, a MaterialX.Document or a MaterialDesc, got "
                        f"{type(material).__name__}")
    if material_name is not None:
        desc.material_name = str(material_name)
    if search_path is not None:
        desc.search_path = os.fspath(search_path)
    return desc


def load_material_preview(scene: Scene, material, *, material_name: str | None = None, search_path=None,
                          scene_file=None, time=None, name: str | None = None, export_mtlx=None) -> "MaterialPreview":
    """Adds the built-in material preview to ``scene``: the USD-WG
    StandardShaderBall (subdivision surfaces) in the asset's lit box, with
    ``material`` bound to the ball's surface, and the asset's camera
    (``result.camera``; named ``preview_camera``). ``material``: a .mtlx
    path, MaterialX XML text, a ``MaterialX.Document`` or the path of a
    Wavefront .mtl file (converted to MaterialX; ``export_mtlx``: a file the
    converted document is also written to); ``material_name`` picks one of its materials (default: the first; see
    ``result.document_materials``). The material is named ``name`` (default:
    ``preview_material``). ``scene_file``: another preview stage with the
    same prims (default: the shipped one). Raises NotFoundError for a
    missing file or an unknown ``material_name``, InvalidArgumentError for a
    document without materials. The caller commits and renders."""
    mtl = None
    if isinstance(material, (str, os.PathLike)) and os.fspath(material).lower().endswith(".mtl"):
        from . import obj
        mtl = obj.load_material(scene, material, name=material_name, search_path=search_path, export_mtlx=export_mtlx)
        desc = mtl.desc
    elif export_mtlx is not None:
        from .errors import InvalidArgumentError
        raise InvalidArgumentError("only the material of a .mtl file can be exported to MaterialX")
    else:
        desc = _material_desc(material, material_name, search_path)
    material_label = name if name is not None else "preview_material"
    scene._check_name(material_label)
    scene._check_name("preview_camera")
    preview = _native.load_material_preview(scene._native, desc, os.fspath(scene_file) if scene_file else "",
                                            _time(time))
    if mtl is not None:
        preview.material_name, preview.document_materials = mtl.name, mtl.names
    scene._register("material", preview.material, desc, material_label)
    scene._register("camera", preview.camera, preview.camera_desc, "preview_camera")
    return preview


def preview_material(material, *, material_name: str | None = None, width: int = 512, height: int = 512,
                     samples: int | None = None, device=None, renderer=None, search_path=None,
                     aovs=("color",), progress=None, export_mtlx=None, **kwargs):
    """Renders ``material`` (a .mtlx path, MaterialX XML text, a
    ``MaterialX.Document`` or a .mtl path, with load_material_preview's
    ``export_mtlx``) on the built-in shaderball and returns the
    RenderResult: ``PrismRT --material`` in Python, with the CLI's defaults.
    ``renderer``: a Renderer to reuse (default: a new one
    from the environment). Other keywords are create_session's
    (``seed=1, adaptive_threshold=0``, ...)."""
    from ._api import Renderer
    renderer = renderer if renderer is not None else Renderer()
    renderer.prepare_device(device)
    scene = renderer.create_scene()
    preview = load_material_preview(scene, material, material_name=material_name, search_path=search_path,
                                    export_mtlx=export_mtlx)
    scene.commit()
    if samples is not None:
        kwargs["samples"] = samples
    session = renderer.create_session(scene, device=device, width=width, height=height, camera=preview.camera,
                                      aovs=aovs, **kwargs)
    return session.render(progress)


def load_cached(scene: Scene, stage_id, **kwargs) -> "LoadResult":
    """As load(), for the stage of UsdUtils.StageCache with this id
    (``UsdStageCache.Id`` or its ``ToLongInt()``)."""
    stage_id = stage_id.ToLongInt() if hasattr(stage_id, "ToLongInt") else int(stage_id)
    return _load(scene, lambda arguments: _native.load_cached(scene._native, stage_id, *arguments), **kwargs)
