"""Small glTF and OBJ files for cli_scene_loaders.py: two textured quads side by side, written as
the format allows but few exporters do. CASES maps a case to the function that writes it to a
folder and returns its file, the file with the same picture in the plain way, and the light."""
import json
import pathlib
import struct
import sys
import zlib

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / "gltf"))
from make_loader_fixtures import ARRAY_BUFFER, FLOAT, QUAD_INDICES, UNIT_NORMALS, UVS, Builder  # noqa: E402

COLORS = {"left": ((200, 30, 30), (240, 240, 240)), "right": ((30, 60, 200), (230, 200, 40))}
SIZE = 8
WHITE = "white"  # a white dome
STUDIO = "studio"  # tests/gltf/studio_env.hdr


def checker(colors, block=4):
    """SIZE x SIZE pixels as rows of (r, g, b), the first row at the top."""
    return [[colors[(x // block + y // block) % 2] for x in range(SIZE)] for y in range(SIZE)]


def png(rows):
    channels = len(rows[0][0])
    data = b"".join(b"\0" + bytes(c for pixel in row for c in pixel) for row in rows)

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))

    header = struct.pack(">IIBBBBB", len(rows[0]), len(rows), 8, {1: 0, 3: 2}[channels], 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(data)) + chunk(b"IEND", b"")


def tga(rows):
    """Uncompressed 24-bit, the first row at the top."""
    header = struct.pack("<BBB5xHHHHBB", 0, 0, 2, 0, 0, len(rows[0]), len(rows), 24, 0x20)
    return header + b"".join(bytes(pixel[::-1]) for row in rows for pixel in row)


def bmp(rows):
    """Uncompressed 24-bit, the last row first; SIZE makes the rows a multiple of four bytes."""
    data = b"".join(bytes(pixel[::-1]) for row in reversed(rows) for pixel in row)
    return (struct.pack("<2sIHHI", b"BM", 54 + len(data), 0, 0, 54) +
            struct.pack("<IiiHHIIiiII", 40, len(rows[0]), len(rows), 1, 24, 0, len(data), 2835, 2835, 0, 0) + data)


def webp(rows):
    """Lossless WebP of an image with two colours: a prefix code of one bit per channel that varies."""
    bits, count = 0, 0

    def put(value, width):
        nonlocal bits, count
        bits |= value << count
        count += width

    first, second = sorted({pixel for row in rows for pixel in row})
    put(len(rows[0]) - 1, 14)
    put(len(rows) - 1, 14)
    put(0, 1 + 3)  # no alpha, version 0
    put(0, 1 + 1 + 1)  # no transform, no colour cache, one group of codes
    order = (1, 0, 2)  # green, red, blue
    for channel in order:
        symbols = sorted({first[channel], second[channel]})
        put(1, 1)  # a simple code
        put(len(symbols) - 1, 1)
        put(1, 1)  # the first symbol has eight bits, as the second one
        for symbol in symbols:
            put(symbol, 8)
    for symbol in (255, 0):  # alpha and distance, one symbol each
        put(1, 1)
        put(0, 1)
        put(1, 1)
        put(symbol, 8)
    for row in rows:
        for pixel in row:
            for channel in order:
                if first[channel] != second[channel]:
                    put(int(pixel[channel] == max(first[channel], second[channel])), 1)
    data = b"\x2f" + bits.to_bytes((count + 7) // 8, "little")
    data += b"\0" * (len(data) % 2)
    chunk = b"VP8L" + struct.pack("<I", len(data)) + data
    return b"RIFF" + struct.pack("<I", 4 + len(chunk)) + b"WEBP" + chunk


OBJ = """mtllib scene.mtl
v -2.1 -1 0
v -0.1 -1 0
v -0.1 1 0
v -2.1 1 0
v 0.1 -1 0
v 2.1 -1 0
v 2.1 1 0
v 0.1 1 0
vt 0 0
vt 1 0
vt 1 1
vt 0 1
vn 0 0 1
usemtl left
f 1/1/1 2/2/1 3/3/1
f 1/1/1 3/3/1 4/4/1
usemtl right
f 5/1/1 6/2/1 7/3/1
f 5/1/1 7/3/1 8/4/1
"""


def mtl(side, maps=None):
    return f"newmtl {side}\nKd 1 1 1\nKs 0 0 0\nillum 1\n{maps or f'map_Kd {side}.png'}\n"


def write_obj(folder, obj=OBJ, files=None):
    """scene.obj with the material library and the images in `files`, or the plain ones."""
    if files is None:
        files = {"scene.mtl": mtl("left") + mtl("right"),
                 **{f"{side}.png": png(checker(colors)) for side, colors in COLORS.items()}}
    for name, content in {"scene.obj": obj, **files}.items():
        path = folder / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content if isinstance(content, bytes) else content.encode("ascii"))
    return folder / "scene.obj"


def obj_images(extension, encode):
    def write(folder):
        files = {"scene.mtl": "".join(mtl(side, f"map_Kd {side}.{extension}") for side in COLORS),
                 **{f"{side}.{extension}": encode(checker(colors)) for side, colors in COLORS.items()}}
        return write_obj(folder / "case", files=files), write_obj(folder / "plain"), WHITE
    return write


def obj_text(edit, plain=lambda text: text):
    def write(folder):
        return write_obj(folder / "case", edit(OBJ)), write_obj(folder / "plain", plain(OBJ)), WHITE
    return write


def obj_same_names(folder):
    """Two images with one file name in two folders."""
    files = {"scene.mtl": "".join(mtl(side, f"map_Kd {side}/color.png") for side in COLORS),
             **{f"{side}/color.png": png(checker(colors)) for side, colors in COLORS.items()}}
    return write_obj(folder / "case", files=files), write_obj(folder / "plain"), WHITE


def obj_library_folder(folder):
    """The material library in a folder, with its images beside it."""
    files = {"materials/scene.mtl": mtl("left") + mtl("right"),
             **{f"materials/{side}.png": png(checker(colors)) for side, colors in COLORS.items()}}
    return (write_obj(folder / "case", OBJ.replace("mtllib scene.mtl", "mtllib materials/scene.mtl"), files),
            write_obj(folder / "plain"), WHITE)


def obj_two_libraries(folder):
    files = {"left.mtl": mtl("left"), "right.mtl": mtl("right"),
             **{f"{side}.png": png(checker(colors)) for side, colors in COLORS.items()}}
    return (write_obj(folder / "case", OBJ.replace("mtllib scene.mtl", "mtllib left.mtl right.mtl"), files),
            write_obj(folder / "plain"), WHITE)


def glossy(side, maps):
    return f"newmtl {side}\nKd 0.4 0.4 0.4\nKs 0.8 0.8 0.8\nNs 60\nillum 2\n{maps}\n"


def obj_gray_specular(folder):
    """map_Ks with one channel, against the same image with three."""
    gray = [[(value[0],) for value in row] for row in checker(((255,), (40,)))]
    scenes = []
    for name, rows in (("case", gray), ("plain", [[pixel * 3 for pixel in row] for row in gray])):
        scenes.append(write_obj(folder / name, files={
            "scene.mtl": glossy("left", "map_Ks gray.png") + glossy("right", ""), "gray.png": png(rows)}))
    return *scenes, STUDIO


def obj_map_scale(folder):
    """-s on map_Ks and bump, against scaled texture coordinates."""
    ramp = [[(16 * x + 8 * y,) * 3 for x in range(SIZE)] for y in range(SIZE)]
    scenes = []
    for name, scale, obj in (("case", "-s 2 2 1 ", OBJ), ("plain", "", OBJ.replace("vt 1 0", "vt 2 0")
                                                          .replace("vt 1 1", "vt 2 2").replace("vt 0 1", "vt 0 2"))):
        scenes.append(write_obj(folder / name, obj, files={
            "scene.mtl": glossy("left", f"map_Ks {scale}map.png") + glossy("right", f"bump {scale}ramp.png"),
            "map.png": png(checker(((255,) * 3, (40,) * 3))), "ramp.png": png(ramp)}))
    return *scenes, STUDIO


def write_gltf(folder, name="scene.gltf", images="png", names="{}.png", interleaved=False):
    """The quads as text with the images beside it, or as a .glb that holds everything."""
    folder.mkdir(parents=True, exist_ok=True)
    b = Builder()
    b.doc.update(materials=[], textures=[], images=[])
    for side, x in (("left", -2.1), ("right", 0.1)):
        positions = [x, -1, 0, x + 2, -1, 0, x + 2, 1, 0, x, 1, 0]
        if interleaved:
            # The view ends with the last vertex, without the bytes up to its stride.
            vertices = [struct.pack("<8f", *positions[3 * i:3 * i + 3], *UNIT_NORMALS[3 * i:3 * i + 3],
                                    *UVS[2 * i:2 * i + 2]) for i in range(4)]
            view = b._view((b"\0" * 4).join(vertices), ARRAY_BUFFER)
            b.doc["bufferViews"][view]["byteStride"] = 36
            attributes = {}
            for attribute, offset, kind in (("POSITION", 0, "VEC3"), ("NORMAL", 12, "VEC3"), ("TEXCOORD_0", 24, "VEC2")):
                attributes[attribute] = len(b.doc["accessors"])
                b.doc["accessors"].append({"bufferView": view, "byteOffset": offset, "componentType": FLOAT,
                                           "count": 4, "type": kind})
            b.doc["accessors"][attributes["POSITION"]].update(min=[x, -1, 0], max=[x + 2, 1, 0])
            primitive = {"attributes": attributes, "indices": b.indices(QUAD_INDICES)}
        else:
            primitive = b.primitive(positions, normals=UNIT_NORMALS, uvs=UVS, indices=QUAD_INDICES)
        index = len(b.doc["images"])
        data = {"png": png, "webp": webp}[images](checker(COLORS[side]))
        if name.lower().endswith(".glb"):
            view = b._view(data, None)
            del b.doc["bufferViews"][view]["target"]
            b.doc["images"].append({"bufferView": view, "mimeType": f"image/{images}"})
        else:
            b.doc["images"].append({"uri": names.format(side)})
            (folder / names.format(side)).write_bytes(data)
        b.doc["textures"].append({"extensions": {"EXT_texture_webp": {"source": index}}} if images == "webp"
                                 else {"source": index})
        b.doc["materials"].append({"name": side, "pbrMetallicRoughness": {
            "baseColorTexture": {"index": index}, "metallicFactor": 0.0, "roughnessFactor": 1.0}})
        primitive["material"] = index
        b.node(b.mesh(primitive))
    if images == "webp":
        b.doc["extensionsUsed"] = b.doc["extensionsRequired"] = ["EXT_texture_webp"]
    path = folder / name
    if not name.lower().endswith(".glb"):
        b.write(path)
        return path
    b.doc["buffers"] = [{"byteLength": len(b.blob)}]
    text = json.dumps(b.doc).encode("ascii")
    body = b""
    for kind, data, fill in ((b"JSON", text, b" "), (b"BIN\0", bytes(b.blob), b"\0")):
        data += fill * (-len(data) % 4)
        body += struct.pack("<I4s", len(data), kind) + data
    path.write_bytes(struct.pack("<4sII", b"glTF", 2, 12 + len(body)) + body)
    return path


def gltf_pair(case, plain=None):
    def write(folder):
        return write_gltf(folder / "case", **case), write_gltf(folder / "plain", **(plain or {})), WHITE
    return write


CASES = {
    "gltf_webp": gltf_pair({"name": "scene.glb", "images": "webp"}, {"name": "scene.glb"}),
    "gltf_upper_case_image": gltf_pair({"names": "{}.PNG"}),
    "gltf_interleaved": gltf_pair({"interleaved": True}),
    "obj_tga": obj_images("tga", tga),
    "obj_bmp": obj_images("bmp", bmp),
    "obj_same_names": obj_same_names,
    "obj_library_folder": obj_library_folder,
    "obj_two_libraries": obj_two_libraries,
    "obj_tabs": obj_text(lambda text: "\n".join(line.replace(" ", "\t").replace("\t", " ", 1)
                                                for line in text.split("\n"))),
    "obj_tab_after_keyword": obj_text(lambda text: "\n".join(line.replace(" ", "\t", 1) if line[:1] == "v" else line
                                                             for line in text.split("\n"))),
    "obj_indented": obj_text(lambda text: "\n".join(" " + line if line else line for line in text.split("\n"))),
    "obj_one_texture_coordinate": obj_text(
        lambda text: text.replace("vt 0 0", "vt 0").replace("vt 1 0", "vt 1").replace("vt 1 1", "vt 1")
        .replace("vt 0 1", "vt 0"),
        lambda text: text.replace("vt 1 1", "vt 1 0").replace("vt 0 1", "vt 0 0")),
    "obj_gray_specular": obj_gray_specular,
    "obj_map_scale": obj_map_scale,
}
# The built-in loader reads the first library of a mtllib line that exists.
PLUGIN_ONLY = {"obj_two_libraries"}
