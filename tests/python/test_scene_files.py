"""prismrt.gltf.load and prismrt.obj.load through OpenUSD's file format plugins, as the command
line loads the files, and through the built-in loaders (docs/gltf.md, docs/obj.md).

CTest runs it with PRISM_SCENE_LOADER=native without the plugins (prism_python_scene_files) and,
where they are installed, with PRISM_SCENE_LOADER=usd and them on PXR_PLUGINPATH_NAME
(prism_python_plugin_scene_files)."""

from __future__ import annotations

import os
import shutil
import subprocess
import sys

import pytest

import prismrt as prism
from prismrt._scene_files import _packaged_plugin

usd = pytest.importorskip("prismrt.usd")

# With PRISM_SCENE_LOADER=usd an error where OpenUSD has no plugin.
PLUGINS = all(usd._native.uses_scene_file_plugin(extension) for extension in (".gltf", ".glb", ".obj"))
with_plugins = pytest.mark.skipif(not PLUGINS, reason="OpenUSD has no glTF and OBJ plugins here")


def load(renderer, path, **options):
    scene = renderer.create_scene()
    module = prism.obj if path.suffix == ".obj" else prism.gltf
    return scene, module.load(scene, path, **options)


def run_python(code, *args, loader="", plugins=True):
    env = dict(os.environ, PYTHONPATH=os.pathsep.join(path for path in sys.path if path))
    env.pop("PRISM_SCENE_LOADER", None)
    if loader:
        env["PRISM_SCENE_LOADER"] = loader
    if not plugins:
        env.pop("PXR_PLUGINPATH_NAME", None)
    return subprocess.run([sys.executable, "-c", code, *map(str, args)], env=env, check=True, timeout=300,
                          stdout=subprocess.PIPE, encoding="utf-8", errors="replace").stdout


LOAD = ("import sys, prismrt as prism\n"
        "scene = prism.Renderer(disable_vulkan=True).create_scene(default_dome=False)\n"  # else USD's texture
        "for path in sys.argv[1:]: (prism.obj if path.endswith('.obj') else prism.gltf).load(scene, path)\n")
NOTE = "opened with OpenUSD's plugin"
BUILT_IN = "opened with the built-in loader"


@pytest.mark.parametrize("loader, plugins", [("native", True), ("", False)])
def test_built_in_loaders_need_no_usd(source_dir, loader, plugins):
    """The built-in loaders, asked for or used for want of a plugin, load no USD."""
    if not loader and (_packaged_plugin("gltf") or _packaged_plugin("obj")):
        pytest.skip("this USD has glTF and OBJ plugins")
    files = [source_dir / "tests" / name for name in ("gltf/textured.gltf", "obj/pbr.obj")]
    out = run_python(LOAD + "assert 'prismrt.usd' not in sys.modules\n", *files, loader=loader, plugins=plugins)
    assert NOTE not in out and out.count(BUILT_IN) == len(files)


def test_default_is_the_command_lines(source_dir, tmp_path):
    """Without PRISM_SCENE_LOADER both load a file through the plugin where there is one."""
    env = {name: value for name, value in os.environ.items() if name != "PRISM_SCENE_LOADER"}
    for name in ("gltf/textured.gltf", "obj/pbr.obj"):
        path = source_dir / "tests" / name
        cli = subprocess.run([os.environ["PRISM_TEST_CLI"], "--scene", str(path), "--camera-position", "0,0,5",
                              "--camera-target", "0,0,0", "--width", "16", "--height", "16", "--spp", "1",
                              "--device", "cpu", "--no-progress", "--output", str(tmp_path / "default.png")],
                             env=env, check=True, timeout=300, stdout=subprocess.PIPE, encoding="utf-8",
                             errors="replace").stdout
        expected = (1, 0) if PLUGINS else (0, 1)
        for out in (cli, run_python(LOAD, path)):
            assert (out.count(NOTE), out.count(BUILT_IN)) == expected, name


def test_scene_loader_variable(renderer, source_dir, monkeypatch):
    path = source_dir / "tests" / "gltf" / "textured.gltf"
    monkeypatch.setenv("PRISM_SCENE_LOADER", "other")
    with pytest.raises(prism.InvalidArgumentError, match="PRISM_SCENE_LOADER must be native or usd"):
        load(renderer, path)
    monkeypatch.setenv("PRISM_SCENE_LOADER", "native")
    load(renderer, path)
    monkeypatch.setenv("PRISM_SCENE_LOADER", "usd")
    try:
        load(renderer, path)
    except prism.InvalidArgumentError as error:
        assert not PLUGINS and "OpenUSD has no file format plugin for .gltf" in str(error)


