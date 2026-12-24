"""prismrt.usd.resolve_render_settings: a USD file's RenderSettings prim as
the command line applies it. Its fields, apply_to, the errors, and renders
through usd.load + resolve_render_settings + Session that match the
command line's bit for bit on the CPU (fixed seed, no adaptive sampling)."""

from __future__ import annotations

import os
import subprocess

import pytest

import prismrt as prism

usd = pytest.importorskip("prismrt.usd")

CLI = os.environ.get("PRISM_TEST_CLI")
COMPARE = os.environ.get("PRISM_TEST_COMPARE")

FIXTURES = "tests/hydra/fixtures"


def fixture(source_dir, name):
    return str(source_dir / FIXTURES / name)


def test_no_settings_prim(output_dir):
    path = output_dir / "render_settings_none.usda"
    path.write_text('#usda 1.0\ndef Camera "Camera"\n{\n}\n', encoding="utf-8")
    resolved = usd.resolve_render_settings(path)
    assert resolved.settings_prim == "" and resolved.products == [] and resolved.included_purposes == []
    assert resolved.samples is None and resolved.warnings == []
    options = prism.SessionOptions.built_in()
    width = options.width
    resolved.apply_to(options)
    assert options.width == width


def test_fields(source_dir):
    resolved = usd.resolve_render_settings(fixture(source_dir, "render_settings_binding.usda"))
    assert resolved.settings_prim == "/Render/Preview"
    assert resolved.view.camera == "/World/Camera"
    assert (resolved.view.width, resolved.view.height) == (32, 32)
    assert resolved.view.data_window is None
    assert resolved.samples == 4 and resolved.max_depth == 2
    assert resolved.material_binding_purposes == ["preview", ""]
    assert resolved.included_purposes == ["default", "render"]  # the schema's fallback
    # Unauthored: None.
    assert resolved.seed is None and resolved.device is None and resolved.backdrop is None

    other = usd.resolve_render_settings(fixture(source_dir, "render_settings_binding.usda"),
                                        settings_prim="/Render/AllPurpose")
    assert other.settings_prim == "/Render/AllPurpose" and other.samples == 6
    assert other.material_binding_purposes == [""]

    assert usd.resolve_render_settings(fixture(source_dir, "double_sided.usda")).honor_double_sided is True
    assert usd.resolve_render_settings(fixture(source_dir, "sss_fallback.usda")).sss_fallback is True
    hull = usd.resolve_render_settings(fixture(source_dir, "subdivision_level.usda"))
    assert hull.settings_prim == "/Render/Hull" and hull.subdivision_level == 0
    dome = usd.resolve_render_settings(fixture(source_dir, "dome_camera_visibility.usda"))
    assert dome.dome_camera_visibility is False and dome.samples == 16
    glass = usd.resolve_render_settings(fixture(source_dir, "transparent_background.usda"))
    assert glass.transparent_glass is True and glass.dome_camera_visibility is False
    assert [product.path for product in dome.products] == ["/Render/Products/Image"]
    assert dome.products[0].vars and dome.products[0].vars[0].aov == prism.Aov.Color
    caustic_path = fixture(source_dir, "caustic_mirror_settings.usda")
    assert usd.resolve_render_settings(caustic_path).settings_prim == ""  # no renderSettingsPrimPath
    caustic = usd.resolve_render_settings(caustic_path, settings_prim="/Render/Settings")
    assert caustic.caustic_pass == prism._prism.CausticPassMode.On
    space = usd.resolve_render_settings(fixture(source_dir, "color_rendering_space.usda"))
    assert space.rendering_color_space == "lin_rec709_scene"


def test_apply_to(source_dir):
    resolved = usd.resolve_render_settings(fixture(source_dir, "render_settings_binding.usda"))
    options = prism.SessionOptions.built_in()
    options.settings.roulette_depth = 17
    resolved.apply_to(options)
    assert (options.width, options.height) == (32, 32)
    assert options.settings.samples == 4 and options.settings.max_depth == 2
    assert options.settings.roulette_depth == 17  # not authored: kept

    settings = prism.RenderSettings.built_in()
    resolved.apply_to(settings)
    assert settings.samples == 4

    scene_options = prism.SceneOptions.built_in()
    scene_options.subdivision_level = 3
    usd.resolve_render_settings(fixture(source_dir, "subdivision_level.usda")).apply_to(scene_options)
    assert scene_options.subdivision_level == 0

    renderer_options = prism.RendererOptions()
    usd.resolve_render_settings(fixture(source_dir, "sss_fallback.usda")).apply_to(renderer_options)
    assert renderer_options.materials.sss_fallback is True
    usd.resolve_render_settings(fixture(source_dir, "color_rendering_space.usda")).apply_to(renderer_options)
    assert renderer_options.color.rendering_color_space == "lin_rec709_scene"


