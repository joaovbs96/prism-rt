"""The Python package starts from the defaults every front end shares
(include/prism/defaults.h; the CLI and the Hydra delegate are checked by
prism_defaults_drift), with the PRISM_* variables applied as the other front
ends apply them; and the colour output: RGBA, display encoding."""

from __future__ import annotations

import os

import numpy as np
import pytest

import prismrt as prism
from conftest import USER_FOLDER, quad_scene


def test_default_cache_folder_is_the_tests_own(monkeypatch):
    # Renderer(env=False) below uses it, whatever PRISM_CACHE_DIR says.
    monkeypatch.delenv("PRISM_CACHE_DIR", raising=False)
    assert USER_FOLDER in prism.default_cache_directory().resolve().parents


def test_structs_match_the_shared_defaults():
    d = prism.defaults()
    settings = prism.RenderSettings()
    assert settings.samples == d["samples"]
    assert settings.adaptive_threshold == np.float32(d["adaptive_threshold"])
    assert settings.adaptive_min_samples == d["adaptive_min_samples"]
    assert settings.time_limit_seconds == d["time_limit_seconds"]
    assert settings.max_depth == d["max_depth"]
    assert settings.roulette_depth == d["roulette_depth"]
    assert settings.seed == d["seed"]
    assert settings.indirect_clamp == d["indirect_clamp"] == 0.0
    assert settings.direct_clamp == d["direct_clamp"] == 0.0
    assert settings.sample_clamp == d["sample_clamp"] == 0.0
    assert settings.exposure == d["exposure"]
    assert settings.texture_streaming == d["texture_streaming"]
    assert settings.gpu_texture_precision == d["gpu_texture_precision"]
    if not os.environ.get("PRISM_PIXEL_FILTER"):
        assert settings.pixel_filter == prism.RenderSettings(pixel_filter=d["pixel_filter"]).pixel_filter
    session = prism.SessionOptions()
    assert (session.width, session.height) == (d["width"], d["height"])
    scene = prism.SceneOptions()
    assert scene.default_dome is d["default_dome"] is True
    assert scene.subdivision_level == d["subdivision_level"]
    assert scene.displacement_level == d["displacement_level"]
    assert d["working_space"] == "lin_rec709"
    assert settings.nee.emissive_sphere_nee is d["emissive_sphere_nee"] is True
    assert settings.nee.separate_dome is d["separate_dome"] is True
    assert d["compile_mode"] == "auto"
    assert d["bvh_quality"] == "auto"
    assert prism.SceneOptions.built_in().bvh_quality.name.lower() == d["bvh_quality"]
    assert d["curve_acceleration"] == "balanced"
    assert prism.SceneOptions.built_in().curve_acceleration.name.lower() == d["curve_acceleration"]
    assert prism.RendererOptions().materials.compile_mode == prism.CompileMode.Auto
    # Media units: scene units by default; the metres per unit is the scene's (0).
    assert d["media_units"] == "scene"
    assert prism.RendererOptions().materials.media_units == d["media_units"]
    assert scene.meters_per_unit == 0.0
    assert d["df_table_sdk_filter"] is True
    # Denoising: the viewport's only; final renders stay raw.
    assert d["viewport_denoise"] is True and d["final_denoise"] is False
    assert session.denoise is None


def test_built_in_and_explicit_defaults():
    d = prism.defaults()
    built_in = prism.SceneOptions.built_in()
    assert built_in.subdivision_level == d["subdivision_level"]
    assert prism.SessionOptions.built_in().device == prism.DevicePreference.Auto
    assert prism.RenderSettings.built_in().gpu_texture_precision == d["gpu_texture_precision"]
    # A field set to its built-in default stays there, whatever the variables say.
    scene = prism.SceneOptions()
    scene.subdivision_level = d["subdivision_level"]
    assert scene.subdivision_level == d["subdivision_level"]


def test_environment_variables_apply_as_in_the_other_front_ends():
    # from_environment() is what Renderer(env=True) creates scenes and
    # sessions from; with no variable set it is the plain default.
    settings = prism.RenderSettings.from_environment()
    centers = os.environ.get("PRISM_PIXEL_CENTERS", "0") not in ("", "0")
    assert (settings.pixel_sampling == prism.PixelSampling.Center) == centers
    scene = prism.SceneOptions.from_environment()
    level = os.environ.get("PRISM_SUBDIVISION_LEVEL")
    assert scene.subdivision_level == (min(max(int(level), 0), 6) if level else prism.defaults()["subdivision_level"])
    device = os.environ.get("PRISM_DEVICE", "auto").lower()
    assert prism.SessionOptions.from_environment().device.name.lower() == device
    units = os.environ.get("PRISM_MEDIA_UNITS") or prism.defaults()["media_units"]
    assert prism.RendererOptions.from_environment().materials.media_units == units


