"""CLI-vs-Python parity (docs/python.md): each case renders one scene with the
command line and through Python (the loader, resolve_render_settings and a
Session) with the same seed, sample count and settings, and the two images must
be bit-identical (prism_compare_images --exact). Both run the same loaders and
the same device, so there is no tolerance.

CTest runs one test per case (prism_python_parity_<case>); the case is
selected with PRISM_PARITY_CASE, and without it every case runs under pytest.
"""

from __future__ import annotations

import os
import subprocess
from pathlib import Path

import pytest

import prismrt as prism

usd = pytest.importorskip("prismrt.usd")

CLI = os.environ.get("PRISM_TEST_CLI")
COMPARE = os.environ.get("PRISM_TEST_COMPARE")
FIXTURES = "tests/hydra/fixtures/"


def usd_case(name, scene, *, camera="/World/Camera", width=64, height=64, spp=16, **extra):
    if not (scene.startswith("tests/") or os.path.isabs(scene)):
        scene = FIXTURES + scene
    return dict(name=name, kind="usd", scene=scene, camera=camera,
                width=width, height=height, spp=spp, **extra)


def gltf_case(name, scene, eye=None, target=None, fov=None, *, width=64, height=64, spp=16, **extra):
    """A look-at camera (eye, target, fov), or ``camera``: one of the file's
    cameras by name or index (--camera)."""
    return dict(name=name, kind="gltf", scene="tests/gltf/" + scene, eye=eye, target=target, fov=fov, width=width,
                height=height, spp=spp, **extra)


def obj_case(name, scene, eye, target, fov, *, width=64, height=64, spp=16, **extra):
    return dict(name=name, kind="obj", scene="tests/obj/" + scene, eye=eye, target=target, fov=fov, width=width,
                height=height, spp=spp, **extra)


