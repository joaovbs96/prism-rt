"""PrismRT: a physically based path tracer (CPU, Vulkan, Metal).

Python bindings of the public C++ API (docs/python.md)::

    import prismrt as prism

    r = prism.Renderer()
    scene = r.create_scene()
    prism.usd.load(scene, "assets/scenes/CornellBox.usda")
    scene.commit()
    session = r.create_session(scene, device="cpu", width=512, height=512,
                               camera="/World/Camera", samples=64, adaptive_threshold=0)
    result = session.render()
    rgb = np.asarray(result.aovs["color"])   # (512, 512, 4) float32 RGBA, no copy

Submodules: ``prismrt.usd`` (needs USD; imported on first use), ``prismrt.gltf``,
``prismrt.obj``, ``prismrt.io``, ``prismrt.transforms``, ``prismrt.scene_dict``.
"""

from __future__ import annotations

import os as _os
import sys as _sys

from . import _platform  # noqa: F401 - before anything imports pxr
from . import _dll  # noqa: F401 - DLL directories before the extension loads


def _check_runtime() -> None:
    """Raises ImportError when an older MSVC C++ runtime (msvcp140.dll) than
    the one prismrt was built for is already loaded: PySide6 ships one, and
    prism.dll would crash on it. Import prismrt (and pxr) before PySide6."""
    if _sys.platform != "win32" or _os.environ.get("PRISM_SKIP_RUNTIME_CHECK"):
        return
    try:
        from . import _build_config
    except ImportError:
        return
    minimum = getattr(_build_config, "MSVC_RUNTIME_MINIMUM", None)
    if not minimum:
        return
    import ctypes
    from ctypes import wintypes
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.GetModuleHandleW.restype = wintypes.HMODULE
    kernel32.GetModuleHandleW.argtypes = [wintypes.LPCWSTR]
    handle = kernel32.GetModuleHandleW("msvcp140.dll")
    if not handle:
        return
    buffer = ctypes.create_unicode_buffer(32768)
    kernel32.GetModuleFileNameW.argtypes = [wintypes.HMODULE, wintypes.LPWSTR, wintypes.DWORD]
    kernel32.GetModuleFileNameW(handle, buffer, len(buffer))
    path = buffer.value
    version = ctypes.windll.version
    size = version.GetFileVersionInfoSizeW(path, None)
    if not size:
        return
    data = ctypes.create_string_buffer(size)
    if not version.GetFileVersionInfoW(path, 0, size, data):
        return
    pointer, length = ctypes.c_void_p(), wintypes.UINT()
    if not version.VerQueryValueW(data, "\\", ctypes.byref(pointer), ctypes.byref(length)):
        return

    class _FixedFileInfo(ctypes.Structure):
        _fields_ = [("signature", wintypes.DWORD), ("struct_version", wintypes.DWORD),
                    ("file_version_ms", wintypes.DWORD), ("file_version_ls", wintypes.DWORD)]

    info = _FixedFileInfo.from_address(pointer.value)
    found = (info.file_version_ms >> 16, info.file_version_ms & 0xFFFF)
    if found < tuple(minimum):
        raise ImportError(
            f"an older MSVC C++ runtime is already loaded ({path}, {found[0]}.{found[1]}; prismrt needs "
            f"{minimum[0]}.{minimum[1]} or newer). Import prismrt (and pxr) before PySide6 or other packages "
            "that ship their own msvcp140.dll; PRISM_SKIP_RUNTIME_CHECK=1 skips this check.")


_check_runtime()

from . import _prism  # noqa: E402

__version__: str = _prism.version()  # the library's, from CMake's project version
from .errors import (ERRORS as _ERRORS, CancelledError, DeviceLostError, Error, InternalError,  # noqa: E402
                     InvalidArgumentError, InvalidHandleError, NotFoundError, OutOfMemoryError, UnsupportedError)

_prism._set_error_classes(dict(_ERRORS))

# Windows' 260-character path limit (docs/python.md): fail here, clearly,
# rather than when the first material cannot open the MaterialX libraries.
_path_problem = _prism.check_install_path_length()
if _path_problem:
    raise ImportError(_path_problem)
del _path_problem

