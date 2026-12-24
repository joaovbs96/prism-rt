"""The command line's glTF and OBJ options and errors, the same through the built-in loaders and
through OpenUSD's file format plugins (PRISM_SCENE_LOADER=native|usd; docs/gltf.md).

    cli_scene_loaders.py <PrismRT> <prism_compare_images> <tests dir> <output dir> <native|usd> <check>
                         [<prism_hydra_render>]

With usd the plugins must be on PXR_PLUGINPATH_NAME. The checks `fallback` and `broken` run without
them, and are skipped (exit status 77) where OpenUSD finds them anyway. The checks file_<case> are the
files of scene_loader_files.py. The checks `hydra` and `skipped_files` need the last argument.
"""
import base64
import json
import os
import pathlib
import shutil
import subprocess
import sys

from scene_loader_files import CASES, OBJ, PLUGIN_ONLY, WHITE, mtl, write_gltf, write_obj

exe, compare, tests, output = (pathlib.Path(a).resolve() for a in sys.argv[1:5])
loader, check = sys.argv[5:7]
output.mkdir(parents=True, exist_ok=True)
options = tests / "gltf" / "loader_scene_options.gltf"
view = ["--camera-position", "0,0,8", "--camera-target", "0,0,0", "--vfov", "45.83662"]
note = ": opened with OpenUSD's plugin usd"
built_in = ": opened with the built-in loader"


def run(scene, args, expect=0, loader=loader, **variables):
    env = {**os.environ, "PRISM_SCENE_LOADER": loader, "PRISM_DISABLE_VULKAN": "1", **variables}
    if not loader:
        del env["PRISM_SCENE_LOADER"]
    command = [str(exe), "--scene", str(scene), "--width", "48", "--height", "32", "--spp", "16", "--seed", "1",
               "--adaptive-threshold", "0", "--device", "cpu", "--denoise", "none", "--no-progress", "--no-banner",
               "--working-space", "lin_rec709", "--max-sample-radiance", "0", "--max-indirect-radiance", "0", *args]
    result = subprocess.run(command, env=env, text=True, capture_output=True, encoding="utf-8", errors="replace")
    if expect is not None and result.returncode != expect:
        raise SystemExit(f"exit {result.returncode}, expected {expect}: {args}\n{result.stdout}\n{result.stderr}")
    # A load names its loader once.
    if expect == 0 and loader and [result.stdout.count(line) for line in (note, built_in)] != \
            [loader == "usd", loader == "native"]:
        raise SystemExit(f"{scene} did not load through the loader {loader}:\n{result.stdout}")
    return result


def render(name, args, loader=loader):
    image = output / f"{check}_{loader or 'default'}_{name}.exr"
    run(options, [*args, "--output", str(image)], loader=loader)
    return image


def same(a, b, *args):
    return subprocess.run([str(compare), str(a), str(b), *(args or ["--tolerance", "1e-3"])],
                          capture_output=True).returncode == 0


def fails(scene, args, message):
    image = output / f"{check}_{loader}_failed.exr"
    image.unlink(missing_ok=True)
    errors = run(scene, [*args, "--output", str(image)], expect=1).stderr
    if message not in errors.replace("\\", "/"):
        raise SystemExit(f"no '{message}' in the errors of {args}:\n{errors}")
    if image.exists():
        raise SystemExit(f"a failed run wrote an image: {args}")


def camera():
    # The unnamed camera 0 by its node and by its index (its node's rest position, not the
    # animation's), camera 1 by its name and by its index, for the image's aspect ratio.
    reference = render("lookat", view)
    assert same(reference, render("node", ["--camera", "view point"])), "the node's name gives another camera"
    assert same(reference, render("index", ["--camera", "0"])), "the index 0 gives another camera"
    side = render("side_lookat", ["--camera-position", "1,0,8", "--camera-target", "1,0,0", "--vfov", "22.91831"])
    assert same(side, render("name", ["--camera", "side cam"])), "the camera's name gives another camera"
    assert same(side, render("index_1", ["--camera", "1"])), "the index 1 gives another camera"
    assert not same(reference, side), "the two cameras render the same image"
    if loader == "usd":
        path = "/loader_scene_options/view_point/Camera"
        assert same(reference, render("path", ["--camera", path])), "the prim path gives another camera"
    fails(tests / "gltf" / "loader_light_point.gltf", ["--camera", "nope"],
          "The glTF scene has no camera 'nope' (cameras: 0 'top', 1 'ortho')")
    fails(tests / "gltf" / "textured.gltf", ["--camera", "nope"],
          "The glTF scene has no camera 'nope' (it has no cameras)")


