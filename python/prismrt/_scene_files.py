"""glTF and OBJ files through OpenUSD's file format plugins, as the command line
loads them (docs/gltf.md, docs/obj.md)."""

from __future__ import annotations

import glob
import os
import sys
import warnings

from . import _dll, _prism


def _packaged_plugin(name: str) -> bool:
    """Whether the USD build of prismrt.usd has a plugin for the extension
    (``plugin/usd/<plugin>/resources/plugInfo.json``)."""
    config = _dll._config()
    library = getattr(config, "USD_LIBRARY", "")
    library = _dll.package_path(library) if library else ""
    if not library:
        return False
    plugins = os.path.join(os.path.dirname(os.path.dirname(library)), "plugin", "usd")
    for info in glob.glob(os.path.join(glob.escape(plugins), "*", "resources", "plugInfo.json")):
        with open(info, encoding="utf-8", errors="replace") as file:
            if f'"{name}"' in file.read():
                return True
    return False


def usd_loader(path: str, extensions: tuple[str, ...]):
    """prismrt.usd's native module when ``path`` loads through a plugin, else
    None: the built-in loader. The choice is the command line's
    (src/core/scene_file_loader.h); USD loads only where there may be a plugin."""
    extension = os.path.splitext(path)[1].lower()
    loader = _prism.scene_file_loader()
    if extension not in extensions or loader == "native":
        return None
    asked = loader == "usd"
    packaged = _packaged_plugin(extension[1:])
    if not (packaged or asked or os.environ.get("PXR_PLUGINPATH_NAME") or "prismrt.usd" in sys.modules):
        return None
    try:
        from .usd import _native
    except ImportError as error:  # a build without USD, or another USD build in the process
        if asked:
            raise
        if packaged:
            warnings.warn(f"{extension} files load with the built-in loader, not as in the command line: {error}",
                          RuntimeWarning, stacklevel=4)
        return None
    return _native if _native.uses_scene_file_plugin(extension) else None
