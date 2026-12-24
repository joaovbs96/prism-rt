"""prismrt.usd: files, pxr stages through UsdUtils.StageCache (unsaved edits
render), cameras, and the check that refuses a mismatched pxr. Skipped when
the build's USD Python bindings (pxr) are not importable."""

from __future__ import annotations

import os
import subprocess
import sys
import textwrap

import numpy as np
import pytest

# pxr first: the DLL load order of docs/python.md.
pxr = pytest.importorskip("pxr.Usd", reason="the build's USD Python bindings (pxr) are not importable")
from pxr import Gf, Sdf, Usd, UsdGeom, UsdUtils  # noqa: E402

import prismrt as prism  # noqa: E402

usd = pytest.importorskip("prismrt.usd")


def render(renderer, scene, camera, **kwargs):
    scene.commit()
    session = renderer.create_session(scene, device="cpu", allow_fallback=False, width=48, height=48,
                                      camera=camera, samples=4, adaptive_threshold=0.0, **kwargs)
    return np.asarray(session.render().aovs["color"]).copy()


def test_same_usd_build_in_process():
    assert tuple(Usd.GetVersion()) == tuple(usd._native.pxr_version())
    if sys.platform == "win32":
        loaded = usd._native.loaded_modules("usd_usd.dll")
        assert len(loaded) == 1, loaded
    usd.check_pxr()
    assert usd.default_dome_texture().endswith("StinsonBeach.hdr")


def test_load_file_and_cameras(renderer, source_dir):
    scene = renderer.create_scene()
    result = usd.load(scene, source_dir / "assets/scenes/CornellBox.usda")
    assert result.renderable_placements == 8 and result.materials >= 4
    assert list(result.cameras) == ["/World/Camera"] and "/World/Camera" in scene
    desc = usd.load_camera(source_dir / "assets/scenes/CornellBox.usda", "/World/Camera")
    assert desc.focal_length == pytest.approx(50)
    assert np.allclose(scene.camera("/World/Camera").camera_to_world[0][1], desc.camera_to_world[0][1])
    with pytest.raises(prism.NotFoundError):
        usd.load(scene, source_dir / "assets/scenes/missing.usda")
    with pytest.raises(prism.NotFoundError):
        usd.load_camera(source_dir / "assets/scenes/CornellBox.usda", "/World/Nothing")


MOVED_CAMERA = Gf.Matrix4d((-1, 0, 0, 0), (0, 1, 0, 0), (0, 0, -1, 0), (278, 400, -800, 1))


def _move_camera(stage):
    """An unsaved edit: the camera moves up; the file is unchanged."""
    camera = UsdGeom.Xformable(stage.GetPrimAtPath(Sdf.Path("/World/Camera")))
    camera.GetOrderedXformOps()[0].Set(MOVED_CAMERA)


def test_stage_cache_path(renderer, source_dir, monkeypatch):
    """A stage in UsdUtils.StageCache is loaded by its id (docs/python.md)."""
    path = str(source_dir / "assets/scenes/CornellBox.usda")
    from_file = renderer.create_scene()
    usd.load(from_file, path)
    reference = render(renderer, from_file, "/World/Camera")

    stage = Usd.Stage.Open(path)
    _move_camera(stage)
    cache = UsdUtils.StageCache.Get()
    stage_id = cache.Insert(stage)  # the cache owns the stage now (USD's Python bindings)
    try:
        def no_layers(*args, **kwargs):
            raise AssertionError("a cached stage must load through the StageCache")
        monkeypatch.setattr(usd._native, "load_layers", no_layers)
        cached = renderer.create_scene()
        assert "/World/Camera" in usd.load(cached, stage).cameras
        image = render(renderer, cached, "/World/Camera")
        assert not np.array_equal(image, reference)
        by_id = renderer.create_scene()
        usd.load_cached(by_id, stage_id)
        assert np.array_equal(render(renderer, by_id, "/World/Camera"), image)
        assert usd.load_camera(stage, "/World/Camera").camera_to_world[0][1][3][1] == pytest.approx(400)
        assert cache.Contains(stage_id) and stage  # prismrt leaves the caller's entry alone
    finally:
        cache.Erase(stage_id)
    with pytest.raises(prism.NotFoundError):
        usd.load_cached(renderer.create_scene(), stage_id)


