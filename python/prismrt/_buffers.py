"""Array inputs (``buffer``) and the field helpers of the Pythonic layer
(prismrt._api re-exports them)."""

from __future__ import annotations

from typing import Any, Iterable, Mapping

import numpy as np

from . import _prism
from .errors import InvalidArgumentError


# ── Arrays ──────────────────────────────────────────────────────────────

_FLOATS = (np.float32, np.float64)
_INDICES = (np.int32, np.uint32)


def buffer(value, dtype=np.float32, *, components: int = 0, name: str = "array",
           accept: Iterable = ()) -> _prism.BufferView:
    """A BufferView over ``value``. A C-contiguous CPU array of an accepted
    dtype is viewed without a copy (the view keeps it alive); other dtypes
    and layouts are converted once (to ``dtype``). ``components``: scalars per
    element (0: the array's last dimension, or 1)."""
    if isinstance(value, _prism.BufferView):
        return value
    accepted = tuple(np.dtype(d) for d in (tuple(accept) or (dtype,)))
    array = np.asarray(value)
    if array.dtype not in accepted:
        try:
            array = array.astype(dtype)
        except (TypeError, ValueError) as error:
            raise InvalidArgumentError(f"{name}: cannot convert {array.dtype} to {np.dtype(dtype)}") from error
    if not array.flags.c_contiguous:
        array = np.ascontiguousarray(array)
    if components:
        if components > 1 and array.ndim > 1 and array.shape[-1] != components:
            raise InvalidArgumentError(
                f"{name}: expected (N, {components}) {np.dtype(dtype)}, got {array.shape} {array.dtype}")
        if array.size % components:
            raise InvalidArgumentError(
                f"{name}: {array.size} values do not make elements of {components} components")
    return _prism.BufferView(array, components, name)


def _buffer_or_empty(value, dtype, components: int, name: str, accept: Iterable = ()):
    if value is None:
        return _prism.BufferView()
    return buffer(value, dtype, components=components, name=name, accept=accept)


def _is_samples(value) -> bool:
    """A list of (time, value) pairs (time samples, docs/python.md)."""
    return isinstance(value, list) and bool(value) and all(
        isinstance(v, tuple) and len(v) == 2 and np.ndim(v[0]) == 0 and
        (isinstance(v[1], _prism.BufferView) or np.ndim(v[1]) > 0) for v in value)


def _samples(value, convert):
    """A value, or (time, value) pairs, converted per value."""
    if _is_samples(value):
        return [(float(t), convert(v)) for t, v in value]
    return convert(value)


def _matrix(value):
    """A 4x4 matrix (np.eye(4) when None), or (time, matrix) pairs."""
    if value is None:
        return np.eye(4)
    if _is_samples(value):
        return [(float(t), np.asarray(m, dtype=np.float64)) for t, m in value]
    m = np.asarray(value, dtype=np.float64)
    if m.shape != (4, 4):
        raise InvalidArgumentError(f"transform: expected a 4x4 matrix, got shape {m.shape}")
    return m


def _output_descs(outputs):
    """Material outputs as MaterialOutputDescs: a dict {name: source}, names
    (the source is the name), (name, source) pairs or MaterialOutputDescs."""
    items = outputs.items() if isinstance(outputs, dict) else (
        (o, "") if isinstance(o, str) else o for o in outputs)
    return [o if isinstance(o, _prism.MaterialOutputDesc)
            else _prism.MaterialOutputDesc(name=o[0], source=o[1]) for o in items]


def _set_fields(desc, fields: Mapping[str, Any], what: str):
    for key, value in fields.items():
        if key not in type(desc)._fields:
            raise TypeError(f"{what}: unexpected keyword argument '{key}'")
        if key != "active":
            _prism._set_field(desc, key, value)
    if "active" in fields:  # explicit, so it wins over what the other fields activate
        _prism._set_field(desc, "active", fields["active"])
    return desc


def _copy(value):
    import copy
    return copy.copy(value)
