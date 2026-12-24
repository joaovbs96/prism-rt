"""Textures whose alpha is the cutout of their material, seen small, through each
way a texture reaches a material (src/material/materialx/cutout_textures.h):

    cutout_texture_routes.py <usd|mtlx|gltf|obj|udim> --renderer PrismRT
        --compare prism_compare_images --device cpu|vulkan|metal --work <dir>
        [--hydra prism_hydra_render]

The leaves have one colour. The texels around them, which the material cuts
out, are black, bright, or of the leaf's colour: the picture is the same. A
material that reads the same file without its alpha shows those texels, and
keeps the levels of a file without alpha.
"""
import argparse
import json
import math
import shutil
import struct
import subprocess
import zlib
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument("route", choices=["usd", "mtlx", "gltf", "obj", "udim"])
for option in ("renderer", "compare", "device", "work"):
    parser.add_argument("--" + option, required=True)
parser.add_argument("--hydra")
args = parser.parse_args()
work = Path(args.work)
shutil.rmtree(work, ignore_errors=True)

SIZE, CELL, RADIUS = 256, 32, 15
LEAVES = {"green": (120, 220, 90), "red": (230, 120, 80)}


def png(color, outside, alpha=True, leaves=True):
    """Discs in every second cell; `alpha`: 0 outside of them, or 255 everywhere."""
    rows = []
    for y in range(SIZE):
        row = bytearray(b"\x00")
        for x in range(SIZE):
            even = (x // CELL + y // CELL) % 2 == 0
            dx, dy = x % CELL + 0.5 - CELL / 2, y % CELL + 0.5 - CELL / 2
            leaf = leaves and even and dx * dx + dy * dy < RADIUS * RADIUS
            row += bytes(color if leaf else outside) + bytes([255 if leaf or not alpha else 0])
        rows.append(bytes(row))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", SIZE, SIZE, 8, 6, 0, 0, 0)) + \
        chunk(b"IDAT", zlib.compress(b"".join(rows))) + chunk(b"IEND", b"")


def usd_scene(cards, looks, extent=1):
    """Cards beside each other over [-1, 1]^2, one per material."""
    meshes = []
    for i, name in enumerate(cards):
        x0, x1 = -1 + 2 * i / len(cards), -1 + 2 * (i + 1) / len(cards)
        meshes.append(f'''    def Mesh "Card{i}" (prepend apiSchemas = ["MaterialBindingAPI"])
    {{
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [({x0}, -1, 0), ({x1}, -1, 0), ({x1}, 1, 0), ({x0}, 1, 0)]
        texCoord2f[] primvars:st = [(0, 0), ({extent}, 0), ({extent}, 1), (0, 1)] (interpolation = "vertex")
        uniform token subdivisionScheme = "none"
        rel material:binding = </World/Looks/{name}>
    }}
''')
    return f'''#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 1
    upAxis = "Y"
)
def Xform "World"
{{
    def Camera "Camera"
    {{
        token projection = "orthographic"
        float horizontalAperture = 20
        float verticalAperture = 20
        float2 clippingRange = (0.1, 100)
        double3 xformOp:translate = (0, 0, 10)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }}
    def DomeLight "Dome"
    {{
        float inputs:intensity = 1
    }}
{"".join(meshes)}{looks}}}
'''


def shader(name, identifier, body, outputs):
    lines = "\n".join("                " + line for line in body + outputs)
    return f'''            def Shader "{name}"
            {{
                uniform token info:id = "{identifier}"
{lines}
            }}
'''


def usd_material(name, terminal, shaders):
    return f'''        def Material "{name}"
        {{
            token outputs:{terminal}.connect = </World/Looks/{name}/Surface.outputs:{"out" if "mtlx" in terminal else "surface"}>
{"".join(shaders)}        }}
'''


def preview(name, file, cutout=True):
    """UsdPreviewSurface: one lookup gives the colour and the opacity."""
    path = f"/World/Looks/{name}"
    return usd_material(name, "surface", [
        shader("Reader", "UsdPrimvarReader_float2", ['string inputs:varname = "st"'], ["float2 outputs:result"]),
        shader("Image", "UsdUVTexture", [
            f"asset inputs:file = @{file}@", 'token inputs:sourceColorSpace = "sRGB"',
            f"float2 inputs:st.connect = <{path}/Reader.outputs:result>", 'token inputs:wrapS = "repeat"',
            'token inputs:wrapT = "repeat"'], ["float3 outputs:rgb", "float outputs:a"]),
        shader("Surface", "UsdPreviewSurface", [
            f"color3f inputs:diffuseColor.connect = <{path}/Image.outputs:rgb>", "float inputs:roughness = 1"] +
            ([f"float inputs:opacity.connect = <{path}/Image.outputs:a>"] if cutout else []),
            ["token outputs:surface"])])


def network(name, file, cutout=True):
    """MaterialX: the colour and the opacity by their own lookups."""
    path = f"/World/Looks/{name}"
    return usd_material(name, "mtlx:surface", [
        shader("Color", "ND_image_color3", [f'asset inputs:file = @{file}@ (colorSpace = "srgb_texture")'],
               ["color3f outputs:out"]),
        shader("Rgba", "ND_image_color4", [f'asset inputs:file = @{file}@ (colorSpace = "raw")'],
               ["color4f outputs:out"]),
        shader("Alpha", "ND_extract_color4", [f"color4f inputs:in.connect = <{path}/Rgba.outputs:out>",
                                              "int inputs:index = 3"], ["float outputs:out"]),
        shader("Surface", "ND_open_pbr_surface_surfaceshader", [
            f"color3f inputs:base_color.connect = <{path}/Color.outputs:out>", "float inputs:specular_weight = 0"] +
            ([f"float inputs:geometry_opacity.connect = <{path}/Alpha.outputs:out>"] if cutout else []),
            ["token outputs:out"])])


def looks(materials):
    return '    def Scope "Looks"\n    {\n' + "".join(materials) + "    }\n"


# Each writer gives a scene of the cutouts and one that ignores the alpha.
def write_usd(folder, image):
    for name, color in LEAVES.items():
        (folder / f"{name}.png").write_bytes(image(color))
    # Two materials of one network (a shared program), then one lookup.
    (folder / "cutout.usda").write_text(usd_scene(["Green", "Red", "Preview"], looks([
        network("Green", "./green.png"), network("Red", "./red.png"), preview("Preview", "./red.png")])))
    (folder / "opaque.usda").write_text(usd_scene(["Green", "Red", "Preview"], looks([
        network("Green", "./green.png", False), network("Red", "./red.png", False),
        preview("Preview", "./red.png", False)])))
    return "usda"


def write_udim(folder, image):
    for tile, color in zip((1001, 1002), LEAVES.values()):
        (folder / f"leaf.{tile}.png").write_bytes(image(color))
    for name, cutout in (("cutout", True), ("opaque", False)):
        (folder / f"{name}.usda").write_text(usd_scene(["Network", "Preview"], looks([
            network("Network", "./leaf.<UDIM>.png", cutout), preview("Preview", "./leaf.<UDIM>.png", cutout)]), 2))
    return "usda"


def write_mtlx(folder, image):
    (folder / "leaf.png").write_bytes(image(LEAVES["green"]))
    for name, cutout in (("cutout", True), ("opaque", False)):
        opacity = '<input name="geometry_opacity" type="float" nodename="alpha" />' if cutout else ""
        (folder / f"{name}.mtlx").write_text(f'''<?xml version="1.0"?>
<materialx version="1.39">
  <tiledimage name="color" type="color3">
    <input name="file" type="filename" value="leaf.png" colorspace="srgb_texture" />
    <input name="uvtiling" type="vector2" value="16, 16" />
  </tiledimage>
  <tiledimage name="rgba" type="color4">
    <input name="file" type="filename" value="leaf.png" />
    <input name="uvtiling" type="vector2" value="16, 16" />
  </tiledimage>
  <extract name="alpha" type="float">
    <input name="in" type="color4" nodename="rgba" />
    <input name="index" type="integer" value="3" />
  </extract>
  <open_pbr_surface name="shader" type="surfaceshader">
    <input name="base_color" type="color3" nodename="color" />
    <input name="specular_weight" type="float" value="0" />
    {opacity}
  </open_pbr_surface>
  <surfacematerial name="mat" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="shader" />
  </surfacematerial>
</materialx>
''')
    return "mtlx"


def write_gltf(folder, image):
    """Two materials that share an image embedded in the GLB: MASK and BLEND, or OPAQUE."""
    for name, modes in (("cutout", ("MASK", "BLEND")), ("opaque", ("OPAQUE", "OPAQUE"))):
        blob = bytearray()
        views, accessors, meshes, materials = [], [], [], []

        def view(data):
            blob.extend(b"\x00" * (-len(blob) % 4))
            views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(data)})
            blob.extend(data)
            return len(views) - 1

        def accessor(values, kind, component="f", bounds=False):
            flat = [v for value in values for v in value]
            entry = {"bufferView": view(struct.pack(f"<{len(flat)}{component}", *flat)),
                     "componentType": 5126 if component == "f" else 5123, "count": len(values), "type": kind}
            if bounds:
                entry["min"] = [min(axis) for axis in zip(*values)]
                entry["max"] = [max(axis) for axis in zip(*values)]
            accessors.append(entry)
            return len(accessors) - 1

        for i, mode in enumerate(modes):
            x0, x1 = -1.0 + i, float(i)
            meshes.append({"primitives": [{"material": i, "attributes": {
                "POSITION": accessor([(x0, -1, 0), (x1, -1, 0), (x1, 1, 0), (x0, 1, 0)], "VEC3", bounds=True),
                "TEXCOORD_0": accessor([(0, 1), (1, 1), (1, 0), (0, 0)], "VEC2")},
                "indices": accessor([(v,) for v in (0, 1, 2, 0, 2, 3)], "SCALAR", "H")}]})
            materials.append({"alphaMode": mode, "doubleSided": True, "pbrMetallicRoughness": {
                "baseColorTexture": {"index": 0}, "metallicFactor": 0, "roughnessFactor": 1}})
        picture = view(image(LEAVES["green"]))
        blob.extend(b"\x00" * (-len(blob) % 4))
        document = json.dumps({
            "asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": list(range(len(meshes)))}],
            "nodes": [{"mesh": i} for i in range(len(meshes))], "meshes": meshes, "materials": materials,
            "textures": [{"source": 0}], "images": [{"bufferView": picture, "mimeType": "image/png"}],
            "accessors": accessors, "bufferViews": views, "buffers": [{"byteLength": len(blob)}]}).encode()
        document += b" " * (-len(document) % 4)
        (folder / f"{name}.glb").write_bytes(
            struct.pack("<4sII", b"glTF", 2, 28 + len(document) + len(blob)) +
            struct.pack("<I4s", len(document), b"JSON") + document + struct.pack("<I4s", len(blob), b"BIN\x00") + blob)
    return "glb"


