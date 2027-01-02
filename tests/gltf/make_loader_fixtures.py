"""Writes the geometry, node and camera/light fixtures of tests/gltf for the loader tests
(tests/unit/loaders/gltf_loader.cpp, docs/gltf.md).

python tests/gltf/make_loader_fixtures.py [output directory, default: this one]

Text glTF with embedded base64 buffers, a few triangles each, no materials (the glTF
default material) except in loader_cutout_mix.gltf. Every fixture is documented where it is
written below.
"""
import base64
import json
import math
import struct
import sys
import zlib
from pathlib import Path

FLOAT, USHORT = 5126, 5123
ARRAY_BUFFER, ELEMENT_ARRAY_BUFFER = 34962, 34963
POINTS, LINES, TRIANGLES, TRIANGLE_STRIP, TRIANGLE_FAN = 0, 1, 4, 5, 6


class Builder:
    def __init__(self):
        self.doc = {"asset": {"version": "2.0", "generator": "PrismRT make_loader_fixtures.py"},
                    "scenes": [{"nodes": []}], "nodes": [], "meshes": [], "accessors": [], "bufferViews": []}
        self.blob = bytearray()

    def _view(self, data, target):
        while len(self.blob) % 4:
            self.blob += b"\x00"
        self.doc["bufferViews"].append({"buffer": 0, "byteOffset": len(self.blob), "byteLength": len(data),
                                        "target": target})
        self.blob += data
        return len(self.doc["bufferViews"]) - 1

    def floats(self, values, kind, with_bounds=False):
        width = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}[kind]
        data = struct.pack("<%df" % len(values), *values)
        accessor = {"bufferView": self._view(data, ARRAY_BUFFER), "componentType": FLOAT,
                    "count": len(values) // width, "type": kind}
        if with_bounds:
            points = [values[i:i + 3] for i in range(0, len(values), 3)]
            accessor["min"] = [min(p[c] for p in points) for c in range(3)]
            accessor["max"] = [max(p[c] for p in points) for c in range(3)]
        self.doc["accessors"].append(accessor)
        return len(self.doc["accessors"]) - 1

    def indices(self, values):
        data = struct.pack("<%dH" % len(values), *values)
        self.doc["accessors"].append({"bufferView": self._view(data, ELEMENT_ARRAY_BUFFER),
                                      "componentType": USHORT, "count": len(values), "type": "SCALAR"})
        return len(self.doc["accessors"]) - 1

    def primitive(self, positions, normals=None, uvs=None, tangents=None, indices=None, mode=TRIANGLES):
        attributes = {"POSITION": self.floats(positions, "VEC3", True)}
        if normals:
            attributes["NORMAL"] = self.floats(normals, "VEC3")
        if uvs:
            attributes["TEXCOORD_0"] = self.floats(uvs, "VEC2")
        if tangents:
            attributes["TANGENT"] = self.floats(tangents, "VEC4")
        primitive = {"attributes": attributes, "mode": mode}
        if indices is not None:
            primitive["indices"] = self.indices(indices)
        return primitive

    def mesh(self, *primitives, name=None):
        mesh = {"primitives": list(primitives)}
        if name:
            mesh["name"] = name
        self.doc["meshes"].append(mesh)
        return len(self.doc["meshes"]) - 1

    def node(self, mesh=None, in_scene=0, **properties):
        node = dict(properties)
        if mesh is not None:
            node["mesh"] = mesh
        self.doc["nodes"].append(node)
        index = len(self.doc["nodes"]) - 1
        if in_scene is not None:
            self.doc["scenes"][in_scene]["nodes"].append(index)
        return index

    def write(self, path):
        self.doc["buffers"] = [{"byteLength": len(self.blob),
                                "uri": "data:application/octet-stream;base64," +
                                base64.b64encode(bytes(self.blob)).decode("ascii")}]
        for key in ("nodes", "meshes", "accessors", "bufferViews"):
            if not self.doc[key]:
                del self.doc[key]
        Path(path).write_text(json.dumps(self.doc, indent=1) + "\n", encoding="utf-8", newline="\n")


def quad(origin=(0.0, 0.0), size=1.0, z=0.0):
    """Corners counter-clockwise seen from +Z (the normal side), as four positions."""
    x, y = origin
    return [x, y, z, x + size, y, z, x + size, y + size, z, x, y + size, z]


UNIT_NORMALS = [0.0, 0.0, 1.0] * 4
# glTF V runs down: after the loader's V flip, u grows along +X and v along +Y.
UVS = [0.0, 1.0, 1.0, 1.0, 1.0, 0.0, 0.0, 0.0]
QUAD_INDICES = [0, 1, 2, 0, 2, 3]


def flat_normals(out):
    """Two triangles sharing an edge and two vertices, folded 90 degrees, no NORMAL:
    the first faces +Z, the second -X (flat shading, not averaged)."""
    b = Builder()
    positions = [0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, -1]
    b.node(b.mesh(b.primitive(positions, indices=[0, 1, 2, 0, 2, 3])))
    b.write(out / "loader_flat_normals.gltf")


def node_transforms(out):
    """Normals under non-uniform scale and mirroring (explicit NORMAL accessors).

    node 0: a triangle in the plane x + y = 0 (normal (1, 1, 0)/sqrt 2) scaled (2, 1, 1): the
            normal becomes (1, 2, 0)/sqrt 5 (the inverse transpose; the forward matrix gives
            (2, 1, 0)).
    node 1: a +Z quad mirrored by scale (-1, 1, 1): its +Z side must stay the front (the winding
            flips with the determinant).
    """
    b = Builder()
    s = math.sqrt(0.5)
    triangle = [0, 0, 0, 0, 0, 1, 1, -1, 0]
    b.node(b.mesh(b.primitive(triangle, normals=[s, s, 0] * 3, indices=[0, 1, 2])), scale=[2, 1, 1])
    b.node(b.mesh(b.primitive(quad((0, 3)), normals=UNIT_NORMALS, indices=QUAD_INDICES)),
           translation=[5, 0, 0], scale=[-1, 1, 1])
    b.write(out / "loader_node_transforms.gltf")


def tangents(out):
    """Authored TANGENT against derived tangents, through node transforms.

    All quads face +Z and are one unit big; the UVs make the derived tangent +X with handedness
    +1. Centres (where the tests cast their rays) and the expected world tangent:
    A  (0.5, 0.5)   TANGENT (0, 1, 0, +1), identity; mesh 0 is also used by C: (0, 1, 0), +1
    B  (3.5, 0.5)   TANGENT (0, 1, 0, -1), identity: (0, 1, 0), -1
    C  (-0.5, 3.5)  mesh 0 again, rotated 90 degrees about Z (two nodes: instanced): (-1, 0, 0), +1
    D  (3.5, 3.5)   TANGENT (0, 1, 0, +1), rotated 90 degrees about Z (placed once): (-1, 0, 0), +1
    E  (6.5, 0.5)   no TANGENT: derived (1, 0, 0), +1
    F  (6.5, 3.5)   TANGENT (1, 0, 0, +1), mirrored by scale (-1, 1, 1): (-1, 0, 0), -1
    """
    b = Builder()

    def tangent_quad(tangent, origin):
        return b.mesh(b.primitive(quad(origin), normals=UNIT_NORMALS, uvs=UVS, tangents=list(tangent) * 4,
                                  indices=QUAD_INDICES))

    quarter = [0, 0, math.sin(math.pi / 4), math.cos(math.pi / 4)]
    a = tangent_quad((0, 1, 0, 1), (0, 0))
    b.node(a)
    b.node(tangent_quad((0, 1, 0, -1), (3, 0)))
    b.node(a, translation=[0, 3, 0], rotation=quarter)
    # Rotating the quad (0..1, 0..1) about the origin gives (-1..0, 0..1): D shifts it right by one.
    b.node(tangent_quad((0, 1, 0, 1), (0, 0)), translation=[4, 3, 0], rotation=quarter)
    b.node(b.mesh(b.primitive(quad((6, 0)), normals=UNIT_NORMALS, uvs=UVS, indices=QUAD_INDICES)))
    b.node(tangent_quad((1, 0, 0, 1), (0, 0)), translation=[7, 3, 0], scale=[-1, 1, 1])
    b.write(out / "loader_tangents.gltf")


def scenes(out):
    """Nodes outside the default scene (scene 1) must not be drawn.

    scene 1 (the default): node X, a quad at (5, 0)
    scene 0: node W, a quad at (10, 0)
    node Z, in no scene: a quad at the origin (an identity transform when drawn by mistake)
    """
    b = Builder()
    mesh = b.mesh(b.primitive(quad(), normals=UNIT_NORMALS, indices=QUAD_INDICES))
    b.doc["scenes"].append({"nodes": []})
    b.node(mesh, in_scene=0, translation=[10, 0, 0])
    b.node(mesh, in_scene=1, translation=[5, 0, 0])
    b.node(mesh, in_scene=None)
    b.doc["scene"] = 1
    b.write(out / "loader_scenes.gltf")


def strips(out):
    """Triangle strips and fans become triangle lists; lines and points are skipped.

    strip: a quad at (0, 0) as four vertices (two triangles, the second with flipped winding)
    fan:   a quad at (3, 0) as four vertices (two triangles)
    strip_indexed: a quad at (6, 0), indexed and with a degenerate restart-like repeat
    lines, points: one primitive each (reported once each)
    """
    b = Builder()
    strip = [0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0]
    fan = [3, 0, 0, 4, 0, 0, 4, 1, 0, 3, 1, 0]
    indexed = [6, 0, 0, 7, 0, 0, 6, 1, 0, 7, 1, 0]
    b.node(b.mesh(
        b.primitive(strip, normals=UNIT_NORMALS, mode=TRIANGLE_STRIP),
        b.primitive(fan, normals=UNIT_NORMALS, mode=TRIANGLE_FAN),
        b.primitive(indexed, normals=UNIT_NORMALS, indices=[0, 1, 2, 3], mode=TRIANGLE_STRIP),
        b.primitive([0, 5, 0, 1, 5, 0], mode=LINES),
        b.primitive([0, 6, 0, 1, 6, 0, 0, 7, 0], mode=POINTS)))
    b.write(out / "loader_strips.gltf")


def instances(out):
    """One mesh (a quad with a material-free default) used by three nodes, and the same scene as
    three copies of the mesh: they must render the same. Camera: look at (3, 0.5, 0) from +Z."""
    for name, copies in (("loader_instanced.gltf", False), ("loader_duplicated.gltf", True)):
        b = Builder()
        shared = None
        for x in (0, 3, 6):
            if shared is None or copies:
                shared = b.mesh(b.primitive(quad((0, 0)), normals=UNIT_NORMALS, uvs=UVS, indices=QUAD_INDICES))
            b.node(shared, translation=[x, 0.25 * x, 0], rotation=[0, 0, math.sin(0.1 * x), math.cos(0.1 * x)],
                   scale=[1, 1.5, 1])
        b.write(out / name)


def floor_scene(out, name, lights=()):
    """A 10 x 10 floor at z = 0 (facing +Z, the glTF default material), two cameras and lights.

    cameras: 0 "top" perspective (yfov 0.8, aspect 1, near 0.1, far 100) and 1 "ortho"
    orthographic (xmag = ymag = 3), both on nodes at (0, 0, 8) looking down at the floor.
    lights: (type, intensity, translation, extra) with extra the spot's cone angles or the light's
    color; KHR_lights_punctual, one node each.
    """
    b = Builder()
    b.node(b.mesh(b.primitive(quad((-5, -5), 10), normals=UNIT_NORMALS, indices=QUAD_INDICES)))
    b.doc["cameras"] = [
        {"name": "top", "type": "perspective",
         "perspective": {"yfov": 0.8, "aspectRatio": 1.0, "znear": 0.1, "zfar": 100.0}},
        {"name": "ortho", "type": "orthographic",
         "orthographic": {"xmag": 3.0, "ymag": 3.0, "znear": 0.1, "zfar": 100.0}}]
    b.node(camera=0, translation=[0, 0, 8])
    b.node(camera=1, translation=[0, 0, 8], name="ortho node")
    if lights:
        declared = []
        for kind, intensity, position, extra in lights:
            light = {"type": kind, "intensity": intensity}
            light.update(extra)
            declared.append(light)
            b.node(translation=position, extensions={"KHR_lights_punctual": {"light": len(declared) - 1}})
        b.doc["extensions"] = {"KHR_lights_punctual": {"lights": declared}}
        b.doc["extensionsUsed"] = ["KHR_lights_punctual"]
    b.write(out / name)


def punctual(out):
    """The floor under no light, a point light of 100 cd at height 5, a directional light of 4 lux
    (the irradiance of that point light at the floor's centre), and a spot light of 100 cd with
    cone angles 0.2 and 0.5 radians at height 5."""
    floor_scene(out, "loader_floor.gltf")
    floor_scene(out, "loader_light_point.gltf", [("point", 100.0, [0, 0, 5], {})])
    floor_scene(out, "loader_light_directional.gltf", [("directional", 4.0, [0, 0, 5], {})])
    floor_scene(out, "loader_light_spot.gltf",
                [("spot", 100.0, [0, 0, 5], {"spot": {"innerConeAngle": 0.2, "outerConeAngle": 0.5}})])


def scene_options(out):
    """What the CLI's glTF options name, with names that are no USD identifiers
    (tests/unit/cli/cli_scene_loaders.py): a floor whose variants "Night look" and "2nd look" have
    other materials, a point light, camera 0 without a name on the node "view point", which moves
    in an animation, and camera 1 "side cam" on a scaled node."""
    b = Builder()
    floor = b.primitive(quad((-5, -5), 10), normals=UNIT_NORMALS, indices=QUAD_INDICES)
    b.doc["materials"] = [{"name": name, "pbrMetallicRoughness": {"baseColorFactor": color, "metallicFactor": 0}}
                          for name, color in (("day", [0.8, 0.8, 0.8, 1]), ("night", [0.1, 0.1, 0.4, 1]),
                                              ("second", [0.6, 0.1, 0.1, 1]))]
    floor["material"] = 0
    floor["extensions"] = {"KHR_materials_variants": {"mappings": [
        {"material": 1, "variants": [0]}, {"material": 2, "variants": [1]}]}}
    b.node(b.mesh(floor))
    b.doc["cameras"] = [
        {"type": "perspective", "perspective": {"yfov": 0.8, "aspectRatio": 1.0, "znear": 0.1, "zfar": 100.0}},
        {"name": "side cam", "type": "perspective",
         "perspective": {"yfov": 0.4, "aspectRatio": 1.0, "znear": 0.1, "zfar": 100.0}}]
    moving = b.node(camera=0, translation=[0, 0, 8], name="view point")
    b.node(camera=1, translation=[1, 0, 8], scale=[2, 2, 2])
    b.node(translation=[0, 0, 5], extensions={"KHR_lights_punctual": {"light": 0}})
    times = b.floats([0, 1], "SCALAR")
    b.doc["accessors"][times].update(min=[0], max=[1])
    b.doc["animations"] = [{"samplers": [{"input": times, "output": b.floats([3, 0, 8, 3, 0, 4], "VEC3")}],
                            "channels": [{"sampler": 0, "target": {"node": moving, "path": "translation"}}]}]
    b.doc["extensions"] = {
        "KHR_lights_punctual": {"lights": [{"type": "point", "intensity": 100.0}]},
        "KHR_materials_variants": {"variants": [{"name": "Night look"}, {"name": "2nd look"}]}}
    b.doc["extensionsUsed"] = ["KHR_lights_punctual", "KHR_materials_variants"]
    b.write(out / "loader_scene_options.gltf")


def checker_png(size=8, block=2):
    """An RGBA PNG: white, alpha 1 and 0 in a checker of `block`-pixel squares."""
    rows = b""
    for y in range(size):
        row = b"\x00"
        for x in range(size):
            row += bytes([255, 255, 255, 255 if (x // block + y // block) % 2 == 0 else 0])
        rows += row

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xffffffff)

    header = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


def cutout_mix(out):
    """One mesh mixing opaque, alpha MASK and single- and double-sided materials, placed twice:
    once as is and once mirrored by scale (-1, 1, 1). Y is up; each copy spans x -1.5..1.5.

    primitive 0: floor y = 0 facing +Y, double-sided grey
    primitive 1: wall z = -1 facing +Z, single-sided grey
    primitive 2: card z = 0.3 facing +Z, single-sided white, MASK (cutoff 0.5) with a checker alpha
    primitive 3: card z = 1.2 facing -Z (away from a camera on +Z), single-sided orange
    A point light in front casts the cards' shadows on the floor and the wall.
    """
    b = Builder()

    def vertical(x0, x1, y0, y1, z, front):
        corners = [x0, y0, z, x1, y0, z, x1, y1, z, x0, y1, z]
        indices = QUAD_INDICES if front > 0 else [0, 2, 1, 0, 3, 2]
        return b.primitive(corners, normals=[0.0, 0.0, float(front)] * 4, uvs=UVS, indices=indices)

    floor = b.primitive([-1.5, 0, 1.5, 1.5, 0, 1.5, 1.5, 0, -1.5, -1.5, 0, -1.5], normals=[0.0, 1.0, 0.0] * 4,
                        uvs=UVS, indices=QUAD_INDICES)
    primitives = [floor, vertical(-1.5, 1.5, 0.0, 2.0, -1.0, 1), vertical(-1.0, 1.0, 0.2, 1.4, 0.3, 1),
                  vertical(-0.4, 0.6, 0.4, 1.0, 1.2, -1)]
    for material, primitive in enumerate(primitives):
        primitive["material"] = material
    b.node(b.mesh(*primitives, name="mixed"), translation=[-1.6, 0, 0])
    b.node(0, translation=[1.6, 0, 0], scale=[-1, 1, 1])
    b.doc["images"] = [{"uri": "data:image/png;base64," + base64.b64encode(checker_png()).decode("ascii")}]
    b.doc["samplers"] = [{"magFilter": 9728, "minFilter": 9728}]
    b.doc["textures"] = [{"source": 0, "sampler": 0}]
    grey = {"baseColorFactor": [0.6, 0.6, 0.6, 1.0], "metallicFactor": 0.0, "roughnessFactor": 0.8}
    b.doc["materials"] = [
        {"name": "floor", "pbrMetallicRoughness": grey, "doubleSided": True},
        {"name": "wall", "pbrMetallicRoughness": grey},
        {"name": "card", "alphaMode": "MASK", "alphaCutoff": 0.5,
         "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0.0, "roughnessFactor": 0.8}},
        {"name": "back", "pbrMetallicRoughness": {"baseColorFactor": [0.9, 0.4, 0.1, 1.0], "metallicFactor": 0.0,
                                                  "roughnessFactor": 0.8}},
    ]
    b.doc["extensions"] = {"KHR_lights_punctual": {"lights": [{"type": "point", "intensity": 40.0}]}}
    b.doc["extensionsUsed"] = ["KHR_lights_punctual"]
    b.node(None, translation=[0.5, 3.0, 4.0], extensions={"KHR_lights_punctual": {"light": 0}})
    b.write(out / "loader_cutout_mix.gltf")


def malformed(out):
    """Accessors, buffer views and indices that point outside the file's data. Each fixture keeps one
    valid +Z quad at the origin (two triangles); the loader skips what is invalid without reading
    out of bounds.

    loader_malformed_index_range.gltf: a quad at (3, 0) whose second triangle indexes vertex 7 of 4
    (only its first triangle loads: three triangles in all).
    loader_malformed_truncated.gltf: a POSITION accessor and an index accessor whose counts run past
    the end of the buffer (their buffer views claim more bytes than the buffer holds).
    loader_malformed_accessor.gltf: a POSITION accessor naming a missing buffer view, a buffer view
    naming a missing buffer, float indices, a byteOffset that overflows when added, and a sparse
    accessor whose indices run past the buffer.
    loader_malformed_all.gltf: only invalid primitives (the load fails: no renderable geometry).
    """
    def base():
        b = Builder()
        valid = b.primitive(quad(), normals=UNIT_NORMALS, indices=QUAD_INDICES)
        return b, valid

    b, valid = base()
    bad = b.primitive(quad((3, 0)), normals=UNIT_NORMALS, indices=[0, 1, 2, 0, 2, 7])
    b.node(b.mesh(valid, bad))
    b.write(out / "loader_malformed_index_range.gltf")

    def truncated(b):
        positions = b.primitive(quad((3, 0)), normals=UNIT_NORMALS, indices=QUAD_INDICES)
        accessor = b.doc["accessors"][positions["attributes"]["POSITION"]]
        accessor["count"] = 1000
        b.doc["bufferViews"][accessor["bufferView"]]["byteLength"] = 12000
        indices = b.primitive(quad((6, 0)), normals=UNIT_NORMALS, indices=QUAD_INDICES)
        accessor = b.doc["accessors"][indices["indices"]]
        accessor["count"] = 1000
        b.doc["bufferViews"][accessor["bufferView"]]["byteLength"] = 2000
        return [positions, indices]

    def bad_accessors(b):
        primitives = []
        missing_view = b.primitive(quad((3, 0)), normals=UNIT_NORMALS, indices=QUAD_INDICES)
        b.doc["accessors"][missing_view["attributes"]["POSITION"]]["bufferView"] = 99
        primitives.append(missing_view)
        missing_buffer = b.primitive(quad((6, 0)), normals=UNIT_NORMALS, indices=QUAD_INDICES)
        b.doc["bufferViews"][b.doc["accessors"][missing_buffer["indices"]]["bufferView"]]["buffer"] = 5
        primitives.append(missing_buffer)
        float_indices = b.primitive(quad((9, 0)), normals=UNIT_NORMALS, indices=QUAD_INDICES)
        b.doc["accessors"][float_indices["indices"]]["componentType"] = FLOAT
        b.doc["accessors"][float_indices["indices"]]["count"] = 3
        primitives.append(float_indices)
        overflow = b.primitive(quad((12, 0)), normals=UNIT_NORMALS, indices=QUAD_INDICES)
        b.doc["accessors"][overflow["attributes"]["POSITION"]]["byteOffset"] = 2 ** 64 - 8
        primitives.append(overflow)
        sparse = b.primitive(quad((15, 0)), normals=UNIT_NORMALS, indices=QUAD_INDICES)
        sparse_indices = b._view(struct.pack("<2H", 0, 1), None)
        sparse_values = b._view(struct.pack("<6f", 0, 0, 1, 0, 0, 1), None)
        b.doc["bufferViews"][sparse_indices].pop("target")
        b.doc["bufferViews"][sparse_values].pop("target")
        b.doc["accessors"][sparse["attributes"]["POSITION"]]["sparse"] = {
            "count": 100000, "indices": {"bufferView": sparse_indices, "componentType": USHORT},
            "values": {"bufferView": sparse_values}}
        primitives.append(sparse)
        return primitives

    b, valid = base()
    b.node(b.mesh(valid, *truncated(b)))
    b.write(out / "loader_malformed_truncated.gltf")

    b, valid = base()
    b.node(b.mesh(valid, *bad_accessors(b)))
    b.write(out / "loader_malformed_accessor.gltf")

    b = Builder()
    b.node(b.mesh(*truncated(b), *bad_accessors(b)))
    b.write(out / "loader_malformed_all.gltf")


def malformed_count(out):
    """loader_malformed_count.gltf: one valid +Z quad at the origin (two triangles) and two POSITION
    accessors with no buffer view whose counts no data backs: one whose count times its three
    components wraps around 2^64 to 2, with a sparse value at element 5, and one of 2^40 elements of
    zeros. The loader skips both, without allocating for the count or writing past what it allocated.
    """
    b = Builder()
    valid = b.primitive(quad(), normals=UNIT_NORMALS, indices=QUAD_INDICES)
    wrapped = b.primitive(quad((3, 0)), indices=QUAD_INDICES)
    accessor = b.doc["accessors"][wrapped["attributes"]["POSITION"]]
    del accessor["bufferView"], accessor["min"], accessor["max"]
    accessor["count"] = (2 ** 64 + 2) // 3
    sparse_indices = b._view(struct.pack("<2H", 5, 0), None)
    sparse_values = b._view(struct.pack("<6f", 1, 2, 3, 4, 5, 6), None)
    b.doc["bufferViews"][sparse_indices].pop("target")
    b.doc["bufferViews"][sparse_values].pop("target")
    accessor["sparse"] = {"count": 2, "indices": {"bufferView": sparse_indices, "componentType": USHORT},
                          "values": {"bufferView": sparse_values}}
    huge = b.primitive(quad((6, 0)), indices=QUAD_INDICES)
    accessor = b.doc["accessors"][huge["attributes"]["POSITION"]]
    del accessor["bufferView"], accessor["min"], accessor["max"]
    accessor["count"] = 2 ** 40
    b.node(b.mesh(valid, wrapped, huge))
    b.write(out / "loader_malformed_count.gltf")


def main():
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).parent
    out.mkdir(parents=True, exist_ok=True)
    for make in (flat_normals, node_transforms, tangents, scenes, strips, instances, punctual, scene_options,
                 cutout_mix, malformed, malformed_count):
        make(out)


if __name__ == "__main__":
    main()
