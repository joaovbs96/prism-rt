"""Scene and its parameter mapping (prismrt._api re-exports them)."""

from __future__ import annotations

import os
from typing import TYPE_CHECKING, Any, Callable, Mapping

import numpy as np

from . import _prism
from ._buffers import (
    _FLOATS, _INDICES, buffer, _buffer_or_empty, _is_samples, _samples, _matrix, _output_descs, _set_fields, _copy)
from .errors import InvalidArgumentError, NotFoundError, UnsupportedError

if TYPE_CHECKING:
    from ._renderer import Renderer


# ── Scene objects by name ───────────────────────────────────────────────

_KINDS = {
    _prism.MeshId: "mesh", _prism.SpheresId: "spheres", _prism.CurvesId: "curves", _prism.InstanceId: "instance",
    _prism.MaterialId: "material", _prism.LightId: "light", _prism.EnvironmentId: "environment",
    _prism.VolumeId: "volume",
    _prism.CameraId: "camera",
}


class _Entry:
    __slots__ = ("name", "kind", "handle", "desc", "arrays")

    def __init__(self, name, kind, handle, desc, arrays=None):
        self.name, self.kind, self.handle, self.desc = name, kind, handle, desc
        self.arrays = arrays or {}


_KIND_SUFFIX = {"material": "mat", "mesh": "mesh", "instance": "inst", "spheres": "spheres", "light": "light",
                "environment": "env", "camera": "cam", "volume": "vol"}
_KIND_PLURAL = {"mesh": "meshes", "spheres": "spheres", "curves": "curves"}


def _parameter_fields(entry) -> list[str]:
    # A mesh's name is the scene's name for it, which stays.
    return [field for field in type(entry.desc)._fields if (entry.kind, field) != ("mesh", "name")]


class SceneParameters:
    """A traverse-like view of a scene's named objects: ``params["key.intensity"]``
    reads a copy of a description field (a ``transform`` or ``camera_to_world``
    with one sample reads as a 4x4 array, as it is written); setting it applies the matching
    update (update_light, set_transform, ...) as a scene edit. ``update()``
    commits them (``scene.commit()``)."""

    def __init__(self, scene: "Scene"):
        self._scene = scene

    def _split(self, key: str):
        name, _, field = key.rpartition(".")
        entry = self._scene._entries.get(name)
        if entry is None or entry.desc is None or field not in _parameter_fields(entry):
            raise KeyError(key)
        return entry, field

    def keys(self) -> list[str]:
        return [f"{entry.name}.{field}" for entry in self._scene._entries.values() if entry.desc is not None
                for field in _parameter_fields(entry)]

    def __iter__(self):
        return iter(self.keys())

    def __len__(self) -> int:
        return len(self.keys())

    def __contains__(self, key) -> bool:
        try:
            self._split(key)
            return True
        except KeyError:
            return False

    def items(self):
        return [(key, self[key]) for key in self.keys()]

    def __getitem__(self, key: str):
        entry, field = self._split(key)
        if entry.arrays.get(field) is not None:
            return np.array(entry.arrays[field], copy=True)
        value = getattr(entry.desc, field)
        if field in ("transform", "camera_to_world") and len(value) == 1:
            return np.array(value[0][1], copy=True)    # written as a 4x4, read as a 4x4
        if isinstance(value, np.ndarray):
            return value.copy()
        # A bound struct (LightShaping, SubdivisionDesc) is a reference into
        # the description: a copy, as for every other read.
        return _copy(value) if hasattr(type(value), "_fields") else value

    def __setitem__(self, key: str, value) -> None:
        entry, field = self._split(key)
        self._scene._update(entry, {field: value})

    def update(self) -> _prism.CommitResult:
        """Commits the edits (``scene.commit()``)."""
        return self._scene.commit()

    def __repr__(self) -> str:
        return f"SceneParameters({len(self)} keys)"


# ── Scene ───────────────────────────────────────────────────────────────