def variant():
    images = [render("own", view)]
    for name in ("Night look", "2nd look"):
        images.append(render(name.replace(" ", "_"), [*view, "--gltf-variant", name]))
    assert not same(images[0], images[1]) and not same(images[0], images[2]) and not same(images[1], images[2]), \
        "two variants render the same image"
    if loader == "usd":
        for name, image in (("Night look", images[1]), ("2nd look", images[2])):
            native = render(name.replace(" ", "_"), [*view, "--gltf-variant", name], loader="native")
            assert same(native, image, "--tolerance", "0.01"), f"variant '{name}' differs from the built-in loader's"
    fails(tests / "gltf" / "variants.gltf", [*view, "--gltf-variant", "nope"],
          "variants.gltf; available variants: 'green_variant', 'blue_variant'")
    fails(tests / "gltf" / "textured.gltf", [*view, "--gltf-variant", "nope"], "the file has no material variants")


def light_scale():
    # Twice the light is one stop.
    scaled = render("scaled", [*view, "--gltf-light-scale", "2"])
    assert same(scaled, render("stop", [*view, "--exposure", "1"])), "--gltf-light-scale 2 is not one stop"
    assert not same(scaled, render("plain", view)), "--gltf-light-scale 2 changes nothing"


def errors():
    for name in ("gltf", "glb", "obj"):
        (output / f"broken.{name}").write_text("{ broken\nf broken\n", encoding="ascii")
    fails(output / "missing.gltf", view, "glTF file not found: ")
    fails(output / "missing.obj", view, "OBJ file not found: ")
    fails(output / "broken.gltf", view, "Failed to parse glTF file: ")
    fails(output / "broken.glb", view, "Failed to parse glTF file: ")
    fails(output / "broken.obj", view, "Scene contains no renderable geometry")
    fails(options, [], "--scene and an explicit camera source are required")
    fails(options, [*view, "--render-settings", "/Render"], "--render-settings requires a USD scene")
    fails(tests / "obj" / "pbr.obj", ["--camera", "camera"], "--camera prim paths require a USD scene")


def default():
    # Without PRISM_SCENE_LOADER: the plugin, also for a file that it cannot read.
    image = output / "default.exr"
    result = run(options, [*view, "--output", str(image)], loader="")
    assert note in result.stdout and built_in not in result.stdout, "the default is not the plugin"
    assert same(image, render("explicit", view), "--exact"), "the default renders another image than the plugin"
    unreadable = output / "default_broken.gltf"
    unreadable.write_text("{ broken\n", encoding="ascii")
    result = run(unreadable, view, expect=1, loader="")
    assert "Failed to parse glTF file: " in result.stderr and built_in not in result.stdout, \
        "a file that the plugin cannot read went to the built-in loader"


def hydra():
    # The default is the loader of Hydra, which only sees USD: files that the built-in loaders render
    # differently, referenced by a stage with a camera and a light.
    scenes = output / "all_scenes.gltf"
    document = json.loads((tests / "gltf" / "loader_scenes.gltf").read_text(encoding="utf-8"))
    del document["scene"]
    document["materials"] = [{"pbrMetallicRoughness": {"baseColorFactor": [0.2, 0.2, 0.2, 1], "metallicFactor": 0}}]
    document["meshes"][0]["primitives"][0]["material"] = 0
    scenes.write_text(json.dumps(document), encoding="utf-8")
    for scene, x, z in ((scenes, 8, 5), (tests / "obj" / "displaced.obj", 1, 5)):
        stage = output / f"hydra_{scene.stem}.usda"
        stage.write_text(f'''#usda 1.0
(
    metersPerUnit = 1
    upAxis = "Y"
)
def Xform "File" (references = @{scene.as_posix()}@) {{}}
def DomeLight "Light"
{{
    float inputs:intensity = 1
}}
def Camera "Camera"
{{
    float focalLength = 24
    float horizontalAperture = 36
    float verticalAperture = 24
    double3 xformOp:translate = ({x}, 0, {z})
    uniform token[] xformOpOrder = ["xformOp:translate"]
}}
''', encoding="utf-8")
        images = {by: output / f"hydra_{scene.stem}_{by or 'default'}.exr" for by in ("", "native", "hydra")}
        for by in ("", "native"):
            run(scene, ["--camera-position", f"{x},0,{z}", "--camera-target", f"{x},0,0", "--vfov", "53.1301024",
                        "--env-color", "1,1,1", "--output", str(images[by])], loader=by)
        subprocess.run([sys.argv[7], str(stage), "/Camera", str(images["hydra"]), "48", "32", "16", "--seed", "1",
                        "--adaptive-threshold", "0", "--working-space", "lin_rec709", "--sample-clamp", "0",
                        "--indirect-clamp", "0", "--default-dome", "false"], check=True,
                       env={**os.environ, "PRISM_DISABLE_VULKAN": "1", "PRISM_DEVICE": "cpu"})
        assert same(images[""], images["hydra"], "--tolerance", "0.01"), f"{scene.name} differs in Hydra"
        assert not same(images["native"], images["hydra"], "--tolerance", "0.01"), \
            f"{scene.name} does not tell the loaders apart"


