"""Folders whose names have characters outside ASCII, some of them outside the
Windows code page: a scene in one, the files it reads, its images and the
caches give exactly what a folder with a plain name gives.

    non_ascii_folders.py scenes <PrismRT> <prism_compare_images> <source dir> <prism_hydra_render>
    non_ascii_folders.py caches <PrismRT> <prism_compare_images> <source dir>
"""
import base64
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import urllib.parse

# Written as escapes: no file of the repository has such a name.
NAMES = ("plain", "Szene \u00fc \u00e9 \u5834\u9762")

# A MaterialX document with an image, UDIM tiles, a dome image and an IES
# profile, all in a folder named like the scene's own.
SCENE = """#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 1
    upAxis = "Y"
    subLayers = [@./NAME/mtlx_emission.usda@]
)

over "World"
{
    def "Tiles" (references = @./NAME/udim_tiles.usda@</World>)
    {
        double3 xformOp:translate = (0, 1.2, -1.5)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def DomeLight "Sky"
    {
        asset inputs:texture:file = @./NAME/dome_orientation.hdr@
        float inputs:intensity = 0.2
    }

    def SphereLight "Lamp" (prepend apiSchemas = ["ShapingAPI"])
    {
        float inputs:intensity = 200
        float inputs:radius = 0.1
        asset inputs:shaping:ies:file = @./NAME/cosine_lobe.ies@
        double3 xformOp:translate = (1.5, 2, 1)
        float3 xformOp:rotateXYZ = (-90, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateXYZ"]
    }
}
"""

# Its view reads a LUT file beside it.
COLOR_CONFIG = """ocio_profile_version: 2

search_path: .
roles: {default: ACEScg, scene_linear: ACEScg, data: Raw}
displays:
  Display:
    - !<View> {name: Half, colorspace: Half}
colorspaces:
  - !<ColorSpace> {name: ACEScg, encoding: scene-linear, isdata: false}
  - !<ColorSpace>
    name: Linear Rec.709 (sRGB)
    aliases: [lin_rec709]
    encoding: scene-linear
    isdata: false
    from_scene_reference: !<MatrixTransform> {matrix: [1.70505, -0.62179, -0.08326, 0, -0.13026, 1.1408, -0.01055, 0, -0.024, -0.12897, 1.15297, 0, 0, 0, 0, 1]}
  - !<ColorSpace>
    name: Half
    isdata: false
    from_scene_reference: !<FileTransform> {src: half.spi1d}
  - !<ColorSpace> {name: Raw, encoding: data, isdata: true}
"""
LUT = "Version 1\nFrom 0.0 1.0\nLength 2\nComponents 1\n{\n0.0\n0.5\n}\n"


def write_color_config(folder):
    (folder / "half.spi1d").write_text(LUT, encoding="utf-8")
    (folder / "config.ocio").write_text(COLOR_CONFIG, encoding="utf-8")
    return str(folder / "config.ocio")


def make_scenes(folder, source):
    """scene.usda, scene.gltf and textured.obj in `folder`; the files of the
    first two are in a folder of the same name inside it."""
    files = folder / folder.name
    fixtures = source / "tests/hydra/fixtures"
    shutil.copytree(fixtures / "mtlx_emission", files / "mtlx_emission")
    for file in (fixtures / "mtlx_emission.usda", fixtures / "dome_orientation.hdr", fixtures / "ies/cosine_lobe.ies",
                 *(source / "tests/gpu/fixtures/udim").iterdir(), *(source / "tests/gltf").glob("textured_*.png")):
        shutil.copy(file, files)
    for file in ("textured.obj", "textured.mtl", "checker.png", "specular.png", "shininess.png", "leaf.png",
                 "height.png", "normal.png"):
        shutil.copy(source / "tests/obj" / file, folder)
    (folder / "scene.usda").write_text(SCENE.replace("NAME", folder.name), encoding="utf-8")
    gltf = json.loads((source / "tests/gltf/textured.gltf").read_text(encoding="utf-8"))
    (files / "mesh.bin").write_bytes(base64.b64decode(gltf["buffers"][0]["uri"].split(",", 1)[1]))
    gltf["buffers"][0]["uri"] = "mesh.bin"
    for file in gltf["buffers"] + gltf["images"]:
        if not file["uri"].startswith("data:"):
            file["uri"] = urllib.parse.quote(f"{folder.name}/{file['uri']}")
    (folder / "scene.gltf").write_text(json.dumps(gltf), encoding="utf-8")


SIZE = 48
SETTINGS = ["--width", SIZE, "--height", SIZE, "--spp", 4, "--device", "cpu", "--seed", 0, "--adaptive-threshold", 0,
            "--no-progress"]
VIEW = ["--camera-position", "0,0,6", "--camera-target", "0,0,0", "--vfov", 45]


