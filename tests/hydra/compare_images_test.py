"""prism_compare_images: pictures that show nothing are no match.

usage: compare_images_test.py <prism_compare_images>
"""

import struct
import subprocess
import sys
import tempfile
from pathlib import Path

SIZE = 8
MATCH, DIFFERENT, EMPTY = 0, 1, 2
TOOL = sys.argv[1]
failures = 0


def exr(path, pixel, channels="RGB"):
    """An uncompressed float image; pixel(x, y) gives the values of the channels."""
    def attribute(name, kind, data):
        return name + b"\0" + kind + b"\0" + struct.pack("<i", len(data)) + data

    window = struct.pack("<4i", 0, 0, SIZE - 1, SIZE - 1)
    order = sorted(channels)
    header = struct.pack("<2i", 20000630, 2) + b"".join((
        attribute(b"channels", b"chlist",
                  b"".join(c.encode() + b"\0" + struct.pack("<4i", 2, 0, 1, 1) for c in order) + b"\0"),
        attribute(b"compression", b"compression", b"\0"),
        attribute(b"dataWindow", b"box2i", window),
        attribute(b"displayWindow", b"box2i", window),
        attribute(b"lineOrder", b"lineOrder", b"\0"),
        attribute(b"pixelAspectRatio", b"float", struct.pack("<f", 1)),
        attribute(b"screenWindowCenter", b"v2f", struct.pack("<2f", 0, 0)),
        attribute(b"screenWindowWidth", b"float", struct.pack("<f", 1)))) + b"\0"
    rows = []
    for y in range(SIZE):
        pixels = [dict(zip(channels, pixel(x, y))) for x in range(SIZE)]
        values = [p[c] for c in order for p in pixels]
        rows.append(struct.pack("<2i%df" % len(values), y, 4 * len(values), *values))
    first = len(header) + 8 * SIZE
    path.write_bytes(header + struct.pack("<%dQ" % SIZE, *(first + y * len(rows[0]) for y in range(SIZE))) + b"".join(rows))
    return path


def expect(code, text, *arguments):
    global failures
    result = subprocess.run([TOOL, *map(str, arguments)], capture_output=True, text=True)
    if result.returncode != code or text not in result.stdout + result.stderr:
        print("FAILED: %s: exit code %d, expected %d with '%s'\n%s%s" % (
            " ".join(str(getattr(a, "name", a)) for a in arguments), result.returncode, code, text, result.stdout,
            result.stderr))
        failures += 1


with tempfile.TemporaryDirectory() as folder:
    out = Path(folder)
    scene = exr(out / "scene.exr", lambda x, y: (x / 8, y / 8, 0.5))
    black = exr(out / "black.exr", lambda x, y: (0, 0, 0))
    white = exr(out / "white.exr", lambda x, y: (1, 1, 1))
    # One colour whose channels differ, but not from pixel to pixel.
    orange = exr(out / "orange.exr", lambda x, y: (1, 0.5, 0.1))
    nan = exr(out / "nan.exr", lambda x, y: (float("nan"),) * 3)
    dot = exr(out / "dot.exr", lambda x, y: (1, 1, 1) if (x, y) == (6, 6) else (0, 0, 0))
    clear = exr(out / "clear.exr", lambda x, y: (x / 8, y / 8, 0, 0), "RGBA")
    cutout = exr(out / "cutout.exr", lambda x, y: (x / 8, y / 8, 0, x > 4), "RGBA")

    expect(MATCH, "Normalized RMSE: 0", scene, scene, "--exact")
    expect(DIFFERENT, "Normalized RMSE", scene, dot)
    expect(MATCH, "Normalized RMSE: 0", cutout, cutout)

    expect(EMPTY, "the picture is black", black, black, "--exact")
    expect(EMPTY, "the picture is of one value", white, white)
    expect(EMPTY, "the picture is of one value", orange, orange)
    expect(EMPTY, "non-finite pixel", nan, nan)
    expect(EMPTY, "the picture is fully transparent", clear, clear)
    # One empty picture, with a tolerance that accepts everything.
    expect(EMPTY, "black.exr: the picture is black", scene, black, "--tolerance", 1)
    expect(EMPTY, "white.exr: the picture is of one value", white, scene, "--tolerance", 10)
    # Only the compared part counts.
    expect(MATCH, "Normalized RMSE: 0", dot, dot, "--crop", 4, 4, 8, 8)
    expect(EMPTY, "the picture is black", dot, dot, "--crop", 0, 0, 4, 4)

    # A test names what it expects, and nothing else passes.
    expect(MATCH, "Normalized RMSE: 0", black, black, "--allow-black")
    expect(MATCH, "Normalized RMSE: 0", white, white, "--allow-flat")
    expect(EMPTY, "the picture is black", black, black, "--allow-flat")
    expect(EMPTY, "the picture is of one value", white, white, "--allow-black")
    expect(EMPTY, "non-finite pixel", nan, nan, "--allow-black", "--allow-flat")

    expect(MATCH, "identical", scene, scene, "--identical")
    expect(EMPTY, "Every pixel has the same values", orange, orange, "--identical")
    expect(DIFFERENT, "pixels differ", orange, white, "--identical")

sys.exit(1 if failures else 0)