def test_environment_defaults_match_the_option_structures():
    e = prism.environment_defaults()
    settings = prism.RenderSettings()
    assert settings.texture_streaming == e["texture_streaming"]
    assert settings.gpu_texture_budget_mib == e["gpu_texture_budget_mib"]
    assert settings.texture_size_limit == e["texture_size_limit"]
    assert settings.gpu_texture_precision == e["gpu_texture_precision"]
    assert prism.SceneOptions().subdivision_level == e["subdivision_level"]
    assert prism.SceneOptions().bvh_quality == e["bvh_quality"]
    assert prism.SceneOptions().curve_acceleration == e["curve_acceleration"]
    assert prism.SessionOptions().device == e["device"]
    progressive = prism.ProgressiveOptions()
    assert progressive.cpu_reserved_threads == e["cpu_reserved_threads"]
    assert progressive.cpu_worker_priority == e["cpu_worker_priority"]
    assert progressive.keep_pass_scratch == e["keep_pass_scratch"]
    assert prism.DenoiseSettings().memory_budget_mib == e["denoise_memory_budget_mib"]
    # The built-in structs ignore the environment.
    built_in = prism.RenderSettings.built_in()
    assert built_in.texture_streaming == prism.defaults()["texture_streaming"]


def test_media_units_option():
    # The keyword sets the renderer's option; other values are refused.
    renderer = prism.Renderer(env=False, log=False, disable_vulkan=True, media_units="auto")
    assert renderer.options.materials.media_units == "auto"
    with pytest.raises(prism.InvalidArgumentError):
        prism.Renderer(env=False, log=False, disable_vulkan=True, media_units="metres")
    scene = prism.SceneOptions()
    scene.meters_per_unit = 0.01
    assert scene.meters_per_unit == pytest.approx(0.01)


def test_renderer_sessions_take_the_environment(renderer, monkeypatch):
    scene = quad_scene(renderer)
    session = renderer.create_session(scene, camera="camera", width=8, height=8)
    assert session.options.settings.indirect_clamp == 0.0
    assert session.options.settings.sample_clamp == 0.0
    assert session.options.device == prism.SessionOptions.from_environment().device


def test_default_working_space_is_linear_rec709():
    renderer = prism.Renderer(env=False, log=False, disable_vulkan=True)
    color = renderer.color()
    assert "709" in color.working_space, color.working_space


def test_default_view_is_un_tone_mapped_with_the_built_in_config(tmp_path):
    """With the built-in config and no view the display view is Un-tone-mapped (the view of
    usdview); a view that is asked for wins; a config of the user's own keeps its default view."""
    plain = prism.Renderer(env=False, log=False, disable_vulkan=True).color()
    assert plain.view == "Un-tone-mapped"
    aces = prism.Renderer(env=False, log=False, disable_vulkan=True,
                          view="ACES 2.0 - SDR 100 nits (Rec.709)").color()
    assert aces.view == "ACES 2.0 - SDR 100 nits (Rec.709)"
    config = tmp_path / "own.ocio"
    config.write_text(
        "ocio_profile_version: 2\n\nname: own\nroles:\n  default: ACEScg\n  scene_linear: ACEScg\n  data: Raw\n\n"
        "displays:\n  Display:\n    - !<View> {name: Standard, colorspace: sRGB}\n"
        "    - !<View> {name: Un-tone-mapped, colorspace: Raw}\n\n"
        "colorspaces:\n  - !<ColorSpace>\n    name: ACEScg\n    encoding: scene-linear\n    isdata: false\n"
        "  - !<ColorSpace>\n    name: Linear Rec.709 (sRGB)\n    aliases: [lin_rec709]\n    encoding: scene-linear\n"
        "    isdata: false\n"
        "    from_scene_reference: !<MatrixTransform> {matrix: [1.70505, -0.62179, -0.08326, 0, -0.13026, 1.1408, "
        "-0.01055, 0, -0.024, -0.12897, 1.15297, 0, 0, 0, 0, 1]}\n"
        "  - !<ColorSpace>\n    name: sRGB\n    encoding: sdr-video\n    isdata: false\n"
        "    from_scene_reference: !<ExponentWithLinearTransform> {gamma: 2.4, offset: 0.055, direction: inverse}\n"
        "  - !<ColorSpace>\n    name: Raw\n    encoding: data\n    isdata: true\n")
    own = prism.Renderer(env=False, log=False, disable_vulkan=True, color_config=str(config)).color()
    assert own.view == "Standard"


