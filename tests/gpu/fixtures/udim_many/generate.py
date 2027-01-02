"""Writes a USD scene whose one texture has more UDIM tiles than a fixed
binding table of 4096 images holds: a grid of quads, each showing one 64x64
tile of its own colour, under UsdPreviewSurface.

Usage: python generate.py <output directory> [tiles]
The tiles are generated rather than stored (a few thousand small files)."""

import os
import struct
import sys
import zlib

SIZE = 64
COLUMNS = 10  # UDIM tiles per row: 1001 + u + 10 * v


def png(path, width, height, pixel):
    rows = bytearray()
    for y in range(height):
        rows.append(0)
        for x in range(width):
            rows.extend(pixel(x, y))

    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(bytes(rows), 6)))
        f.write(chunk(b"IEND", b""))


def colour(k):
    # A distinct colour per tile: three interleaved bit planes of its index.
    r = g = b = 0
    for bit in range(12):
        if k >> bit & 1:
            plane, level = bit % 3, bit // 3
            value = 128 >> level
            if plane == 0:
                r += value
            elif plane == 1:
                g += value
            else:
                b += value
    return (min(255, 32 + r), min(255, 32 + g), min(255, 32 + b))


def main():
    out = sys.argv[1]
    tiles = int(sys.argv[2]) if len(sys.argv) > 2 else 4160
    os.makedirs(os.path.join(out, "tiles"), exist_ok=True)
    for k in range(tiles):
        base = colour(k)

        def pixel(x, y, base=base):
            # A darker border shows each tile's extent.
            edge = x < 4 or y < 4 or x >= SIZE - 4 or y >= SIZE - 4
            return bytes(c // 2 for c in base) if edge else bytes(base)

        path = os.path.join(out, "tiles", "tile.%d.png" % (1001 + k))
        if not os.path.exists(path):
            png(path, SIZE, SIZE, pixel)

    # The quads in a square grid; quad k samples the middle of UDIM tile k.
    side = 1
    while side * side < tiles:
        side += 1
    points, counts, indices, st = [], [], [], []
    for k in range(tiles):
        x, y = k % side, k // side
        u, v = k % COLUMNS, k // COLUMNS
        first = len(points)
        for dx, dy in ((0, 0), (1, 0), (1, 1), (0, 1)):
            points.append("(%g, %g, 0)" % ((x + 0.05 + 0.9 * dx) / side * 2 - 1, (y + 0.05 + 0.9 * dy) / side * 2 - 1))
            st.append("(%g, %g)" % (u + 0.05 + 0.9 * dx, v + 0.05 + 0.9 * dy))
        counts.append("4")
        indices.extend(str(first + i) for i in range(4))

    scene = """#usda 1.0
(
    doc = \"\"\"%(tiles)d quads, each showing its own UDIM tile (1001 to %(last)d) of one texture.\"\"\"
    defaultPrim = "World"
    metersPerUnit = 1
    upAxis = "Y"
)

def Xform "World"
{
    def Mesh "Tiles" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [%(counts)s]
        int[] faceVertexIndices = [%(indices)s]
        point3f[] points = [%(points)s]
        texCoord2f[] primvars:st = [%(st)s] (
            interpolation = "vertex"
        )
        uniform token subdivisionScheme = "none"
        rel material:binding = </World/Looks/Tiles>
    }

    def Scope "Looks"
    {
        def Material "Tiles"
        {
            token outputs:surface.connect = </World/Looks/Tiles/Preview.outputs:surface>

            def Shader "Preview"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor.connect = </World/Looks/Tiles/Texture.outputs:rgb>
                float inputs:roughness = 0.6
                token outputs:surface
            }

            def Shader "Texture"
            {
                uniform token info:id = "UsdUVTexture"
                asset inputs:file = @tiles/tile.<UDIM>.png@
                float2 inputs:st.connect = </World/Looks/Tiles/Reader.outputs:result>
                float3 outputs:rgb
            }

            def Shader "Reader"
            {
                uniform token info:id = "UsdPrimvarReader_float2"
                string inputs:varname = "st"
                float2 outputs:result
            }
        }
    }

    def DomeLight "Environment"
    {
        float inputs:intensity = 1
    }

    def Camera "Camera"
    {
        float focalLength = 35
        float horizontalAperture = 36
        float verticalAperture = 36
        double3 xformOp:translate = (0, 0, 2.2)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}
""" % {
        "tiles": tiles,
        "last": 1000 + tiles,
        "counts": ", ".join(counts),
        "indices": ", ".join(indices),
        "points": ", ".join(points),
        "st": ", ".join(st),
    }
    with open(os.path.join(out, "udim_many.usda"), "w", newline="\n") as f:
        f.write(scene)


if __name__ == "__main__":
    main()