# Keys: time (--time), settings_prim (--render-settings), max_depth (--max-depth),
# working_space (--working-space), env (environment of both renders),
# backdrop (--backdrop style), camera of a glTF case (--camera), products (the
# RenderSettings prim's products: no --output, each product file compared part
# by part), env_map (--env, a path under the source tree), env_color
# (--env-color) and env_exposure (--env-exposure).
# The volume fixture CTest writes beside the package (prism_volume_usd_fixture).
VOLUME_SCENE = str(Path(os.environ.get("PRISM_TEST_PACKAGE", "")).parent / "volume_fixture" / "volume_cloud.usda")
CASES = [
    # A UsdVol volume of an OpenVDB file.
    usd_case("volume_usd", VOLUME_SCENE, spp=32),
    # Lights: UsdLux types (lights.usda), shaping, IES, area spotlight,
    # emissive mesh, light and shadow linking, lights in instanced prototypes.
    usd_case("lights", "lights.usda"),
    usd_case("spotlight", "spotlight.usda", width=512, height=128),
    usd_case("ies_light", "ies_light.usda", width=512, height=128),
    usd_case("spotlight_area", "spotlight_area.usda", width=96, height=64, spp=64),
    usd_case("emissive_mesh", "emissive.usda"),
    usd_case("linking", "linking.usda"),
    usd_case("instanced_linking", "instanced_linking.usda", width=96, height=64),
    usd_case("rect_light_texture", "rect_light_texture.usda", working_space="lin_rec709"),
    # Domes.
    usd_case("dome_loose", "dome_assets/scene_loose.usda", width=96, height=96),
    usd_case("dome_usdz", "dome_assets/scene_usdz.usda", width=96, height=96),
    usd_case("dome_orientation", "dome_orientation.usda", camera="/World/CameraPosZ", spp=32,
             working_space="lin_rec709"),
    # Materials: UsdPreviewSurface and MaterialX in USD, glTF-style materials
    # in USD, repaired declarations, glTF and OBJ/MTL files.
    usd_case("preview_surface", "parity.usda"),
    usd_case("preview_mtlx", "preview_mtlx_parity.usda"),
    usd_case("mtlx_emission", "mtlx_emission.usda", env={"PRISM_MAX_VARYING_EMITTER_TRIANGLES": "100"}),
    usd_case("gltf_pbr_in_usd", "gltf_thin_walled.usda", width=160, height=64, spp=32),
    usd_case("declaration_repairs", "declaration_repairs.usda"),
    gltf_case("gltf_textured", "textured.gltf", (0, 0, 5), (0, 0, 0), 35, width=96, height=48),
    gltf_case("gltf_rough_spheres", "metal_rough_spheres.gltf", (0, 0, 12), (0, 0, 0), 30, width=96, height=48),
    obj_case("obj_textured", "textured.obj", (0, 0, 6), (0, 0, 0), 45, width=96, height=96),
    obj_case("obj_pbr", "pbr.obj", (0, 0, 6), (0, 0, 0), 45, width=96, height=96),
    # Textures: filtering, texture coordinate sets, UDIM tiles.
    usd_case("texture_filtering", "texture_filtering.usda"),
    usd_case("texcoord_sets", "texcoord_sets.usda"),
    usd_case("udim_tiles", "tests/gpu/fixtures/udim/udim_tiles.usda"),
    # Instancing.
    usd_case("instances", "instances.usda"),
    # BasisCurves: bases, wraps, widths, instancing.
    usd_case("curves_bases", "curves_bases.usda", width=96, height=96),
    usd_case("curves_wrap", "curves_wrap.usda", width=96, height=96),
    usd_case("curves_instanced", "curves_instanced.usda", width=96, height=96),
    usd_case("instance_primvars", "instance_primvars.usda"),
    usd_case("native_instance_bindings", "native_instance_bindings.usda"),
    # Subdivision and displacement.
    usd_case("subdivision", "subdivision_level.usda", width=32, height=32, spp=4, settings_prim="/Render/Hull"),
    usd_case("displacement", "displacement.usda"),
    # Skinning.
    usd_case("skinned_t1", "skinned.usda", time=1),
    usd_case("skinned_t2", "skinned.usda", time=2),
    usd_case("skel_instanced", "skel_instanced.usda", width=64, height=48, spp=4),
    # Motion blur: the camera's shutter, moving transforms and points.
    usd_case("motion_camera", "motion_camera.usda", spp=32, time=1),
    usd_case("motion_transform", "motion_transform.usda", spp=32, time=1),
    usd_case("motion_deform", "motion_deform.usda", spp=32, time=1),
    # Skinned normals, at a time and under motion blur.
    usd_case("skel_normals", "skel_normals.usda", time=1),
    usd_case("motion_skel_normals", "motion_skel_normals.usda", spp=32, time=1),
    # Cameras: exposure, depth of field, clipping ranges.
    usd_case("camera_exposure", "camera_exposure.usda"),
    usd_case("clipping_inverted", "clipping_range_repair.usda", camera="/World/Inverted", width=32, height=32, spp=4),
    usd_case("clipping_infinite_far", "clipping_range_repair.usda", camera="/World/InfiniteFar", width=32, height=32,
             spp=4),
    # Media and subsurface scattering.
    usd_case("sss_furnace", "sss_furnace.usda"),
    usd_case("cutout_medium", "cutout_medium.usda"),
    # Backdrop.
    usd_case("backdrop_dark", "backdrop.usda", camera=None, backdrop="dark", spp=64, width=96, height=64),
    usd_case("backdrop_wall", "backdrop.usda", camera=None, backdrop="light", backdrop_shape="wall", spp=64,
             width=96, height=64),
    usd_case("backdrop_neutral", "backdrop.usda", camera=None, backdrop="light", backdrop_light_bounce="neutral",
             spp=64, width=96, height=64),
    # Shadow catchers of every kind before a visible dome.
    usd_case("shadow_catcher", "shadow_catcher.usda", spp=32),
    # glTF cameras: by name with the file's lights (perspective, the image's
    # aspect ratio) and by index (orthographic).
    gltf_case("gltf_camera_name", "loader_light_point.gltf", camera="top", width=96, height=48),
    gltf_case("gltf_camera_index", "loader_floor.gltf", camera="1", width=48, height=64),
    # Render products: beauty and AOV layers in one part and a part per var
    # (one render), and a data-window crop and a pixel aspect ratio.
    usd_case("products_aovs", "light_aovs.usda", camera=None, products=True, spp=8),
    usd_case("products_crop", "render_settings_crop.usda", camera=None, products=True, spp=8),
    # --env, --env-color and --env-exposure: in place of the stage's domes,
    # on a glTF file, and in place of the backdrop's dome.
    usd_case("env_map", "dome_assets/scene_loose.usda", width=96, height=96, env_map="tests/gltf/studio_env.hdr",
             env_exposure=0.5),
    gltf_case("env_map_gltf", "textured.gltf", (0, 0, 5), (0, 0, 0), 35, width=96, height=48,
              env_map="tests/gltf/studio_env.hdr"),
    obj_case("env_color", "textured.obj", (0, 0, 6), (0, 0, 0), 45, env_color=(0.2, 0.3, 0.4), env_exposure=-1),
    usd_case("env_backdrop", "backdrop.usda", camera=None, backdrop="light", spp=32, width=96, height=64,
             env_map="tests/hydra/fixtures/dome_sun.hdr"),
]
BY_NAME = {case["name"]: case for case in CASES}
assert len(BY_NAME) == len(CASES)