from ._prism import (  # noqa: E402
    Aov, BufferView, BvhQuality, CameraDesc, CameraId, Capabilities, CausticPassMode, ColorInfo, ColorOptions, CommitResult, CompileMode,
    ConformPolicy, CpuWorkerPriority, CurveBasis, CurveAcceleration, CurvesDesc, CurvesId, CurveType, CurveWrap, DataType, DenoiseQuality, DenoiseSettings, DeviceInfo, DeviceKind, DeviceOptions,
    DevicePreference, Diagnostic, DiagnosticLevel, DirtyKind, EnvironmentDesc, EnvironmentId, EnvironmentKind,
    GpuTextureFilter, Image, InstanceDesc, InstanceId, Interpolation, LightDesc, LightId, LightShape, LightShaping, Limits,
    LogLevel, MaterialDesc, MaterialId, MaterialKind, MaterialOptions,
    MaterialPlanStatus, MeshDesc, MeshId, MneeMode, NeeSettings, Pick, PixelFilter, PixelSampling, Primvar, ProgressInfo,
    ProgressiveOptions, Projection, RendererOptions, RendererStats, RenderResult,
    RenderSettings, SceneOptions, SessionOptions, SessionState, SessionStatus, SharedTangents, Shutter, SpheresDesc, SpheresId,
    SubdivisionDesc, SubdivisionScheme, TextureFiltering, TextureOptions, UvLayout, VolumeDesc, VolumeFieldDesc,
    VolumeId, Window,
    aov_from_name, aov_name, build_info, constant_environment, default_cache_directory, environment_from_file)
from ._prism import (CacheClearResult, CacheInfo, CachePoolInfo, CacheSessionInfo,  # noqa: E402
                     CacheTrimResult, release_cache)
# Types the package's calls return or take as fields.
from ._prism import (Backdrop, GltfCameraInfo, GltfLoadResult, MaterialOutputDesc, MaterialOutputInfo,  # noqa: E402
                     MtlMaterial, ObjLoadResult)
from ._api import Renderer, Scene, SceneParameters, Session, buffer, cache_info, clear_cache, devices, render, trim_cache  # noqa: E402
from .transforms import Camera, identity, look_at, matrix_at, rotate, scale, translate  # noqa: E402
from . import backdrop, gltf, io, obj, scene_dict, transforms  # noqa: E402,F401
from .backdrop import add_backdrop, remove_backdrop, scene_bounds  # noqa: E402,F401


def defaults() -> dict:
    """The built-in defaults every front end starts from (the command line, the
    Hydra delegate, the C++ API and this package; include/prism/defaults.h),
    by snake_case name. `Renderer(env=True)` applies the PRISM_* variables
    on top of them."""
    return _prism._defaults()


def environment_defaults() -> dict:
    """The defaults the PRISM_* environment variables give the option structures
    (``RenderSettings``, ``SceneOptions``, ``SessionOptions``), read once per
    process, by snake_case name. A value you assign always wins."""
    return _prism._environment_defaults()


def preview_material(material, **kwargs) -> RenderResult:
    """Renders a MaterialX material (a .mtlx path, XML text or a
    ``MaterialX.Document``) on the built-in shaderball: ``PrismRT --material``
    in Python (prismrt.usd.preview_material; loads USD on first use). Keywords:
    ``material_name``, ``width=512``, ``height=512``, ``samples``,
    ``device`` (default ``PRISM_DEVICE``, else "auto"), ``renderer`` and create_session's."""
    import importlib
    return importlib.import_module(".usd", __name__).preview_material(material, **kwargs)


def render_backdrop(path, style: str = "light", **kwargs) -> RenderResult:
    """Renders a scene file (USD, .gltf/.glb or .obj) on the studio backdrop
    from its framing camera: ``PrismRT --scene <path> --backdrop <style>`` in
    Python (prismrt.backdrop.render_backdrop; USD files load USD on first
    use). Keywords: ``width=768``, ``height=512``, ``samples``, ``device``,
    ``up_axis``, ``bounds``, ``azimuth``, ``shape``, ``renderer`` and create_session's."""
    from . import backdrop
    return backdrop.render_backdrop(path, style, **kwargs)


def __getattr__(name: str):
    # prismrt.usd loads USD (prism_usd.dll) on first use.
    if name == "usd":
        import importlib
        return importlib.import_module(".usd", __name__)
    raise AttributeError(f"module 'prismrt' has no attribute {name!r}")