def upper_case():
    # .GLTF, .GLB and .OBJ as in lower case, with the options that need the loader.
    (output / "pbr.mtl").write_bytes((tests / "obj" / "pbr.mtl").read_bytes())
    shutil.copy(tests / "obj" / "roughness.png", output)
    side = ["--camera", "side cam", "--gltf-variant", "Night look"]
    for scene, args in ((options, side), (tests / "gltf" / "embedded.glb", [*view, "--env-color", "1,1,1"]),
                        (tests / "obj" / "pbr.obj", [*view, "--env-color", "1,1,1"])):
        renamed = output / f"UPPER_{loader}_{scene.stem}{scene.suffix.upper()}"
        shutil.copy(scene, renamed)
        pair = [output / f"upper_case_{loader}_{scene.stem}_{i}.exr" for i in range(2)]
        for file, image in zip((scene, renamed), pair):
            run(file, [*args, "--output", str(image)])
        assert same(*pair), f"{renamed.name} differs from {scene.name}"


def file(case):
    # The file and its plain counterpart through the built-in loader, then the file through this one.
    scene, plain, light = CASES[case](output / "files" / case)
    light = ["--env-color", "1,1,1"] if light == WHITE else ["--env", str(tests / "gltf" / "studio_env.hdr")]
    images = []
    for name, path, by in (("plain", plain, "native"), ("native", scene, "native"), (loader, scene, loader)):
        images.append(output / f"file_{case}_{name}.exr")
        run(path, ["--camera-position", "0,0,5", "--camera-target", "0,0,0", "--vfov", "34", *light,
                   "--output", str(images[-1])], loader=by)
    if case not in PLUGIN_ONLY:
        assert same(images[0], images[1]), f"{case} differs from the plain file with the built-in loader"
    assert same(images[0], images[2], "--tolerance", "0.01"), f"{case} differs from the plain file"


def images():
    # The built-in loader's image, within a fraction of the noise between two seeds. A quad is
    # refined as one face here and as two triangles there: the displaced one is two triangles.
    shutil.copy(tests / "obj" / "height.png", output)
    (output / "ridged.mtl").write_text("newmtl ridged\nKd 0.8 0.8 0.8\nKs 0 0 0\nillum 1\n"
                                       "disp -mm 0 0.3 height.png\n", encoding="ascii")
    (output / "ridged.obj").write_text(
        "mtllib ridged.mtl\nusemtl ridged\nv -2 -1.5 0\nv 2 -1.5 0\nv 2 1.5 0\nv -2 1.5 0\n"
        "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nvn 0 0 1\nf 1/1/1 2/2/1 3/3/1\nf 1/1/1 3/3/1 4/4/1\n", encoding="ascii")
    white = ["--env-color", "1,1,1"]
    studio = ["--env", str(tests / "gltf" / "studio_env.hdr")]
    near = ["--camera-position", "0,0,2.6", "--camera-target", "0,0,0"]
    # The built-in OBJ loader gives each triangle its own tangents, whatever the option says.
    obj = ["--camera-position", "0,0,6", "--camera-target", "0,0,0", "--vfov", "45", "--shared-tangents", "off"]
    wide = ["--camera-position", "2,1,10", "--camera-target", "2,1,0", "--vfov", "45"]
    for scene, args, tolerance in (("gltf/ktx2_only.gltf", [*near, *studio], 0.01),
                                   ("gltf/ktx2_basisu.gltf", [*near, *studio], 0.01),
                                   ("gltf/loader_malformed_index_range.gltf", [*wide, *white], 0.01),
                                   ("obj/emissive.obj", [*obj, "--env-color", "0,0,0"], 0.01),
                                   ("obj/pbr.obj", [*obj, *studio], 0.01),
                                   # The plugin bakes bump and Ns maps into 8-bit images.
                                   ("obj/textured.obj", [*obj, *studio], 0.02),
                                   (output / "ridged.obj", [*obj, *studio], 0.01)):
        name = pathlib.Path(scene).stem
        pair = [output / f"images_{name}_{by}.exr" for by in ("native", "usd")]
        for image, by in zip(pair, ("native", "usd")):
            run(tests / scene, [*args, "--output", str(image)], loader=by)
        result = subprocess.run([str(compare), str(pair[0]), str(pair[1]), "--tolerance", str(tolerance)],
                                capture_output=True, text=True)
        if result.returncode:
            raise SystemExit(f"{scene} differs from the built-in loader's image:\n{result.stdout}{result.stderr}")


