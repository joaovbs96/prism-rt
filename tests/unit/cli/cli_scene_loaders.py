"""The command line's glTF and OBJ options and errors, the same through the built-in loaders and
through OpenUSD's file format plugins (PRISM_SCENE_LOADER=native|usd; docs/gltf.md).

    cli_scene_loaders.py <PrismRT> <prism_compare_images> <tests dir> <output dir> <native|usd> <check>

With usd the plugins must be on PXR_PLUGINPATH_NAME. The check `fallback` runs without them, and
is skipped (exit status 77) where OpenUSD finds them anyway. The checks file_<case> are the files
of scene_loader_files.py.
"""
import os
import pathlib
import shutil
import subprocess
import sys

from scene_loader_files import CASES, PLUGIN_ONLY, WHITE

exe, compare, tests, output = (pathlib.Path(a).resolve() for a in sys.argv[1:5])
loader, check = sys.argv[5:7]
output.mkdir(parents=True, exist_ok=True)
options = tests / "gltf" / "loader_scene_options.gltf"
view = ["--camera-position", "0,0,8", "--camera-target", "0,0,0", "--vfov", "45.83662"]
note = ": opened with OpenUSD's plugin usd"


def run(scene, args, expect=0, loader=loader):
    env = {**os.environ, "PRISM_SCENE_LOADER": loader, "PRISM_DISABLE_VULKAN": "1"}
    if not loader:
        del env["PRISM_SCENE_LOADER"]
    command = [str(exe), "--scene", str(scene), "--width", "48", "--height", "32", "--spp", "16", "--seed", "1",
               "--adaptive-threshold", "0", "--device", "cpu", "--denoise", "none", "--no-progress", "--no-banner",
               "--working-space", "lin_rec709", "--max-sample-radiance", "0", "--max-indirect-radiance", "0", *args]
    result = subprocess.run(command, env=env, text=True, capture_output=True, encoding="utf-8", errors="replace")
    if expect is not None and result.returncode != expect:
        raise SystemExit(f"exit {result.returncode}, expected {expect}: {args}\n{result.stdout}\n{result.stderr}")
    # A load through a plugin names it once.
    if expect == 0 and loader and result.stdout.count(note) != (loader == "usd"):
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
    # Without PRISM_SCENE_LOADER: one of the two loaders, which the note tells apart.
    image = output / "default.exr"
    route = "usd" if note in run(options, [*view, "--output", str(image)], loader="").stdout else "native"
    assert same(image, render("explicit", view, loader=route), "--exact"), f"the default is not the loader {route}"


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
    # Without a plugin: the built-in loader, and nothing more on standard error.
    automatic, native = output / "fallback.exr", output / "fallback_native.exr"
    errors = ["".join(line for line in run(options, [*view, "--output", str(image)], loader=by).stderr.splitlines(True)
                      if "PRISM_SCENE_LOADER is an unsupported override" not in line)
              for image, by in ((automatic, ""), (native, "native"))]
    if errors[0] != errors[1]:
        raise SystemExit(f"without a plugin the errors are other ones:\n{errors[0]}\nnot\n{errors[1]}")
    assert same(automatic, native, "--exact"), "the fallback renders another image than the built-in loader"
    for value, message in (("usd", "OpenUSD has no file format plugin for .gltf"),
                           ("other", "PRISM_SCENE_LOADER must be native or usd")):
        if message not in run(options, view, expect=1, loader=value).stderr:
            raise SystemExit(f"PRISM_SCENE_LOADER={value} does not say: {message}")


if check.startswith("file_"):
    file(check[5:])
else:
    {"camera": camera, "variant": variant, "light_scale": light_scale, "errors": errors, "images": images,
     "malformed": malformed, "fallback": fallback, "default": default, "upper_case": upper_case}[check]()