def test_uncached_stage_renders_unsaved_edits(renderer, source_dir):
    """Any other stage: a second stage over its open layers; nothing is cached."""
    path = str(source_dir / "assets/scenes/CornellBox.usda")
    stage = Usd.Stage.Open(path)
    cache = UsdUtils.StageCache.Get()
    same = renderer.create_scene()
    usd.load(same, stage)
    unchanged = render(renderer, same, "/World/Camera")
    _move_camera(stage)
    edited = renderer.create_scene()
    usd.load(edited, stage)
    image = render(renderer, edited, "/World/Camera")
    assert not np.array_equal(image, unchanged)
    assert stage and not cache.Contains(stage)  # the caller's stage stays open and uncached
    assert stage.GetPrimAtPath(Sdf.Path("/World/Camera"))
    with pytest.raises(TypeError):
        usd.load(renderer.create_scene(), object())


def test_load_options_match_the_cpp_load_options(renderer, source_dir):
    """usd.load takes the C++ LoadOptions' cameras, cameraShutters and materialOverrides."""
    path = source_dir / "assets/scenes/CornellBox.usda"
    none = renderer.create_scene()
    assert usd.load(none, path, cameras=False).cameras == {} and "/World/Camera" not in none

    # Motion over the cameras' authored shutters (a numeric time), or the one instant.
    stage = Usd.Stage.CreateInMemory()
    UsdGeom.Xform.Define(stage, "/World")
    UsdGeom.Sphere.Define(stage, "/World/Ball")
    camera = UsdGeom.Camera.Define(stage, "/World/Camera")
    camera.CreateShutterOpenAttr(-0.5)
    camera.CreateShutterCloseAttr(0.5)
    xform = UsdGeom.Xformable(camera)
    translate = xform.AddTranslateOp()
    translate.Set(Gf.Vec3d(0, 0, 5), 0)
    translate.Set(Gf.Vec3d(1, 0, 5), 2)
    blurred = renderer.create_scene()
    usd.load(blurred, stage, time=1)
    assert len(blurred.camera("/World/Camera").camera_to_world) > 1
    instant = renderer.create_scene()
    usd.load(instant, stage, time=1, camera_shutters=False)
    assert len(instant.camera("/World/Camera").camera_to_world) == 1

    # A material that replaces the bound material of everything under a path.
    plain = renderer.create_scene()
    usd.load(plain, path)
    reference = render(renderer, plain, "/World/Camera")
    overridden = renderer.create_scene()
    overridden.add_material(diffuse=(0.0, 1.0, 0.0), name="green")
    usd.load(overridden, path, material_overrides={"/World/Geometry": "green"})
    assert not np.array_equal(render(renderer, overridden, "/World/Camera"), reference)
    # A path that holds no gprim changes nothing.
    elsewhere = renderer.create_scene()
    elsewhere.add_material(diffuse=(0.0, 1.0, 0.0), name="green")
    usd.load(elsewhere, path, material_overrides=[("/World/Nothing", "green")])
    assert np.array_equal(render(renderer, elsewhere, "/World/Camera"), reference)
    with pytest.raises(prism.NotFoundError):
        usd.load(renderer.create_scene(), path, material_overrides={"/World": "missing"})