def malformed():
    # What the plugin drops or replaces fails --strict; without it the rest of the file renders.
    for scene in ("gltf/loader_malformed_index_range.gltf", "gltf/loader_malformed_truncated.gltf",
                  "gltf/loader_malformed_accessor.gltf", "gltf/loader_malformed_count.gltf",
                  "obj/malformed_indices.obj"):
        image = output / f"malformed_{pathlib.Path(scene).stem}.exr"
        run(tests / scene, [*view, "--output", str(image)])
        fails(tests / scene, [*view, "--strict"], "strict mode: ")
    empty = tests / "gltf" / "loader_malformed_all.gltf"
    fails(empty, view, "Scene contains no renderable geometry")
    fails(empty, [*view, "--strict"], "strict mode: ")
    for scene in ("gltf/textured.gltf", "gltf/emission_unlit.gltf", "gltf/loader_tangents.gltf", "obj/pbr.obj"):
        run(tests / scene, [*view, "--strict", "--output", str(output / "malformed_none.exr")])


def fallback():
    if "no file format plugin" not in run(options, view, expect=None, loader="usd").stderr:
        print("OpenUSD has a glTF plugin in this environment")
        sys.exit(77)
    # Without a plugin: the built-in loader, and nothing more in the output.
    automatic, native = output / "fallback.exr", output / "fallback_native.exr"
    results = [run(options, [*view, "--output", str(image)], loader=by)
               for image, by in ((automatic, ""), (native, "native"))]
    assert built_in in results[0].stdout, "the output does not name the built-in loader"
    if results[0].stderr != results[1].stderr:
        raise SystemExit(f"without a plugin the errors are other ones:\n{results[0].stderr}\nnot\n{results[1].stderr}")
    assert same(automatic, native, "--exact"), "the fallback renders another image than the built-in loader"
    for value, message in (("usd", "OpenUSD has no file format plugin for .gltf"),
                           ("other", "PRISM_SCENE_LOADER must be native or usd")):
        if message not in run(options, view, expect=1, loader=value).stderr:
            raise SystemExit(f"PRISM_SCENE_LOADER={value} does not say: {message}")


def broken():
    if "no file format plugin" not in run(options, view, expect=None, loader="usd").stderr:
        print("OpenUSD has a glTF plugin in this environment")
        sys.exit(77)
    # A plugin whose library does not load: a warning and the built-in loader, or an error where it is asked for.
    folder = output / "broken_plugin"
    folder.mkdir(exist_ok=True)
    (folder / "plugInfo.json").write_text(json.dumps({"Plugins": [{
        "Name": "brokenGltf", "Type": "library", "Root": ".", "ResourcePath": ".", "LibraryPath": "missing.library",
        "Info": {"Types": {"BrokenGltfFileFormat": {
            "bases": ["SdfFileFormat"], "displayName": "glTF", "extensions": ["gltf", "glb"], "formatId": "gltf",
            "primary": True, "target": "usd"}}}}]}), encoding="ascii")
    path = {"PXR_PLUGINPATH_NAME": os.pathsep.join(filter(None, (str(folder), os.environ.get("PXR_PLUGINPATH_NAME"))))}
    image = output / "broken.exr"
    result = run(options, [*view, "--output", str(image)], loader="", **path)
    warning = "OpenUSD cannot load its file format plugin for .gltf"
    if built_in not in result.stdout or (result.stdout + result.stderr).count(warning) != 1:
        raise SystemExit(f"no built-in loader with one warning:\n{result.stdout}\n{result.stderr}")
    assert same(image, render("native", view), "--exact"), "the fallback renders another image than the built-in loader"
    if "cannot load its file format plugin for .gltf" not in run(options, view, expect=1, loader="usd", **path).stderr:
        raise SystemExit("PRISM_SCENE_LOADER=usd does not say that the plugin does not load")


