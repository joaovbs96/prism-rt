"""PrismRT's exit status (1.x contract, docs/site/cli.md "Exit status"):
0 when the image was written and every material loaded, 1 for a failed run
(a bad option, a scene that does not load, a material that failed to load,
with or without --strict), and 0 for the commands that run alone (--help,
--version, --list-devices, the cache commands). CPU only.

    python cli_exit.py PRISMRT WORK_DIR
"""

from __future__ import annotations

import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "contract"))
from contract import clean_environment  # noqa: E402

SCENE = """#usda 1.0
(
    upAxis = "Y"
)

def Camera "Camera"
{
    double3 xformOp:translate = (0, 0, 5)
    uniform token[] xformOpOrder = ["xformOp:translate"]
}

def Mesh "Quad"
{
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 3]
    point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]
    color3f[] primvars:displayColor = [(0.8, 0.2, 0.2)]
}
"""

# A bound material that fails to load.
BROKEN = Path(__file__).resolve().parents[1] / "strict" / "strict_usd_material_failed.usda"
BROKEN_CAMERA = "/World/Camera"

RENDER = ["--camera", "/Camera", "--width", "8", "--height", "8", "--spp", "1", "--adaptive-threshold", "0",
          "--seed", "0", "--device", "cpu", "--no-progress", "--no-banner"]


def main() -> int:
    prismrt, work = sys.argv[1], Path(sys.argv[2])
    work.mkdir(parents=True, exist_ok=True)
    scene = work / "quad.usda"
    scene.write_text(SCENE, encoding="utf-8")
    broken = ["--scene", str(BROKEN), "--camera", BROKEN_CAMERA, *RENDER[2:]]
    cache = tempfile.mkdtemp(prefix="cache_", dir=work)
    env = clean_environment(cache)
    out = work / "out.exr"
    strict_out = work / "strict.exr"
    for path in (out, strict_out, work / "broken.exr"):
        path.unlink(missing_ok=True)
    cases = [
        ("no arguments (help)", [], 0),
        ("--help", ["--help"], 0),
        ("-h", ["-h"], 0),
        ("--version", ["--version"], 0),
        ("--list-devices", ["--list-devices"], 0),
        ("--cache-info", ["--cache-info", "--cache-dir", cache], 0),
        ("--cache-trim", ["--cache-trim", "--cache-dir", cache], 0),
        ("--clear-cache textures", ["--clear-cache", "textures", "--cache-dir", cache], 0),
        ("a render", ["--scene", str(scene), *RENDER, "--output", str(out)], 0),
        ("an unknown flag", ["--scene", str(scene), *RENDER, "--contract-no-such-flag", "1"], 1),
        ("a flag without its value", ["--scene", str(scene), *RENDER, "--spp"], 1),
        ("an invalid value", ["--scene", str(scene), *RENDER, "--device", "contract-no-such-device"], 1),
        ("a scene that does not exist", ["--scene", str(work / "missing.usda"), *RENDER,
                                         "--output", str(work / "missing.exr")], 1),
        ("no scene", ["--camera", "/Camera"], 1),
        ("--output-oiio-attrib without an '='", ["--scene", str(scene), *RENDER, "--output-oiio-attrib", "compression"], 1),
        ("--output-oiio-attrib with an empty name", ["--scene", str(scene), *RENDER, "--output-oiio-attrib", "=zip"], 1),
        ("--backdrop-shape with an unknown shape", ["--scene", str(scene), *RENDER, "--backdrop-shape", "dome"], 1),
        ("--curve-acceleration with an unknown level", ["--scene", str(scene), *RENDER, "--curve-acceleration", "exact"], 1),
        ("--backdrop-light-bounce with an unknown value", ["--scene", str(scene), *RENDER, "--backdrop-light-bounce",
                                                           "grey"], 1),
        ("--shadow-catcher with a prim the scene lacks", ["--scene", str(scene), *RENDER, "--shadow-catcher",
                                                          "/Missing"], 1),
        ("--shadow-catcher without a prim path", ["--scene", str(scene), *RENDER, "--shadow-catcher", "floor"], 1),
        ("--material-name without --material", ["--scene", str(scene), *RENDER, "--material-name", "x"], 1),
        ("a cache command with a render option", ["--cache-info", "--spp", "4"], 1),
        ("--self-test with a render option", ["--self-test", "report.txt", "--spp"], 1),
        ("a material that failed to load", [*broken, "--output", str(work / "broken.exr")], 1),
        ("--strict with a material that failed", [*broken, "--strict",
                                                  "--output", str(strict_out)], 1),
    ]
    failures = 0
    for name, args, expected in cases:
        result = subprocess.run([prismrt, *args], env=env, capture_output=True, text=True, errors="replace",
                                timeout=300)
        ok = result.returncode == expected
        print(f"{'ok' if ok else 'FAIL'}: {name}: exit {result.returncode} (expected {expected})")
        if not ok:
            failures += 1
            print(result.stdout[-2000:], result.stderr[-2000:], sep="\n")
    # The documented side effects: the render wrote its image, a failed
    # material still writes the image (magenta), --strict stops before it.
    for name, path, exists in (("the render's image", out, True),
                               ("the image with a failed material", work / "broken.exr", True),
                               ("no image with --strict", strict_out, False)):
        if path.exists() != exists:
            failures += 1
            print(f"FAIL: {name}: {path.name} {'missing' if exists else 'written'}")
    if failures:
        print(f"cli exit: {failures} failures")
        return 1
    print("cli exit: ok")
    return 0


if __name__ == "__main__":
    os.environ.setdefault("PYTHONIOENCODING", "utf-8")
    sys.exit(main())