selected = os.environ.get("PRISM_PARITY_CASE")
if selected:
    CASES = [BY_NAME[selected]]


def cli_command(case, path, output, source_dir):
    command = [CLI, "--scene", path, "--spp", str(case["spp"]), "--device", "cpu", "--adaptive-threshold", "0",
               "--seed", "0"]
    if case.get("products"):
        # The RenderSettings prim's products, written into the output folder.
        command += ["--output-dir", str(output)]
    else:
        command += ["--width", str(case["width"]), "--height", str(case["height"]), "--output", str(output)]
    if case["kind"] == "usd":
        if case.get("camera"):
            command += ["--camera", case["camera"]]
    elif case.get("camera"):
        command += ["--camera", case["camera"]]
    else:
        command += ["--camera-position", ",".join(map(str, case["eye"])), "--camera-target",
                    ",".join(map(str, case["target"])), "--vfov", str(case["fov"])]
    if case.get("settings_prim"):
        command += ["--render-settings", case["settings_prim"]]
    if "time" in case:
        command += ["--time", str(case["time"])]
    if "max_depth" in case:
        command += ["--max-depth", str(case["max_depth"])]
    if "working_space" in case:
        command += ["--working-space", case["working_space"]]
    if "backdrop" in case:
        command += ["--backdrop", case["backdrop"]]
    if "backdrop_shape" in case:
        command += ["--backdrop-shape", case["backdrop_shape"]]
    if "backdrop_light_bounce" in case:
        command += ["--backdrop-light-bounce", case["backdrop_light_bounce"]]
    if "env_map" in case:
        command += ["--env", str(Path(source_dir) / case["env_map"])]
    if "env_color" in case:
        command += ["--env-color", ",".join(map(str, case["env_color"]))]
    if "env_exposure" in case:
        command += ["--env-exposure", str(case["env_exposure"])]
    return command


def environment_override(case, source_dir):
    """The EnvironmentDesc of --env / --env-color, or None."""
    exposure = float(case.get("env_exposure", 0.0))
    if "env_map" in case:
        return prism.environment_from_file(str(Path(source_dir) / case["env_map"]), exposure=exposure)
    if "env_color" in case:
        return prism.constant_environment(case["env_color"], exposure=exposure)
    return None


def session_options(case, resolved, camera, width, height):
    options = prism.SessionOptions.from_environment()
    if resolved:
        resolved.apply_to(options)
    options.device = prism.DevicePreference.Cpu
    options.allow_fallback = False
    options.width = width
    options.height = height
    if isinstance(camera, prism._prism.CameraId):
        options.camera = camera
    else:
        options.camera_desc = camera
    settings = options.settings
    settings.samples = case["spp"]
    settings.adaptive_threshold = 0.0
    settings.seed = 0
    if "max_depth" in case:
        settings.max_depth = case["max_depth"]
    options.settings = settings
    return options