def skipped_files():
    # Files that the plugins don't open as a protection: the plugin's warning and one hint, and the
    # rest renders. The built-in loader opens them.
    folder = output / "skipped_files"
    shutil.rmtree(folder, ignore_errors=True)
    (folder / "textures").mkdir(parents=True)
    white = ["--camera-position", "0,0,5", "--camera-target", "0,0,0", "--vfov", "34", "--env-color", "1,1,1"]
    hint = "PRISM_SCENE_LOADER=native opens it"

    def warns(log):
        if " unsafe " not in log or log.count(hint) != 1:
            raise SystemExit(f"not one hint after the plugin's warnings:\n{log}")

    plain = write_gltf(folder / "plain")
    for side in ("left", "right"):
        shutil.copy(folder / "plain" / f"{side}.png", folder / "textures")
    maps = "".join(mtl(side, f"map_Kd ../textures/{side}.png") for side in ("left", "right"))
    scenes = {
        "plain_gltf": plain, "plain_obj": write_obj(folder / "plain_obj"),
        "gltf": write_gltf(folder / "gltf", names="../textures/{}.png"),
        "obj_map": write_obj(folder / "obj_map", files={"scene.mtl": maps}),
        "obj_library": write_obj(folder / "obj_library", OBJ.replace("scene.mtl", "../textures/scene.mtl"),
                                 {"../textures/scene.mtl": mtl("left") + mtl("right")})}
    images = {}
    for name, scene in scenes.items():
        images[name] = [folder / f"{name}_{by}.exr" for by in ("native", "usd")]
        for by, image in zip(("native", "usd"), images[name]):
            log = run(scene, [*white, "--output", str(image)], loader=by).stderr
            if name.startswith("plain") or by == "native":
                assert hint not in log, f"{name} gives the hint with the loader {by}:\n{log}"
            else:
                warns(log)
        reference = images["plain" + scene.suffix.replace(".", "_")][0]
        assert same(reference, images[name][0], "--tolerance", "0.01"), f"{name}: a file is missing"
        assert same(*images[name], "--tolerance", "0.01") == name.startswith("plain"), \
            f"{name}: the plugin read other files than expected"

    # A buffer: the scene does not open.
    document = json.loads(plain.read_text(encoding="utf-8"))
    buffer = document["buffers"][0]
    (folder / "textures" / "scene.bin").write_bytes(base64.b64decode(buffer["uri"].split(",", 1)[1]))
    buffer["uri"] = "../textures/scene.bin"
    outside = folder / "plain" / "buffer.gltf"
    outside.write_text(json.dumps(document), encoding="utf-8")
    log = run(outside, white, expect=1).stderr
    assert "Failed to parse glTF file: " in log, log
    warns(log)
    run(outside, [*white, "--output", str(folder / "buffer.exr")], loader="native")

    # Referenced in a USD stage, on the command line and in Hydra: only the plugins' warnings.
    stage = folder / "stage.usda"
    stage.write_text(f'''#usda 1.0
def Xform "Gltf" (references = @{scenes["gltf"].as_posix()}@) {{}}
def Xform "Obj" (references = @{scenes["obj_map"].as_posix()}@) {{}}
def Camera "Camera"
{{
    double3 xformOp:translate = (0, 0, 5)
    uniform token[] xformOpOrder = ["xformOp:translate"]
}}
''', encoding="utf-8")
    env = {**os.environ, "PRISM_DISABLE_VULKAN": "1", "PRISM_DEVICE": "cpu"}
    for command in ([str(exe), "--scene", str(stage), "--camera", "/Camera", "--width", "48", "--height", "32",
                     "--spp", "1", "--device", "cpu", "--no-progress", "--output", str(folder / "stage.exr")],
                    [sys.argv[7], str(stage), "/Camera", str(folder / "hydra.exr"), "48", "32", "1"]):
        result = subprocess.run(command, env=env, text=True, capture_output=True, encoding="utf-8", errors="replace")
        assert result.returncode == 0, result.stderr
        log = result.stdout + result.stderr
        assert "Rejected unsafe" in log and "Skipping unsafe" in log and hint not in log, log


if check.startswith("file_"):
    file(check[5:])
else:
    {"camera": camera, "variant": variant, "light_scale": light_scale, "errors": errors, "images": images,
     "malformed": malformed, "fallback": fallback, "broken": broken, "default": default, "hydra": hydra,
     "upper_case": upper_case, "skipped_files": skipped_files}[check]()