def run(arguments, cwd, env, expect=0):
    """Runs a program and returns its text, which is UTF-8."""
    result = subprocess.run([str(a) for a in arguments], cwd=cwd, env=env, capture_output=True, timeout=300)
    if result.returncode != expect:
        raise SystemExit(f"exit {result.returncode}, expected {expect}: {[str(a) for a in arguments]}\n"
                         + (result.stdout + result.stderr).decode("utf-8", "backslashreplace"))
    return (result.stdout + result.stderr).decode("utf-8")


def scenes(prism, compare, source, hydra, work):
    libraries = os.environ.get("PRISM_MATERIALX_LIBRARY_PATH")
    for name in NAMES:
        folder = work / name
        make_scenes(folder, source)
        env = {**os.environ, "PRISM_CACHE_DIR": str(folder / "cache"), "OCIO": write_color_config(folder),
               "PRISM_DISABLE_VULKAN": "1", "PRISM_DEVICE": "cpu"}
        if libraries:  # an installation in the folder
            shutil.copytree(libraries, folder / "libraries")
            env.update(PRISM_MATERIALX_LIBRARY_PATH=str(folder / "libraries"),
                       PXR_MTLX_STDLIB_SEARCH_PATHS=str(folder / "libraries"),
                       PRISM_MATERIALX_MDL=str(folder / "libraries/mdl"))
        # Names relative to the working directory, and full ones.
        run([prism, "--scene", "scene.usda", "--camera", "/World/Camera", "--output", "usd.exr", *SETTINGS], folder, env)
        run([prism, "--scene", folder / "scene.gltf", "--env", folder / name / "dome_orientation.hdr",
             "--output", folder / "gltf.exr", *VIEW, *SETTINGS], work, env)
        run([prism, "--scene", folder / "textured.obj", "--env-color", "1,1,1", "--output", folder / "obj.exr",
             *VIEW, *SETTINGS], work, env)
        run([hydra, folder / "scene.usda", "/World/Camera", folder / "hydra.exr", SIZE, SIZE, 4, "--seed", 0,
             "--adaptive-threshold", 0], work, env)
        for missing in ("missing.usda", "missing.gltf", "missing.obj"):
            text = run([prism, "--scene", folder / missing, "--output", folder / "missing.exr", *VIEW, *SETTINGS],
                       work, env, expect=1)
            if f"{name}" not in text:
                raise SystemExit(f"the error of {missing} does not name its folder: {text!a}")
        # Another file under the report's name: found, and left as it is.
        if "is not a self-test report" not in run([prism, "--self-test", folder / "scene.usda"], work, env, expect=1):
            raise SystemExit("--self-test does not find the file under its report's name")
    for image in ("usd.exr", "gltf.exr", "obj.exr", "hydra.exr"):
        run([compare, *(work / name / image for name in NAMES), "--exact"], work, os.environ)


def caches(prism, compare, source, work):
    """The platform's default cache folder in the user's folder: the same
    entries, written by one process and read by the next."""
    make_scenes(work / "scene", source)
    entries = []
    for name in NAMES:
        home = work / name
        home.mkdir()
        env = {**os.environ, "PRISM_DISABLE_VULKAN": "1", "LOCALAPPDATA": str(home), "XDG_CACHE_HOME": str(home),
               "HOME": str(home)}
        env.pop("PRISM_CACHE_DIR", None)
        written = []
        for image in ("cold.exr", "warm.exr"):
            run([prism, "--scene", work / "scene/scene.usda", "--camera", "/World/Camera", "--output", home / image,
                 *SETTINGS], work, env)
            written.append({p.relative_to(home).as_posix(): p.stat().st_mtime_ns for p in home.rglob("*")
                            if p.is_file() and p.suffix in (".exr", ".gpu", ".mdl", ".mtlx", ".png", ".txt", ".xml")
                            and p.parent != home})
        cold, warm = written
        if not cold:
            raise SystemExit(f"no cache entries in {home!a}")
        # A digest record is named after the full path of its file.
        names = sorted(f.rsplit("/", 1)[0] if "/fingerprints/" in f else f for f in cold)
        entries.append((names, sorted(f for f in warm if warm[f] != cold.get(f))))
        if str(home) not in run([prism, "--cache-info"], work, env):
            raise SystemExit("--cache-info does not name the cache folder")
        run([compare, work / NAMES[0] / "cold.exr", home / "cold.exr", "--exact"], work, os.environ)
        run([compare, home / "cold.exr", home / "warm.exr", "--exact"], work, os.environ)
    if entries[0] != entries[1]:
        raise SystemExit(f"the caches differ (entries, and those written again): {entries!a}")


if __name__ == "__main__":
    mode, *arguments = sys.argv[1:]
    with tempfile.TemporaryDirectory(prefix="prism-non-ascii-") as folder:
        {"scenes": scenes, "caches": caches}[mode](*(Path(a).resolve() for a in arguments), Path(folder).resolve())
    print("non-ASCII folders:", mode, "ok")