def test_output_space_and_exposure_are_settings(renderer):
    """ColorOptions.output_space and RenderSettings.exposure exist in every front end:
    the output space resolves in Renderer.color(), an unknown one is an error."""
    assert prism.ColorOptions().output_space == "" and prism.RenderSettings().exposure == 0.0
    plain = prism.Renderer(env=False, log=False, disable_vulkan=True, working_space="lin_rec709")
    assert plain.color().output_space == plain.color().working_space
    wide = prism.Renderer(env=False, log=False, disable_vulkan=True, working_space="lin_rec709", output_space="acescg")
    assert wide.options.color.output_space == "acescg"
    assert wide.color().output_space and wide.color().output_space != wide.color().working_space
    wrong = prism.Renderer(env=False, log=False, disable_vulkan=True, output_space="no_such_space")
    with pytest.raises(prism.InvalidArgumentError):
        wrong.color()


def test_output_space_converts_written_exr(tmp_path):
    """Written EXR images are in ColorOptions.output_space, tagged with it, as the CLI's
    --output-space writes them; the colour is the working-space render times the matrix."""
    from conftest import cpu_session
    images = {}
    for space in ("", "acescg"):
        renderer = prism.Renderer(env=False, log=False, disable_vulkan=True, working_space="lin_rec709",
                                  output_space=space)
        scene = quad_scene(renderer)
        scene.commit()
        result = cpu_session(renderer, scene).render()
        path = tmp_path / f"{space or 'working'}.exr"
        assert prism.io.write(path, result, renderer) == []
        images[space] = path.read_bytes()
    assert images[""] != images["acescg"]
    assert b"lin_rec709_scene" in images[""] and b"lin_rec709_scene" not in images["acescg"]


def test_color_is_rgba_and_to_display(renderer):
    scene = quad_scene(renderer)
    result = prism.render(scene, "camera", width=16, height=8, device="cpu", samples=2, adaptive_threshold=0)
    color = np.asarray(result.aovs["color"])
    assert color.shape == (8, 16, 4)
    # The quad scene has an environment: every pixel is covered.
    assert np.all(color[..., 3] == 1.0)
    display = np.asarray(prism.io.to_display(result))
    assert display.shape == (8, 16, 4) and display.dtype == np.float32
    assert display[..., :3].min() >= 0.0 and display[..., :3].max() <= 1.0
    assert np.array_equal(display, np.asarray(result.to_display()))


def test_no_environment_gives_transparent_escapes(renderer):
    scene = renderer.create_scene(default_dome=False)
    points = np.array([[-1, -1, 0], [1, -1, 0], [1, 1, 0], [-1, 1, 0]], np.float32)
    scene.add_material(diffuse=(0.8, 0.1, 0.1), name="red")
    scene.add_mesh(points, indices=np.array([0, 1, 2, 3], np.int32), counts=np.array([4], np.int32), name="quad")
    scene.add_instance("quad", materials=["red"], name="quad_instance")
    scene.add_light("sphere", transform=prism.translate(0, 0, 3), intensity=10, name="key")
    scene.add_camera(camera_to_world=prism.translate(0, 0, 4), focal_length=20, near_clip=0.1, far_clip=100,
                     name="camera")
    result = prism.render(scene, "camera", width=32, height=16, device="cpu", samples=4, adaptive_threshold=0)
    alpha = np.asarray(result.aovs["color"])[..., 3]
    assert alpha.min() == 0.0 and alpha.max() == 1.0


def test_a_named_device_that_is_missing_raises(renderer):
    # The fixture's renderer has Vulkan disabled.
    scene = quad_scene(renderer)
    scene.commit()
    with pytest.raises(prism.UnsupportedError, match="the vulkan device was requested"):
        renderer.create_session(scene, device="vulkan", camera="camera")
    session = renderer.create_session(scene, device="vulkan", allow_fallback=True, camera="camera")
    assert session.device.kind == prism.DeviceKind.Cpu and "vulkan" in session.device_note


def test_prepare_device_reports_at_the_session(renderer):
    renderer.prepare_device("vulkan", samples=4)
    scene = quad_scene(renderer)
    scene.commit()
    with pytest.raises(prism.UnsupportedError, match="the vulkan device was requested"):
        renderer.create_session(scene, device="vulkan", camera="camera")
    renderer.prepare_device("vulkan")
    session = renderer.create_session(scene, device="vulkan", allow_fallback=True, camera="camera")
    assert session.device.kind == prism.DeviceKind.Cpu and "vulkan" in session.device_note
    renderer.prepare_device("cpu")
    with pytest.raises(TypeError):
        renderer.prepare_device("cpu", no_such_setting=1)