class Scene:
    """A scene: meshes, spheres, instances, materials, lights, environments
    and cameras as handles. Edits are recorded; ``commit()`` publishes them as
    a new revision (sessions render committed revisions). One writer at a
    time. Every ``add_*`` takes ``name=`` (else a name like ``light0``);
    handles and names are interchangeable in the other calls."""

    def __init__(self, renderer: Renderer, native: _prism.Scene):
        self._renderer = renderer
        self._native = native
        self._entries: dict[str, _Entry] = {}
        self._by_handle: dict[tuple, _Entry] = {}
        self._counters: dict[str, int] = {}

    # Names and handles.
    def _register(self, kind, handle, desc, name, arrays=None) -> None:
        if name is None:
            name = self._free_name(kind)
            self._counters[kind] = int(name[len(kind):]) + 1
        else:
            self._check_name(name)
        entry = _Entry(name, kind, handle, desc, arrays)
        self._entries[name] = entry
        self._by_handle[(kind, handle.value)] = entry

    def _free_name(self, kind) -> str:
        n = self._counters.get(kind, 0)
        while f"{kind}{n}" in self._entries:
            n += 1
        return f"{kind}{n}"

    def _check_name(self, name) -> None:
        if name is not None and name in self._entries:
            kind = self._entries[name].kind
            raise InvalidArgumentError(
                f"name '{name}' is already used by a{'n' if kind[0] in 'aeiou' else ''} {kind} in this scene; "
                f"names are unique across kinds (e.g. '{name}_{_KIND_SUFFIX.get(kind, kind)}')")

    def _handle(self, value, cls):
        if isinstance(value, cls):
            return value
        if isinstance(value, str):
            entry = self._entries.get(value)
            if entry is None or not isinstance(entry.handle, cls):
                raise NotFoundError(f"no {_KINDS[cls]} named '{value}' in this scene")
            return entry.handle
        raise InvalidArgumentError(f"expected a {cls.__name__} or a name, got {type(value).__name__}")

    def _prototype(self, value):
        kinds = (_prism.MeshId, _prism.SpheresId, _prism.CurvesId, _prism.VolumeId)
        if isinstance(value, kinds):
            return value
        if isinstance(value, str) and value in self._entries and isinstance(self._entries[value].handle, kinds):
            return self._entries[value].handle
        raise NotFoundError(f"no mesh, spheres, curves or volume named '{value}' in this scene")

    def _materials(self, values):
        if values is None:
            return []
        if isinstance(values, (str, _prism.MaterialId)):
            values = [values]
        return [_prism.MaterialId() if v is None else self._handle(v, _prism.MaterialId) for v in values]

    def __getitem__(self, name: str):
        """The handle of a named object."""
        return self._entries[name].handle

    def __contains__(self, name: str) -> bool:
        return name in self._entries

    @property
    def names(self) -> dict[str, Any]:
        """The named objects' handles."""
        return {name: entry.handle for name, entry in self._entries.items()}

    def name_of(self, handle) -> str | None:
        entry = self._by_handle.get((_KINDS.get(type(handle)), getattr(handle, "value", None)))
        return entry.name if entry else None

    @property
    def params(self) -> SceneParameters:
        return SceneParameters(self)

    @property
    def renderer(self) -> Renderer:
        return self._renderer

    # Meshes and spheres.
    @staticmethod
    def _mesh_desc(desc, fields, arrays):
        convert = {
            "points": lambda v: _samples(v, lambda a: buffer(a, np.float32, components=3, name="points", accept=_FLOATS)),
            "face_vertex_counts": lambda v: _buffer_or_empty(v, np.int32, 1, "face_vertex_counts"),
            "face_vertex_indices": lambda v: _buffer_or_empty(v, np.int32, 1, "face_vertex_indices", _INDICES),
            "normals": lambda v: _buffer_or_empty(v, np.float32, 3, "normals", _FLOATS),
            "normal_samples": lambda v: _samples(v, lambda a: buffer(a, np.float32, components=3, name="normal_samples",
                                                                     accept=_FLOATS)),
            "uvs": lambda v: _buffer_or_empty(v, np.float32, 2, "uvs", _FLOATS),
            "tangents": lambda v: _buffer_or_empty(v, np.float32, 4, "tangents"),
            "velocities": lambda v: _buffer_or_empty(v, np.float32, 3, "velocities", _FLOATS),
            "accelerations": lambda v: _buffer_or_empty(v, np.float32, 3, "accelerations", _FLOATS),
            "face_material_slots": lambda v: _buffer_or_empty(v, np.int32, 1, "face_material_slots"),
            "single_sided_faces": lambda v: _buffer_or_empty(v, np.uint8, 1, "single_sided_faces"),
        }
        for key, value in fields.items():
            if key not in type(desc)._fields:
                raise TypeError(f"add_mesh: unexpected keyword argument '{key}'")
            if key in convert:
                if value is not None and not isinstance(value, _prism.BufferView) and not _is_samples(value):
                    arrays[key] = value
                value = convert[key](value)
            elif key == "primvars":
                value = [p if isinstance(p, _prism.Primvar) else _primvar(*p) for p in (value or [])]
            _prism._set_field(desc, key, value)
        return desc

    def add_mesh(self, points=None, indices=None, counts=None, *, desc: _prism.MeshDesc | None = None,
                 name: str | None = None, uvs_interpolation=None, **fields) -> _prism.MeshId:
        """A mesh from arrays: ``points`` (N, 3) float32/float64 (or (time,
        points) pairs), ``indices`` (flat or (M, 3)) int32 face-vertex indices,
        ``counts`` per-face vertex counts (a polygon mesh; without them a
        triangle list). Other MeshDesc fields as keywords (``normals``,
        ``uvs``, ``uvs_interpolation``, ``subdivision``, ...). C-contiguous
        arrays of the right dtype are not copied here; the scene reads them
        at commit()."""
        if isinstance(points, _prism.MeshDesc):
            desc, points = points, None
        d = _copy(desc) if desc is not None else _prism.MeshDesc()
        if points is not None:
            fields["points"] = points
        if indices is not None:
            fields["face_vertex_indices"] = indices
        if counts is not None:
            fields["face_vertex_counts"] = counts
        arrays = {}
        self._mesh_desc(d, fields, arrays)
        if uvs_interpolation is None and "uvs" in fields and fields["uvs"] is not None:
            # Per vertex when there is one per point, else per face corner.
            points0 = d.points[0][1] if d.points else None
            uvs_interpolation = "vertex" if points0 is not None and len(d.uvs) == len(points0) else "face_varying"
        if uvs_interpolation is not None:
            d.uvs_interpolation = uvs_interpolation
        self._check_name(name)
        if name is not None or not d.name:
            d.name = name or self._free_name("mesh")  # the commit's diagnostics name the mesh
        handle = self._native.add_mesh(d)
        self._register("mesh", handle, d, name, arrays)
        return handle

    def add_spheres(self, centers=None, radii=None, *, desc: _prism.SpheresDesc | None = None,
                    name: str | None = None) -> _prism.SpheresId:
        """Analytic spheres: ``centers`` (N, 3) float32 (or (time, centers)
        pairs) and ``radii`` (N,) float32."""
        d = _copy(desc) if desc is not None else _prism.SpheresDesc()
        arrays = {}
        if centers is not None:
            if not _is_samples(centers):
                arrays["centers"] = centers
            d.centers = _samples(centers, lambda a: buffer(a, np.float32, components=3, name="centers"))
        if radii is not None:
            arrays["radii"] = radii
            d.radii = buffer(radii, np.float32, components=1, name="radii")
        self._check_name(name)
        handle = self._native.add_spheres(d)
        self._register("spheres", handle, d, name, arrays)
        return handle

    @staticmethod
    def _curves_desc(d, fields, arrays):
        for key, value in fields.items():
            if key == "points":
                if not _is_samples(value):
                    arrays[key] = value
                d.points = _samples(value, lambda a: buffer(a, np.float32, components=3, name="points",
                                                            accept=(np.float32, np.float64)))
            elif key in ("counts", "curve_vertex_counts"):
                arrays["curve_vertex_counts"] = value
                d.curve_vertex_counts = _buffer_or_empty(value, np.int32, 1, "counts")
            elif key in ("indices", "curve_indices"):
                arrays["curve_indices"] = value
                d.curve_indices = _buffer_or_empty(value, np.int32, 1, "indices")
            elif key in ("widths", "normals"):
                arrays[key] = value
                setattr(d, key, _buffer_or_empty(value, np.float32, 1 if key == "widths" else 3, key))
            elif key == "primvars":
                d.primvars = [p if isinstance(p, _prism.Primvar) else _primvar(*p) for p in (value or [])]
            else:
                _set_fields(d, {key: value}, "add_curves")

    def add_curves(self, points=None, counts=None, *, desc: _prism.CurvesDesc | None = None,
                   name: str | None = None, **fields) -> _prism.CurvesId:
        """BasisCurves rendered as round tubes: ``points`` (N, 3) float32/float64
        (or (time, points) pairs), ``counts`` vertices per curve (int32).
        Other CurvesDesc fields as keywords (``type``, ``basis``, ``wrap``,
        ``indices``, ``widths`` (diameters), ``widths_interpolation``,
        ``primvars``, ...). Without widths the curves are
        ``SceneOptions.default_curve_width`` wide."""
        d = _copy(desc) if desc is not None else _prism.CurvesDesc()
        arrays = {}
        given = dict(fields)
        if points is not None:
            given["points"] = points
        if counts is not None:
            given["counts"] = counts
        self._curves_desc(d, given, arrays)
        self._check_name(name)
        handle = self._native.add_curves(d)
        self._register("curves", handle, d, name, arrays)
        return handle

    def add_instance(self, prototype, transform=None, materials=None, *, desc: _prism.InstanceDesc | None = None,
                     name: str | None = None, **fields) -> _prism.InstanceId:
        """A placement of a mesh, spheres, curves or a volume (handle or name): ``transform``
        (4x4 local-to-world, or (time, matrix) pairs), ``materials`` (handles
        or names; slot 0 is the default). Other InstanceDesc fields as
        keywords (``visible``, ``prim_id``, ``light_link_categories``, ...)."""
        d = _copy(desc) if desc is not None else _prism.InstanceDesc()
        d.prototype = self._prototype(prototype)
        if transform is not None or desc is None:
            d.transform = _matrix(transform)
        if materials is not None:
            d.materials = self._materials(materials)
        if "primvars" in fields:
            fields["primvars"] = [p if isinstance(p, _prism.Primvar) else _primvar(*p)
                                  for p in (fields["primvars"] or [])]
        _set_fields(d, fields, "add_instance")
        self._check_name(name)
        handle = self._native.add_instance(d)
        self._register("instance", handle, d, name)
        return handle

    def add_material(self, desc: _prism.MaterialDesc | None = None, *, mtlx_file=None, mtlx_string: str | None = None,
                     mtlx_document=None, diffuse=None, emissive=None, name: str | None = None,
                     outputs=None, **fields) -> _prism.MaterialId:
        """A material: a MaterialX document (``mtlx_file``, ``mtlx_string`` or a
        ``MaterialX.Document`` as ``mtlx_document``; compiled at commit), a
        Lambertian ``diffuse`` colour or an ``emissive`` colour. ``outputs``:
        material AOVs of a MaterialX material, a dict ``{name: source}`` or a
        list of names (the source is the name) or MaterialOutputDesc. Other
        MaterialDesc fields as keywords (``material_name``, ``intensity``,
        ``opacity``, ...)."""
        d = _copy(desc) if desc is not None else _prism.MaterialDesc()
        if outputs is not None:
            d.outputs = _output_descs(outputs)
        if mtlx_file is not None:
            d.kind, d.path = "materialx_file", os.fspath(mtlx_file)
        elif mtlx_string is not None:
            d.kind, d.document = "materialx_string", mtlx_string
        elif mtlx_document is not None:
            import MaterialX  # the caller's MaterialX; serialised here
            d.kind, d.document = "materialx_string", MaterialX.writeToXmlString(mtlx_document)
        elif diffuse is not None:
            d.kind, d.color = "diffuse", diffuse
        elif emissive is not None:
            d.kind, d.color = "emissive", emissive
        _set_fields(d, fields, "add_material")
        if name is not None and not d.name:
            d.name = name
        self._check_name(name)
        handle = self._native.add_material(d)
        self._register("material", handle, d, name)
        return handle

    def set_image(self, name: str, pixels, *, color_space: str = "", associated_alpha: bool = False) -> None:
        """Register (or replace) the image ``name``: MaterialX image nodes of
        this scene's materials whose ``file`` is exactly ``name`` read
        ``pixels`` instead of a file. ``pixels`` is a float32, float16 or
        uint8 array of shape (height, width) or (height, width, channels),
        1 to 4 channels, top row first (copied). ``color_space`` tags image
        nodes that name none (empty: read raw); ``associated_alpha`` says the
        colour is premultiplied by the alpha channel. Materials that name the
        image recompile at the next ``commit``."""
        self._native.set_image(name, pixels, color_space, associated_alpha)

    def remove_image(self, name: str) -> None:
        """Unregister the image ``name`` (no-op when absent); its materials
        recompile at the next ``commit`` and look the name up as a file."""
        self._native.remove_image(name)

    def add_light(self, shape="sphere", *, desc: _prism.LightDesc | None = None, transform=None,
                  name: str | None = None, **fields) -> _prism.LightId:
        """A UsdLux light: ``shape`` ("sphere", "rect", "disk", "cylinder",
        "distant", "point"), ``transform``, and LightDesc fields as keywords
        (``color`` linear Rec.709, ``intensity``, ``exposure``, ``radius``,
        ``width``, ``height``, ``normalize``, ...)."""
        d = _copy(desc) if desc is not None else _prism.LightDesc()
        if desc is None or shape != "sphere":
            d.shape = shape
        if transform is not None:
            d.transform = _matrix(transform)
        _set_fields(d, fields, "add_light")
        self._check_name(name)
        handle = self._native.add_light(d)
        self._register("light", handle, d, name)
        return handle

    def add_volume(self, file: str | None = None, *, grid_name: str = "density", values=None,
                   index_to_object=None, desc: _prism.VolumeDesc | None = None,
                   name: str | None = None, **fields) -> _prism.VolumeId:
        """A heterogeneous volume rendered under its
        instance's MaterialX ``volumematerial``, or as the default volume of
        its density field: an OpenVDB ``file`` (``grid_name``), or a
        dense float32 grid ``values`` of shape (z, y, x) placed by
        ``index_to_object`` (4x4, voxel (i, j, k) at the point (i, j, k)).
        ``add_instance`` places the volume; for the default volume ``extinction`` (per unit density per
        scene unit), ``albedo`` and ``anisotropy`` are keywords."""
        if not self.renderer.capabilities().volumes:
            raise UnsupportedError("add_volume: this build reads no volume grids (built without PRISM_ENABLE_OPENVDB)")
        d = _copy(desc) if desc is not None else _prism.VolumeDesc()
        arrays = {}
        if file is not None or values is not None:
            field = _prism.VolumeFieldDesc()
            if values is not None:
                a = np.ascontiguousarray(values, dtype=np.float32)
                if a.ndim != 3:
                    raise InvalidArgumentError(f"add_volume: values must be a 3D array, got shape {a.shape}")
                arrays["values"] = a
                field.dims = [a.shape[2], a.shape[1], a.shape[0]]
                field.values = buffer(a, np.float32, components=1, name="values")
                field.index_to_object = _matrix(index_to_object)
            else:
                field.file = str(file)
                field.grid_name = grid_name
            d.fields = [field]
        _set_fields(d, fields, "add_volume")
        self._check_name(name)
        handle = self._native.add_volume(d)
        self._register("volume", handle, d, name, arrays)
        return handle

    def add_environment(self, kind=None, *, desc: _prism.EnvironmentDesc | None = None, transform=None,
                        name: str | None = None, **fields) -> _prism.EnvironmentId:
        """An environment: ``kind`` "dome" (a lat-long ``texture`` placed by
        ``transform``; the default with a texture), "lat_long" or "constant"
        (the default without a texture: radiance ``color``). Other
        EnvironmentDesc fields as keywords."""
        d = _copy(desc) if desc is not None else _prism.EnvironmentDesc()
        if kind is None and desc is None:
            kind = "dome" if fields.get("texture") else "constant"
        if kind is not None:
            d.kind = kind
        if transform is not None:
            d.transform = _matrix(transform)
        _set_fields(d, fields, "add_environment")
        self._check_name(name)
        handle = self._native.add_environment(d)
        self._register("environment", handle, d, name)
        return handle

    def add_camera(self, desc: _prism.CameraDesc | None = None, *, name: str | None = None,
                   **fields) -> _prism.CameraId:
        """A camera: a CameraDesc (``prismrt.Camera.look_at(...)``) or its
        fields as keywords. Camera edits take effect without a commit."""
        d = _copy(desc) if desc is not None else _prism.CameraDesc()
        if "camera_to_world" in fields:
            fields["camera_to_world"] = _matrix(fields["camera_to_world"])
        _set_fields(d, fields, "add_camera")
        self._check_name(name)
        handle = self._native.add_camera(d)
        self._register("camera", handle, d, name)
        return handle

    # Updates.
    def _entry(self, target, kind) -> _Entry:
        if isinstance(target, str):
            entry = self._entries.get(target)
            if entry is None or entry.kind != kind:
                raise NotFoundError(f"no {kind} named '{target}' in this scene")
            return entry
        entry = self._by_handle.get((kind, getattr(target, "value", None)))
        if entry is None or entry.kind != kind:
            raise NotFoundError(f"no {kind} {target!r} added through this scene object")
        return entry

    def _update(self, entry: _Entry, fields: Mapping[str, Any]) -> None:
        native, handle = self._native, entry.handle
        if entry.kind == "instance" and set(fields) <= {"transform", "visible", "materials"}:
            for key, value in fields.items():
                if key == "transform":
                    value = _matrix(value)
                    native.set_transform(handle, value)
                elif key == "visible":
                    value = bool(value)
                    native.set_visible(handle, value)
                else:
                    value = self._materials(value)
                    native.set_materials(handle, value)
                if entry.desc is not None:
                    setattr(entry.desc, key, value)
            return
        if entry.desc is None:
            raise InvalidArgumentError(f"'{entry.name}' was added by a loader: only its transform, visibility "
                                       "and materials (instances) can change through prismrt")
        if entry.kind == "mesh" and "name" in fields:
            raise TypeError("update_mesh: a mesh keeps the name it was added with")
        if entry.kind == "mesh" and set(fields) == {"points"}:
            arrays = {}
            self._mesh_desc(entry.desc, fields, arrays)
            entry.arrays.update(arrays)
            native.update_mesh_points(handle, entry.desc.points)
            return
        desc = _copy(entry.desc)
        if entry.kind == "mesh":
            arrays = {}
            self._mesh_desc(desc, fields, arrays)
            entry.arrays.update(arrays)
        elif entry.kind == "spheres":
            for key, value in fields.items():
                if key == "centers":
                    desc.centers = _samples(value, lambda a: buffer(a, np.float32, components=3, name="centers"))
                elif key == "radii":
                    desc.radii = buffer(value, np.float32, components=1, name="radii")
                else:
                    raise TypeError(f"update: unexpected field '{key}'")
                if not _is_samples(value):
                    entry.arrays[key] = value
        elif entry.kind == "curves":
            arrays = {}
            self._curves_desc(desc, fields, arrays)
            entry.arrays.update(arrays)
        else:
            fields = dict(fields)
            for key in ("transform", "camera_to_world"):
                if key in fields:
                    fields[key] = _matrix(fields[key])
            if entry.kind == "instance":
                if "prototype" in fields:
                    fields["prototype"] = self._prototype(fields["prototype"])
                if "materials" in fields:
                    fields["materials"] = self._materials(fields["materials"])
            if entry.kind == "volume" and "fields" in fields:
                entry.arrays = {}  # the grid given to add_volume is replaced
            _set_fields(desc, fields, f"update {entry.kind}")
        getattr(native, f"update_{entry.kind}")(handle, desc)
        entry.desc = desc

    def update_mesh(self, mesh, **fields) -> None:
        """Changes fields of a mesh (``points=...`` alone updates its points)."""
        self._update(self._entry(mesh, "mesh"), fields)

    def update_mesh_points(self, mesh, points) -> None:
        self._update(self._entry(mesh, "mesh"), {"points": points})

    def update_spheres(self, spheres, **fields) -> None:
        self._update(self._entry(spheres, "spheres"), fields)

    def update_curves(self, curves, **fields) -> None:
        self._update(self._entry(curves, "curves"), fields)

    def update_instance(self, instance, **fields) -> None:
        self._update(self._entry(instance, "instance"), fields)

    def set_transform(self, instance, transform) -> None:
        self._update(self._entry(instance, "instance"), {"transform": transform})

    def set_visible(self, instance, visible: bool) -> None:
        self._update(self._entry(instance, "instance"), {"visible": visible})

    def set_materials(self, instance, materials) -> None:
        self._update(self._entry(instance, "instance"), {"materials": materials})

    def update_material(self, material, **fields) -> None:
        self._update(self._entry(material, "material"), fields)

    def update_volume(self, volume, **fields) -> None:
        """Changes fields of a volume (``extinction``, ``albedo``, ``anisotropy``)."""
        self._update(self._entry(volume, "volume"), fields)

    def update_light(self, light, **fields) -> None:
        self._update(self._entry(light, "light"), fields)

    def update_environment(self, environment, **fields) -> None:
        self._update(self._entry(environment, "environment"), fields)

    def update_camera(self, camera, **fields) -> None:
        self._update(self._entry(camera, "camera"), fields)

    def camera(self, camera) -> _prism.CameraDesc:
        return self._native.camera(self._handle(camera, _prism.CameraId))

    def remove(self, target) -> None:
        """Removes an object (handle or name)."""
        if isinstance(target, str):
            entry = self._entries.get(target)
            if entry is None:
                raise NotFoundError(f"no object named '{target}' in this scene")
            handle = entry.handle
        else:
            handle = target
            entry = self._by_handle.get((_KINDS.get(type(handle)), getattr(handle, "value", None)))
        self._native.remove(handle)
        if entry is not None:
            del self._entries[entry.name]
            del self._by_handle[(entry.kind, entry.handle.value)]

    # Publishing.
    def commit(self, progress: Callable | None = None) -> _prism.CommitResult:
        """Publishes the edits as a new revision (blocking; the GIL is
        released). ``progress(info)`` is called with ProgressInfo on this
        thread's worker; False (or Ctrl-C) cancels: CancelledError, and the
        edits stay pending."""
        return self._native.commit(progress)

    @property
    def pending_edits(self) -> int:
        """The DirtyKind bits of the edits since the last commit (0: none)."""
        return self._native.pending_edits

    @property
    def revision(self) -> int:
        return self._native.revision

    def diagnostics(self) -> list[_prism.Diagnostic]:
        """Diagnostics of the last commit (failed materials, ...)."""
        return self._native.diagnostics()

    def material_outputs(self, material) -> list[_prism.MaterialOutputInfo]:
        """The declared outputs of a committed material (handle or name):
        names, sources, MaterialX types, channels, validity and constants."""
        return self._native.material_outputs(self._handle(material, _prism.MaterialId))

    @property
    def options(self) -> _prism.SceneOptions:
        return self._native.options

    # Dictionaries.
    @classmethod
    def from_dict(cls, renderer: Renderer, description: Mapping, **scene_options) -> "Scene":
        """A scene from a dictionary (prismrt.scene_dict)."""
        from .scene_dict import from_dict
        return from_dict(renderer, description, **scene_options)

    def to_dict(self) -> dict:
        """The named objects as a dictionary from_dict reads back."""
        from .scene_dict import to_dict
        return to_dict(self)

    def __repr__(self) -> str:
        counts: dict[str, int] = {}
        for entry in self._entries.values():
            counts[entry.kind] = counts.get(entry.kind, 0) + 1
        text = ", ".join(f"{_KIND_PLURAL.get(kind, kind + 's')}={n}" for kind, n in counts.items())
        return f"Scene(revision={self.revision}, {text or 'empty'}, pending_edits={self.pending_edits})"


def _primvar(name, data, interpolation="vertex", components=0):
    """A Primvar from (name, array[, interpolation[, components]])."""
    array = np.asarray(data)
    dtype = array.dtype if array.dtype in (np.float32, np.float64, np.int32) else np.float32
    return _prism.Primvar(name=name, interpolation=interpolation,
                          data=buffer(array, dtype, components=components, name=f"primvar {name}",
                                      accept=(np.float32, np.float64, np.int32)))