def test_errors_and_warnings(source_dir):
    unknown = fixture(source_dir, "unknown_setting.usda")
    resolved = usd.resolve_render_settings(unknown)
    assert any("unknown render setting" in warning for warning in resolved.warnings)
    with pytest.raises(prism.InvalidArgumentError):
        usd.resolve_render_settings(unknown, strict=True)
    with pytest.raises(prism.InvalidArgumentError):
        usd.resolve_render_settings(fixture(source_dir, "double_sided.usda"), settings_prim="/World")
    with pytest.raises(prism.NotFoundError):
        usd.resolve_render_settings(source_dir / "no_such_scene.usda")


def test_stage_source(source_dir):
    pxr = pytest.importorskip("pxr.Usd", reason="the build's USD Python bindings (pxr) are not importable")
    from pxr import Usd, UsdUtils
    stage = Usd.Stage.Open(fixture(source_dir, "render_settings_binding.usda"))
    # Unsaved edits count: a stage over the open layers.
    stage.GetPrimAtPath("/Render/Preview").GetAttribute("prism:sampling:samples").Set(9)
    assert usd.resolve_render_settings(stage).samples == 9
    with Usd.StageCacheContext(UsdUtils.StageCache.Get()):
        cached = Usd.Stage.Open(fixture(source_dir, "double_sided.usda"))
    try:
        assert usd.resolve_render_settings(cached).honor_double_sided is True
    finally:
        UsdUtils.StageCache.Get().Erase(cached)
    del pxr


def test_data_window_pixels():
    assert usd.data_window_pixels((0.0, 0.0, 1.0, 1.0), 8, 4) is None
    window = usd.data_window_pixels((0.25, 0.5, 0.75, 1.0), 8, 4)
    assert (window.x, window.y, window.width, window.height) == (2, 0, 4, 2)


# fixture, settings prim (None: the stage's), --spp for fixtures that author no
# sample count (None: the authored one renders).
PARITY = [
    ("double_sided.usda", None, 16),
    ("sss_fallback.usda", None, 16),
    ("subdivision_level.usda", None, 4),
    ("render_settings_binding.usda", "/Render/AllPurpose", None),
    ("dome_camera_visibility.usda", None, None),
    ("transparent_background.usda", None, None),
    ("color_rendering_space.usda", None, 8),
]


@pytest.mark.skipif(not CLI or not COMPARE, reason="needs PRISM_TEST_CLI and PRISM_TEST_COMPARE (CTest)")
@pytest.mark.parametrize("name,settings_prim,samples", PARITY)
def test_python_matches_cli(source_dir, output_dir, name, settings_prim, samples):
    path = fixture(source_dir, name)
    stem = os.path.splitext(name)[0]
    cli_output = output_dir / f"render_settings_{stem}_cli.exr"
    python_output = output_dir / f"render_settings_{stem}_python.exr"
    for output in (cli_output, python_output):
        if output.exists():
            output.unlink()
    # The command line: the file's render settings under the flags.
    command = [CLI, "--scene", path, "--adaptive-threshold", "0", "--device", "cpu", "--output", str(cli_output)]
    if settings_prim:
        command += ["--render-settings", settings_prim]
    if samples:
        command += ["--spp", str(samples)]
    completed = subprocess.run(command, capture_output=True, text=True, timeout=600)
    assert completed.returncode == 0, completed.stdout + completed.stderr

    # Python: the environment's options, the render settings over them, then
    # the same choices as the flags.
    resolved = usd.resolve_render_settings(path, settings_prim=settings_prim)
    assert resolved.settings_prim
    renderer_options = prism.RendererOptions.from_environment()
    resolved.apply_to(renderer_options)
    renderer = prism.Renderer(renderer_options, disable_vulkan=True)
    scene_options = prism.SceneOptions.from_environment()
    resolved.apply_to(scene_options)
    scene = renderer.create_scene(scene_options)
    loaded = usd.load(scene, path, included_purposes=resolved.included_purposes,
                      binding_purposes=resolved.material_binding_purposes)
    assert loaded.renderable_placements > 0
    scene.commit()
    session_options = prism.SessionOptions.from_environment()
    resolved.apply_to(session_options)
    session_options.device = prism.DevicePreference.Cpu
    session_options.allow_fallback = False
    session_options.camera_desc = usd.load_camera(path, resolved.view.camera)
    settings = session_options.settings
    settings.adaptive_threshold = 0.0
    if samples:
        settings.samples = samples
    session_options.settings = settings
    session = renderer.create_session(scene, session_options)
    result = session.render()
    assert session.device.kind == prism.DeviceKind.Cpu
    assert result.write(str(python_output), renderer._native) == []

    compared = subprocess.run([COMPARE, str(cli_output), str(python_output), "--exact"], capture_output=True,
                              text=True, timeout=120)
    assert compared.returncode == 0, compared.stdout + compared.stderr
