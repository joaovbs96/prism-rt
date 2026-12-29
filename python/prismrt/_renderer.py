"""Renderer, clear_cache and devices, and the bridge from the renderer's
log to Python logging (prismrt._api re-exports them)."""

from __future__ import annotations

import atexit
import logging
import os
from typing import Callable

from . import _dll, _prism
from ._buffers import _output_descs, _set_fields, _copy
from ._scene import Scene
from . import _session as _session_module
from ._session import Session
from .errors import InvalidArgumentError, denoiser_hint


logger = logging.getLogger("prismrt")

_LOG_LEVELS = {
    _prism.LogLevel.Debug: logging.DEBUG,
    _prism.LogLevel.Info: logging.INFO,
    _prism.LogLevel.Warning: logging.WARNING,
    _prism.LogLevel.Error: logging.ERROR,
}


def _log_to_logging(level, category: str, message: str) -> None:
    name = f"prismrt.{category}" if category else "prismrt"
    logging.getLogger(name).log(_LOG_LEVELS.get(level, logging.WARNING), "%s", message)


# ── Renderer ────────────────────────────────────────────────────────────

class Renderer:
    """A renderer: colour management, the material system, textures, logging.
    Several renderers per process are allowed; there is no global state.

    ``env``: start from the environment's options (OCIO, PRISM_*) or the
    built-in defaults; also for the scenes and sessions it creates
    (``SceneOptions.from_environment()``, ``SessionOptions.from_environment()``). ``log``: True sends diagnostics to the Python logger
    ``prismrt`` (default), a callable ``log(level, category, message)``
    receives them, False leaves them on standard error. Other keywords set
    RendererOptions fields: ``working_space``, ``color_config``, ``display``,
    ``view``, ``output_space`` (the scene-linear space of written EXR images;
    empty: the working space; ``--output-space``), ``cache_directory``, ``cache`` (False: no persistent caches,
    ``PRISM_CACHE=off``; process-wide, docs/caches.md), ``disable_vulkan``,
    ``log_level``, ``materialx_libraries``, ``sss_fallback``,
    ``untagged_colors`` (``"lin_rec709"``, the default, or ``"working"``:
    what colours authored without a colour space are read as;
    ``PRISM_UNTAGGED_COLORS``; docs/color_management.md), ``media_units``
    (``"scene"``, the default: media lengths and coefficients in scene units,
    or ``"auto"``: each in its specification's unit, converted with the
    scene's ``SceneOptions.meters_per_unit``; ``PRISM_MEDIA_UNITS``;
    docs/site/media_units.md), ``compile_mode``
    (``"auto"``, the default: class parameters no material rebinds are folded
    into the compiled code, ``"class"`` or ``"shared"``: one program per material class; ``PRISM_MDL_COMPILE_MODE``),
    ``threads`` (CPU threads for rendering and loading; ``PRISM_THREADS``;
    default all). The cache policy keywords (machine-wide, docs/caches.md):
    ``cache_budget_gb``, ``shader_cache_budget_gb``, ``session_cache_gb``,
    ``cache_max_age_days``, ``shader_cache_max_age_days``,
    ``cache_recent_use_hours``, ``cache_min_free_gb``; unset ones follow the
    environment (``PRISM_DISK_CACHE_GB``, ...), then the defaults."""

    def __init__(self, options: _prism.RendererOptions | None = None, *, env: bool = True,
                 log: bool | Callable = True, working_space: str | None = None, color_config: str | None = None,
                 display: str | None = None, view: str | None = None, output_space: str | None = None,
                 cache_directory=None,
                 disable_vulkan: bool | None = None, log_level=None, materialx_libraries: str | None = None,
                 sss_fallback: bool | None = None, untagged_colors: str | None = None,
                 media_units: str | None = None, cache: bool | None = None, threads: int | None = None, compile_mode: str | None = None,
                 cache_budget_gb: float | None = None, shader_cache_budget_gb: float | None = None,
                 session_cache_gb: float | None = None, cache_max_age_days: int | None = None,
                 shader_cache_max_age_days: int | None = None, cache_recent_use_hours: int | None = None,
                 cache_min_free_gb: float | None = None):
        if options is None:
            options = _prism.RendererOptions.from_environment() if env else _prism.RendererOptions()
            if _dll.PACKAGED and not options.materials.materialx_libraries:
                # A wheel's own MaterialX libraries (env=False, or the variable set empty).
                options.materials.materialx_libraries = _dll.DEFAULTS.get("PRISM_MATERIALX_LIBRARY_PATH", "")
                options.materials.materialx_mdl_path = _dll.DEFAULTS.get("PRISM_MATERIALX_MDL", "")
        if working_space is not None:
            options.color.working_space = working_space
        if color_config is not None:
            options.color.config = color_config
        if display is not None:
            options.color.display = display
        if view is not None:
            options.color.view = view
        if output_space is not None:
            options.color.output_space = output_space
        if cache_directory is not None:
            options.cache_directory = os.fspath(cache_directory)
        if cache is not None:
            options.cache_enabled = bool(cache)
        if disable_vulkan is not None:
            options.devices.disable_vulkan = disable_vulkan
        if log_level is not None:
            options.log_level = log_level
        if materialx_libraries is not None:
            options.materials.materialx_libraries = materialx_libraries
        if sss_fallback is not None:
            options.materials.sss_fallback = sss_fallback
        if untagged_colors is not None:
            options.materials.untagged_colors = untagged_colors
        if media_units is not None:
            if media_units not in ("scene", "auto"):
                raise InvalidArgumentError("media_units must be 'scene' or 'auto'")
            options.materials.media_units = media_units
        if threads is not None:
            options.limits.threads = threads
        for name, value in (("cache_budget_gb", cache_budget_gb),
                            ("shader_cache_budget_gb", shader_cache_budget_gb),
                            ("session_cache_gb", session_cache_gb), ("cache_max_age_days", cache_max_age_days),
                            ("shader_cache_max_age_days", shader_cache_max_age_days),
                            ("cache_recent_use_hours", cache_recent_use_hours),
                            ("cache_min_free_gb", cache_min_free_gb)):
            if value is not None:
                _prism._set_field(options.limits, name, value)
        if compile_mode is not None:
            modes = {"auto": _prism.CompileMode.Auto, "class": _prism.CompileMode.Class,
                     "shared": _prism.CompileMode.Shared}
            if compile_mode not in modes:
                raise InvalidArgumentError("compile_mode must be 'auto', 'class' or 'shared'")
            options.materials.compile_mode = modes[compile_mode]
        sink = _log_to_logging if log is True else (log if callable(log) else None)
        self._native = _prism.Renderer(options, sink)
        # Scenes and sessions take the same environment variables as the
        # renderer (PRISM_SUBDIVISION_LEVEL, PRISM_DEVICE, ...).
        self._env = env

    @property
    def options(self) -> _prism.RendererOptions:
        return self._native.options

    def color(self) -> _prism.ColorInfo:
        return self._native.color()

    def devices(self) -> list[_prism.DeviceInfo]:
        """Devices this build and machine can create, the CPU last."""
        return self._native.devices()

    def capabilities(self) -> _prism.Capabilities:
        return self._native.capabilities()

    def stats(self) -> _prism.RendererStats:
        return self._native.stats()

    def create_scene(self, options: _prism.SceneOptions | None = None, **fields) -> "Scene":
        """A scene of this renderer; keywords set SceneOptions fields.
        ``material_outputs``: material AOVs of every material that has the
        source (USD, glTF and OBJ materials too), as ``add_material``'s
        ``outputs`` (a dict ``{name: source}``, names or MaterialOutputDesc).
        A scene with no lights, emissive geometry or environment is lit by USD's
        default dome (``default_dome=False``: black), as on the command line."""
        if "material_outputs" in fields:
            fields = dict(fields, material_outputs=_output_descs(fields["material_outputs"]))
        if options is None:
            options = _prism.SceneOptions.from_environment() if self._env else _prism.SceneOptions.built_in()
        options = _set_fields(options, fields, "create_scene")
        if options.default_dome and not options.default_dome_texture:
            _load_default_dome_lookup()
        return Scene(self, self._native.create_scene(options))

    def prepare_device(self, device=None, *, settings=None, **render_settings) -> None:
        """Starts creating the device of a later session and returns at once.
        Called before the scene loads, it lets a GPU device compile shaders
        while the materials load; images are unchanged. The next
        ``create_session`` with the same ``device`` takes it, once, and
        reports its errors and fallbacks. ``device``: as for
        ``create_session`` (default ``PRISM_DEVICE``, else "auto"); "cpu"
        needs no preparation. ``settings`` and keywords: the session's
        RenderSettings, a hint of the shaders it needs."""
        o = _prism.SessionOptions.from_environment() if self._env else _prism.SessionOptions.built_in()
        if device is not None:
            o.device = device
        if settings is not None or render_settings:
            o.settings = _set_fields(_copy(settings if settings is not None else o.settings), render_settings,
                                     "prepare_device")
        self._native.prepare_device(o.device, o.settings)

    def create_session(self, scene: "Scene", options: _prism.SessionOptions | None = None, *,
                       device=None, allow_fallback: bool | None = None, width: int | None = None,
                       height: int | None = None, camera=None, aovs=None, settings=None, denoise=None,
                       denoised_color: bool | None = None, data_window=None, pixel_aspect_ratio: float | None = None,
                       conform_policy=None, progressive=None, material_aovs=None,
                       uv_layout=None, **render_settings) -> "Session":
        """A session rendering ``scene`` on ``device`` ("auto", "cpu", "vulkan",
        "metal"; default ``PRISM_DEVICE``, else "auto"). ``camera``: a CameraId, a camera's name (USD cameras: their
        prim path) or a CameraDesc. ``settings``: a RenderSettings, and/or its
        fields as keywords (``samples=64, seed=1``). ``aovs``: AOVs to render,
        as ``prismrt.Aov`` members or Hydra token strings ("color", "albedo",
        "normal", "cameraDepth", "primId", ...), also the keys of
        ``result.aovs``. Note "depth" is normalised device depth (about 1.0
        everywhere), not a distance: use "cameraDepth" for the distance along
        the view axis. ``denoise``: True or
        DenoiseSettings. ``material_aovs``: names of materials' declared
        outputs (``add_material(outputs=...)``), rendered by ``render()`` into
        ``result.material_aovs``. ``uv_layout``: a UvLayout; ``render()`` then
        renders its texels (geometric and material AOVs) instead of the camera
        (texture baking, docs/python.md). A device named here or by
        ``PRISM_DEVICE`` that is missing raises UnsupportedError unless
        ``allow_fallback`` is true (default: false, or what ``options`` says);
        "auto" falls back to the CPU device. A fallback warns."""
        if options is None:
            o = _prism.SessionOptions.from_environment() if self._env else _prism.SessionOptions.built_in()
        else:
            o = options
        if device is not None:
            o.device = device
        if allow_fallback is not None:
            o.allow_fallback = allow_fallback
        if width is not None:
            o.width = width
        if height is not None:
            o.height = height
        if camera is not None:
            if isinstance(camera, _prism.CameraDesc):
                o.camera_desc = camera
            else:
                o.camera = scene._handle(camera, _prism.CameraId)
        if aovs is not None:
            o.aovs = aovs
        if material_aovs is not None:
            o.material_aovs = list(material_aovs)
        if settings is not None or render_settings:
            base = settings if settings is not None else o.settings
            o.settings = _set_fields(_copy(base), render_settings, "create_session")
        if denoise is not None:
            o.denoise = _prism.DenoiseSettings() if denoise is True else (None if denoise is False else denoise)
        if denoised_color is not None:
            o.denoised_color = denoised_color
        if data_window is not None:
            o.data_window = data_window if isinstance(data_window, _prism.Window) else _prism.Window(
                **dict(zip(("x", "y", "width", "height"), data_window)))
        if pixel_aspect_ratio is not None:
            o.pixel_aspect_ratio = pixel_aspect_ratio
        if conform_policy is not None:
            o.conform_policy = conform_policy
        if progressive is not None:
            o.progressive = progressive
        if uv_layout is not None:
            o.uv_layout = uv_layout
        with denoiser_hint():
            native = self._native.create_session(scene._native, o)
        return Session(self, scene, native)

    def __repr__(self) -> str:
        color = self.color()
        return f"Renderer(working_space={color.working_space!r}, view={color.view!r})"