def test_errors(renderer, source_dir, tmp_path):
    """The same through both; a failed load adds no geometry."""
    for name in ("broken.gltf", "broken.glb", "broken.obj"):
        (tmp_path / name).write_text("{ broken\nf broken\n", encoding="ascii")
    scene = renderer.create_scene()
    for path, kind, error, message in (
            (tmp_path / "missing.gltf", prism.gltf, prism.NotFoundError, "glTF file not found: "),
            (tmp_path / "missing.obj", prism.obj, prism.NotFoundError, "OBJ file not found: "),
            (tmp_path / "broken.gltf", prism.gltf, prism.InvalidArgumentError, "Failed to parse glTF file: "),
            (tmp_path / "broken.glb", prism.gltf, prism.InvalidArgumentError, "Failed to parse glTF file: "),
            (tmp_path / "broken.obj", prism.obj, prism.InvalidArgumentError, "no renderable geometry")):
        with pytest.raises(error, match=message):
            kind.load(scene, path)
    with pytest.raises(prism.InvalidArgumentError, match="available variants: 'green_variant', 'blue_variant'"):
        prism.gltf.load(scene, source_dir / "tests" / "gltf" / "variants.gltf", variant="nope")
    assert prism.scene_bounds(scene) is None


@with_plugins
def test_result(renderer, source_dir, monkeypatch):
    """The result lists what the built-in loader's does."""
    # The USD loader leaves out triangles without area: one half of each quad at the poles of pbr.obj's spheres.
    for name, flat in (("gltf/features.gltf", 0), ("gltf/loader_scene_options.gltf", 0),
                       ("gltf/metal_rough_spheres.gltf", 0), ("gltf/loader_floor.gltf", 0), ("obj/pbr.obj", 256)):
        results = []
        for loader, left_out in (("native", 0), ("usd", flat)):
            monkeypatch.setenv("PRISM_SCENE_LOADER", loader)
            scene, result = load(renderer, source_dir / "tests" / name, name="model")
            assert scene["model"].value == result.mesh.value and result.mesh.value == result.meshes[0].value
            assert scene["model.instance"].value == result.instance.value == result.instances[0].value
            cameras = [(c.name, c.index) for c in getattr(result, "cameras", [])]
            results.append((len(result.meshes), len(result.instances), result.triangles + left_out, result.failed_materials,
                            len(getattr(result, "lights", [])), sorted(cameras, key=lambda c: c[1])))
        assert results[0] == results[1], name


@with_plugins
def test_merged_mesh(renderer, source_dir):
    """The mesh of the nodes placed once takes one material, or moves, as a whole."""
    scene, result = load(renderer, source_dir / "tests" / "gltf" / "metal_rough_spheres.gltf")
    assert len(result.meshes) == 1 and result.materials > 1
    low, high = prism.scene_bounds(scene)
    scene.add_material(diffuse=(0.8, 0.8, 0.8), name="white")
    scene.set_materials(result.instance, ["white"])
    scene.set_transform(result.instance, prism.translate(1, 0, 0))
    moved = prism.scene_bounds(scene)
    assert moved[0] == pytest.approx((low[0] + 1, low[1], low[2]), abs=1e-5)
    assert moved[1] == pytest.approx((high[0] + 1, high[1], high[2]), abs=1e-5)
    assert scene.commit().meshes == 1


@with_plugins
def test_displaced_obj(renderer, source_dir, tmp_path):
    """A displaced OBJ mesh stays one of its own, which the commit refines."""
    shutil.copy(source_dir / "tests" / "obj" / "height.png", tmp_path)
    (tmp_path / "two.mtl").write_text("newmtl flat\nillum 1\nnewmtl ridged\nillum 1\ndisp -mm 0 0.3 height.png\n")
    path = tmp_path / "two.obj"
    path.write_text("mtllib two.mtl\nv 0 0 0\nv 1 0 0\nv 1 1 0\nv 2 0 0\nv 3 0 0\nv 3 1 0\n"
                    "vt 0 0\nvt 1 0\nvt 1 1\nvn 0 0 1\no flat\nusemtl flat\nf 1/1/1 2/2/1 3/3/1\n"
                    "o ridged\nusemtl ridged\nf 4/1/1 5/2/1 6/3/1\n")
    scene, result = load(renderer, path)
    assert len(result.meshes) == len(result.instances) == 2
    assert scene.commit().triangles > result.triangles


@with_plugins
def test_strict(renderer, source_dir):
    scene = renderer.create_scene(strict=True)
    with pytest.raises(prism.InvalidArgumentError, match="strict mode: .* in the file"):
        prism.gltf.load(scene, source_dir / "tests" / "gltf" / "loader_malformed_accessor.gltf")


@with_plugins
def test_skipped_files(renderer, source_dir, tmp_path, monkeypatch, caplog):
    """The plugin's warning about a texture that it doesn't open, and a hint: in Python's log."""
    shutil.copy(source_dir / "tests" / "obj" / "height.png", tmp_path)
    (tmp_path / "scene").mkdir()
    path = tmp_path / "scene" / "scene.obj"
    path.with_suffix(".mtl").write_text("newmtl m\nillum 1\nmap_Kd ../height.png\n")
    path.write_text("mtllib scene.mtl\nv 0 0 0\nv 1 0 0\nv 1 1 0\nvt 0 0\nvt 1 0\nvt 1 1\n"
                    "usemtl m\nf 1/1 2/2 3/3\n")
    for loader, warnings in (("usd", 1), ("native", 0)):
        monkeypatch.setenv("PRISM_SCENE_LOADER", loader)
        caplog.clear()
        load(renderer, path)
        texts = [record.getMessage() for record in caplog.records if record.name.startswith("prismrt")]
        for expected in ('"../height.png"', "PRISM_SCENE_LOADER=native opens it"):
            assert sum(expected in text for text in texts) == warnings, caplog.text
