"""Writes a scene of 8-bit sRGB images that a GPU does not upload as their
stored copies hold them: a plane with a 512 x 512 texture, one with a texture of
a single texel, and a dome of 2560 x 1280 texels, which is converted to floats.
The dome alone takes more than the smallest GPU texture budget (64 MiB), so the
first plane's texture is uploaded at half its resolution; the camera shows about
one of those texels per pixel, and the dome behind the planes.

usage: make_srgb_codes_fixture.py <output directory>
"""
import random
import struct
import sys
import zlib
from pathlib import Path

out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)


def png(name, width, height, rows):
    """An RGB8 PNG of the rows' bytes."""
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    data = zlib.compress(b"".join(b"\x00" + row for row in rows), 1)
    (out / name).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", data) + chunk(b"IEND", b""))


rng = random.Random(8)
png("plane.png", 512, 512, [rng.randbytes(3 * 512) for _ in range(512)])
png("dot.png", 1, 1, [bytes((200, 30, 90))])
# Stripes of 64 texels, brighter towards the top.
colors = [bytes(rng.randrange(20, 256) for _ in range(3)) for _ in range(40)]
bands = [b"".join(bytes(c * (64 - band) // 64 for c in color) * 64 for color in colors) for band in range(40)]
png("dome.png", 2560, 1280, [bands[y // 32] for y in range(1280)])


def plane(name, texture, x0, x1, s, t):
    return f'''
    def Mesh "{name}" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {{
        point3f[] points = [({x0},-2,0), ({x1},-2,0), ({x1},1,0), ({x0},1,0)]
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0,1,2,3]
        normal3f[] normals = [(0,0,1)] (interpolation = "constant")
        texCoord2f[] primvars:st = [(0,0), ({s},0), ({s},{t}), (0,{t})] (interpolation = "vertex")
        uniform token subdivisionScheme = "none"
        rel material:binding = </World/{name}Material>
    }}

    def Material "{name}Material"
    {{
        token outputs:surface.connect = </World/{name}Material/Surface.outputs:surface>
        def Shader "Surface"
        {{
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor.connect = </World/{name}Material/Texture.outputs:rgb>
            float inputs:roughness = 0.6
            token outputs:surface
        }}
        def Shader "Texture"
        {{
            uniform token info:id = "UsdUVTexture"
            asset inputs:file = @{texture}@
            token inputs:sourceColorSpace = "sRGB"
            token inputs:wrapS = "repeat"
            token inputs:wrapT = "repeat"
            float2 inputs:st.connect = </World/{name}Material/Reader.outputs:result>
            float3 outputs:rgb
        }}
        def Shader "Reader"
        {{
            uniform token info:id = "UsdPrimvarReader_float2"
            string inputs:varname = "st"
            float2 outputs:result
        }}
    }}
'''


(out / "srgb_codes.usda").write_text('''#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Y"
    metersPerUnit = 1
)

def Xform "World"
{
    def Camera "Camera"
    {
        float focalLength = 20
        float horizontalAperture = 20
        float verticalAperture = 20
        float2 clippingRange = (0.1, 100)
        double3 xformOp:translate = (0, 0, 4)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
''' + plane("Plane", "plane.png", -2, 0.5, 0.16, 0.19) + plane("Dot", "dot.png", 0.75, 1.75, 1, 1) + '''
    def DomeLight "Environment"
    {
        asset inputs:texture:file = @dome.png@ (
            colorSpace = "srgb_rec709_scene"
        )
        token inputs:texture:format = "latlong"
        float inputs:intensity = 1
    }
}
''', newline="\n")
print("wrote", out)