def _load_default_dome_lookup() -> None:
    """Loads prismrt.usd when it can be: the USD module registers USD's default
    dome texture (hdx's StinsonBeach.hdr) for scenes with no texture of their
    own. Without USD, PrismRT's own default dome texture lights the scene."""
    try:
        from . import usd  # noqa: F401
    except Exception:  # noqa: BLE001 - no USD in this installation
        pass


def clear_cache(kind: str | None = None, *, cache_directory=None) -> _prism.CacheClearResult:
    """Removes cached files: ``kind`` is ``"textures"``, ``"materials"``,
    ``"shaders"`` or None / ``"all"``, from ``cache_directory`` (default: the
    process's cache directory, ``PRISM_CACHE_DIR`` or
    ``default_cache_directory()``). Files that running PrismRT processes use
    stay: the result counts them (``skipped_in_use``, ``skipped_locked``) and
    lists the processes (``locking_processes``). Docs: docs/caches.md."""
    if kind is not None and kind not in ("textures", "materials", "shaders", "all"):
        raise InvalidArgumentError("kind must be 'textures', 'materials', 'shaders' or 'all'")
    return _prism._clear_cache(kind or "", os.fspath(cache_directory) if cache_directory is not None else "")


def trim_cache(*, cache_directory=None) -> _prism.CacheTrimResult:
    """Trims the persistent caches now, as the automatic clean-ups do: old
    files, then the least recently used files that no running PrismRT process
    uses, until each pool is within its budget (docs/caches.md)."""
    return _prism._trim_cache(os.fspath(cache_directory) if cache_directory is not None else "")


def cache_info(*, cache_directory=None) -> _prism.CacheInfo:
    """The state of the persistent caches: pools, budgets, free space and the
    running processes that use them. Reads only."""
    return _prism._cache_info(os.fspath(cache_directory) if cache_directory is not None else "")


# A clean release at exit: this process's cache files become removable by
# any PrismRT process, and a short trim runs. Only once the running sessions
# are stopped (they may still read cache files), so one hook does both:
# atexit runs the hooks last registered first, which would otherwise release
# before the sessions stop.
def _stop_sessions_and_release_cache() -> None:
    _session_module._stop_sessions()
    try:
        _prism.release_cache()
    except BaseException:  # noqa: BLE001 - shutting down
        pass


atexit.unregister(_session_module._stop_sessions)
atexit.register(_stop_sessions_and_release_cache)


def devices() -> list[_prism.DeviceInfo]:
    """The devices of a renderer with the environment's options."""
    return Renderer(log=False).devices()