def write_obj(folder, image):
    (folder / "leaf.png").write_bytes(image(LEAVES["green"]))
    for name, cutout in (("cutout", True), ("opaque", False)):
        (folder / f"{name}.mtl").write_text("newmtl leaf\nKd 1 1 1\nKs 0 0 0\nillum 1\nmap_Kd leaf.png\n" +
                                            ("map_d leaf.png\n" if cutout else ""))
        (folder / f"{name}.obj").write_text(f"mtllib {name}.mtl\nv -1 -1 0\nv 1 -1 0\nv 1 1 0\nv -1 1 0\nvt 0 0\nvt 1 0\n"
                                            "vt 1 1\nvt 0 1\nvn 0 0 1\nusemtl leaf\nf 1/1/1 2/2/1 3/3/1 4/4/1\n")
    return "obj"


def run(command):
    result = subprocess.run([str(c) for c in command], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            encoding="utf-8", errors="replace")
    if result.returncode or "magenta error material" in result.stdout or "cannot render the scene on the GPU" in result.stdout:
        raise SystemExit(f"exit code {result.returncode}: {' '.join(map(str, command))}\n{result.stdout}")


def render(scene, output, hydra=False):
    if hydra:
        run([args.hydra, scene, "/World/Camera", output, 24, 24, 64, "--adaptive-threshold", 0, "--seed", 1])
        return
    command = [args.renderer, "--width", 24, "--height", 24, "--spp", 64, "--seed", 1, "--adaptive-threshold", 0,
               "--device", args.device, "--no-progress", "--no-banner", "--output", output]
    if scene.suffix == ".mtlx":
        command += ["--material", scene, "--material-name", "mat"]
    elif scene.suffix == ".usda":
        command += ["--scene", scene, "--camera", "/World/Camera"]
    else:
        command += ["--scene", scene, "--camera-position", "0,0,10", "--camera-target", "0,0,0",
                    "--vfov", math.degrees(2 * math.atan(0.1)), "--env-color", "1,1,1"]
    run(command)


