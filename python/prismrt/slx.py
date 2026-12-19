"""ShadingLanguageX (.mxsl) materials, compiled to MaterialX with mxslc
(prism/slx.h; docs/material_preview.md). The same compiler as the command
line's, so a file gives the same document everywhere. A build without mxslc
raises UnsupportedError from ``load_material`` and ``compile``."""

from __future__ import annotations

import os

from . import _prism

__all__ = ["available", "compiler_version", "compile", "load_material"]


def available() -> bool:
    """Whether this build compiles ShadingLanguageX."""
    return _prism.slx_available()


def compiler_version() -> str:
    """mxslc's version; empty without it."""
    return _prism.slx_compiler_version()


def load_material(scene, path_or_source, *, name: str | None = None, include_paths=(), search_path=None,
                  export_mtlx=None) -> _prism.SlxMaterial:
    """One material of a ShadingLanguageX file (a path to a ``.mxsl`` file) or
    of source text (a string with a line break or a path that is no file),
    compiled to MaterialX: ``result.desc`` is its MaterialDesc, ``result.names``
    the document's materials, ``result.document`` the MaterialX XML. Textures
    resolve beside the file, then in ``search_path``; ``include_paths`` are
    searched for #include and #library files; ``export_mtlx`` is a file the
    document is also written to. Adds nothing to the scene. Raises
    NotFoundError, InvalidArgumentError or UnsupportedError."""
    includes = [os.fspath(p) for p in include_paths]
    search = os.fspath(search_path) if search_path is not None else ""
    export = os.fspath(export_mtlx) if export_mtlx is not None else ""
    if isinstance(path_or_source, os.PathLike) or (isinstance(path_or_source, str) and "\n" not in path_or_source
                                                   and path_or_source.lower().endswith(".mxsl")):
        return _prism.load_slx_material(scene._native, os.fspath(path_or_source), name or "", includes, search, export)
    return _prism.load_slx_source(scene._native, str(path_or_source), name or "", includes, search, export)


def compile(path_or_source, *, name: str | None = None, include_paths=(), renderer=None) -> str:
    """The MaterialX document (XML text) of a ShadingLanguageX file or source."""
    from ._api import Renderer
    scene = (renderer if renderer is not None else Renderer()).create_scene()
    return load_material(scene, path_or_source, name=name, include_paths=include_paths).document