def test_shadow_catchers(renderer, source_dir):
    """The shadow_catchers option marks what primvars:prism:shadowCatcher does."""
    path = str(source_dir / "tests/hydra/fixtures/shadow_catcher.usda")
    marked = renderer.create_scene()
    usd.load(marked, path)
    reference = render(renderer, marked, "/World/Camera")
    stage = Usd.Stage.Open(path)
    # The tiles keep the primvar: the option names prims, not instances of a point instancer.
    for prim in ("/World/Set", "/World/Set/Sign", "/World/Step"):
        assert stage.GetPrimAtPath(prim).RemoveProperty("primvars:prism:shadowCatcher")
    plain = renderer.create_scene()
    usd.load(plain, stage)
    assert not np.array_equal(render(renderer, plain, "/World/Camera"), reference)
    named = renderer.create_scene()
    usd.load(named, stage, shadow_catchers=["/World/Set/Floor", Sdf.Path("/World/Set/Pebble"), "/World/Step"])
    assert np.array_equal(render(renderer, named, "/World/Camera"), reference)
    with pytest.raises(prism.NotFoundError):
        usd.load(renderer.create_scene(), stage, shadow_catchers=["/World/Nothing"])


def test_mismatched_pxr_is_refused(monkeypatch):
    from prismrt import _build_config
    monkeypatch.setattr(_build_config, "USD_VERSION", (0, 0, 1))
    with pytest.raises(ImportError, match="same USD build"):
        usd.check_pxr()
    monkeypatch.undo()
    monkeypatch.setattr(_build_config, "USD_LIBRARY", os.path.join(os.path.dirname(__file__), "usd_usd.dll"))
    with pytest.raises(ImportError, match="same USD build"):
        usd.check_pxr()


def test_foreign_pxr_of_the_same_version_is_refused_in_fresh_process(tmp_path):
    """A pxr of prismrt.usd's USD version that loads no usd library of its own (as usd-core's
    single monolithic library does) is refused before prism_usd loads, instead of the two USD
    builds clashing in the process. A stub pxr package stands in for it."""
    stub = tmp_path / "pxr"
    stub.mkdir()
    (stub / "__init__.py").write_text("")
    version = tuple(Usd.GetVersion())
    (stub / "Usd.py").write_text(f"def GetVersion():\n    return {version!r}\n")
    env = dict(os.environ)
    env["PRISM_TEST_PACKAGE"] = os.path.dirname(os.path.dirname(prism.__file__))
    env["PRISM_TEST_STUB"] = str(tmp_path)
    script = textwrap.dedent("""
        import os, sys
        sys.path.insert(0, os.environ["PRISM_TEST_STUB"])
        sys.path.insert(1, os.environ["PRISM_TEST_PACKAGE"])
        from pxr import Usd
        import prismrt
        try:
            import prismrt.usd
        except ImportError as error:
            print("refused:", error)
        else:
            print("loaded")
        print("prism_usd loaded:", "prismrt._prism_usd" in sys.modules)
    """)
    completed = subprocess.run([sys.executable, "-c", script], capture_output=True, text=True, timeout=120,
                               env=env)
    assert completed.returncode == 0, completed.stdout + completed.stderr
    assert "refused:" in completed.stdout and "another USD build" in completed.stdout, completed.stdout
    assert "prism_usd loaded: False" in completed.stdout


def test_import_order_check_in_fresh_process():
    """pxr then prismrt.usd in a fresh process works; the module refuses a
    pxr whose version differs before prism_usd.dll loads."""
    env = dict(os.environ)
    env["PRISM_TEST_PACKAGE"] = os.path.dirname(os.path.dirname(prism.__file__))
    script = textwrap.dedent("""
        import os, sys
        sys.path.insert(0, os.environ["PRISM_TEST_PACKAGE"])
        if os.environ.get("PRISM_TEST_PXR"):
            sys.path.append(os.environ["PRISM_TEST_PXR"])
        from pxr import Usd
        import prismrt
        from prismrt import _build_config
        _build_config.USD_VERSION = (0, 0, 1)
        try:
            import prismrt.usd
        except ImportError as error:
            print("refused:", error)
        else:
            print("loaded")
        print("prism_usd loaded:", "prismrt._prism_usd" in sys.modules)
    """)
    completed = subprocess.run([sys.executable, "-c", script], capture_output=True, text=True, timeout=120,
                               env=env)
    assert completed.returncode == 0, completed.stdout + completed.stderr
    assert "refused:" in completed.stdout and "prism_usd loaded: False" in completed.stdout