def render_python(case, path, output, source_dir):
    """The CLI's flow for one view (or each product) through the public Python API."""
    kind = case["kind"]
    time = case.get("time")
    products = bool(case.get("products"))
    resolved = (usd.resolve_render_settings(path, settings_prim=case.get("settings_prim") or "",
                                            output_directory=str(output) if products else "")
                if kind == "usd" else None)
    renderer_options = prism.RendererOptions.from_environment()
    if resolved:
        resolved.apply_to(renderer_options)
    if "working_space" in case:
        renderer_options.color.working_space = case["working_space"]
    renderer = prism.Renderer(renderer_options, disable_vulkan=True)
    scene_options = prism.SceneOptions.from_environment()
    if resolved:
        resolved.apply_to(scene_options)
    scene = renderer.create_scene(scene_options)

    environment = environment_override(case, source_dir)
    camera = None
    backdrop = "backdrop" in case
    if kind == "usd":
        load = dict(time=time, included_purposes=resolved.included_purposes,
                    binding_purposes=resolved.material_binding_purposes)
        if backdrop:
            load.update(domes=False, cameras=False)
        elif not products:
            camera = usd.load_camera(path, case["camera"], time=time)
            shutter = camera.shutter
            if time is not None and shutter is not None and shutter.open != shutter.close:
                # Motion blur: the camera's own shutter, read over the loader's.
                camera = usd.load_camera(path, case["camera"], time=time, shutter=(shutter.open, shutter.close))
                camera.shutter = shutter
                load["shutter"] = shutter
        if environment is not None:
            load["domes"] = False  # --env and --env-color replace the stage's domes
        loaded = usd.load(scene, path, **load)
        assert loaded.renderable_placements > 0
        assert loaded.volumes == (1 if case["name"] == "volume_usd" else 0)
    elif kind == "gltf":
        loaded = prism.gltf.load(scene, path)
        if case.get("camera"):
            camera = prism.gltf.camera(loaded, case["camera"], case["width"], case["height"])
    else:
        prism.obj.load(scene, path)
    if kind != "usd" and camera is None:
        camera = prism.Camera.look_at(case["eye"], case["target"], vertical_fov=case["fov"],
                                      aspect=case["width"] / case["height"])
    if backdrop:
        prism.backdrop.add_backdrop(scene, case["backdrop"], up_axis=usd.stage_up_axis(path),
                                    aspect_ratio=case["width"] / case["height"],
                                    shape=case.get("backdrop_shape", "cyclorama"), dome=environment is None,
                                    light_bounce=case.get("backdrop_light_bounce", "color"))
        camera = scene._handle("backdrop.camera", prism._prism.CameraId)
    if environment is not None:
        scene.add_environment(desc=environment)
    scene.commit()

    if not products:
        session = renderer.create_session(scene, session_options(case, resolved, camera, case["width"],
                                                                 case["height"]))
        result = session.render()
        assert session.device.kind == prism.DeviceKind.Cpu
        assert result.write(str(output), renderer._native) == []
        return []

    # Each product: its view (camera, resolution, data window, pixel aspect
    # ratio, conform policy) and the AOVs of its vars, written by write_product.
    written = []
    for product in resolved.products:
        options = session_options(case, resolved, usd.load_camera(path, product.camera, time=time), product.width,
                                  product.height)
        options.data_window = product.data_window
        options.pixel_aspect_ratio = product.pixel_aspect_ratio
        options.conform_policy = product.conform_policy
        aovs = []
        for var in product.vars:
            if var.aov is not None and var.aov not in aovs:
                aovs.append(var.aov)
        options.aovs = aovs
        session = renderer.create_session(scene, options)
        result = session.render()
        assert session.device.kind == prism.DeviceKind.Cpu
        assert usd.write_product(product, result, renderer) == []
        written.append(Path(product.output))
    return written


@pytest.mark.skipif(not CLI or not COMPARE, reason="needs PRISM_TEST_CLI and PRISM_TEST_COMPARE (CTest)")
@pytest.mark.parametrize("case", CASES, ids=[case["name"] for case in CASES])
def test_python_matches_cli(case, source_dir, output_dir, monkeypatch):
    path = str(Path(source_dir) / case["scene"])
    if not Path(path).exists():
        pytest.skip(f"{path} is not built (volumes need PRISM_ENABLE_OPENVDB)")
    if case.get("products"):
        # Each side writes the products into its own folder.
        cli_output = output_dir / f"parity_{case['name']}_cli"
        python_output = output_dir / f"parity_{case['name']}_python"
        for folder in (cli_output, python_output):
            folder.mkdir(parents=True, exist_ok=True)
            for old in folder.iterdir():
                old.unlink()
    else:
        cli_output = output_dir / f"parity_{case['name']}_cli.exr"
        python_output = output_dir / f"parity_{case['name']}_python.exr"
        for output in (cli_output, python_output):
            if output.exists():
                output.unlink()
    for key, value in case.get("env", {}).items():
        monkeypatch.setenv(key, value)
    completed = subprocess.run(cli_command(case, path, cli_output, source_dir), capture_output=True, text=True,
                               timeout=900)
    assert completed.returncode == 0, completed.stdout + completed.stderr
    written = render_python(case, path, python_output, source_dir)
    if case.get("products"):
        # The same files, and every part, layer and channel of each identical.
        assert written, "the stage has no products"
        assert sorted(p.name for p in cli_output.iterdir()) == sorted(p.name for p in written)
        pairs = [(cli_output / p.name, p, "--identical") for p in written]
    else:
        # The colour (the CLI writes RGB, RenderResult.write every AOV).
        pairs = [(cli_output, python_output, "--exact")]
    for cli_file, python_file, mode in pairs:
        compared = subprocess.run([COMPARE, str(cli_file), str(python_file), mode], capture_output=True,
                                  text=True, timeout=120)
        assert compared.returncode == 0, f"{cli_file.name}: " + compared.stdout + compared.stderr