def same(a, b, *tolerances):
    run([args.compare, a, b, *tolerances])


def different(a, b):
    result = subprocess.run([str(c) for c in (args.compare, a, b, "--tolerance", 0.1, "--allow-flat")], stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, encoding="utf-8", errors="replace")
    if result.returncode != 1:
        raise SystemExit(f"{a} and {b} should differ\n{result.stdout}")


images = {
    "plain": lambda color: png(color, color),
    "black": lambda color: png(color, (0, 0, 0)),
    "bright": lambda color: png(color, (255, 0, 255)),
    "without_alpha": lambda color: png(color, (0, 0, 0), alpha=False),
    "empty": lambda color: png(color, color, leaves=False),
}
for name, image in images.items():
    (work / name).mkdir(parents=True)
    extension = globals()["write_" + args.route](work / name, image)

for front in ("cli", "hydra") if args.hydra else ("cli",):
    def picture(name, scene):
        output = work / f"{front}_{name}_{scene}.exr"
        render(work / name / f"{scene}.{extension}", output, front == "hydra")
        return output

    # What the cutout removes has no part in the leaves' colour.
    plain, black, bright = (picture(name, "cutout") for name in ("plain", "black", "bright"))
    for outside in (black, bright):
        same(plain, outside, "--tolerance", 0.01, "--mean-tolerance", 0.002)
    # There are leaves, with gaps between them.
    different(plain, picture("empty", "cutout"))
    different(plain, picture("plain", "opaque"))
    # Without a cutout the alpha changes nothing, though a cutout read the file before.
    same(picture("without_alpha", "opaque"), picture("black", "opaque"), "--exact")
