"""The built-in material preview (docs/material_preview.md):
prismrt.preview_material matches PrismRT --material bit for bit (CPU, fixed
seed and sample count, no adaptive sampling), and the documents, names and
errors of prismrt.usd.load_material_preview."""

from __future__ import annotations

import os
import subprocess

import numpy as np
import pytest

import prismrt as prism

CLI = os.environ.get("PRISM_TEST_CLI")
COMPARE = os.environ.get("PRISM_TEST_COMPARE")
MARBLE = "assets/materials/standard_surface_marble_solid.mtlx"
MTL = "tests/obj/textured.mtl"
TWO = "tests/hydra/fixtures/material_preview/two_materials.mtlx"
SLX = "tests/hydra/fixtures/material_preview/checker.mxsl"


@pytest.fixture(scope="module")
def usd():
    return pytest.importorskip("prismrt.usd")


@pytest.mark.skipif(not CLI or not COMPARE, reason="needs PRISM_TEST_CLI and PRISM_TEST_COMPARE (CTest)")
def test_preview_matches_cli(usd, source_dir, output_dir):
    width, height, samples, seed = 128, 128, 8, 5
    cli_output = output_dir / "preview_marble_cli.exr"
    python_output = output_dir / "preview_marble_python.exr"
    for path in (cli_output, python_output):
        if path.exists():
            path.unlink()
    command = [CLI, "--material", str(source_dir / MARBLE), "--width", str(width), "--height", str(height),
               "--spp", str(samples), "--adaptive-threshold", "0", "--seed", str(seed), "--device", "cpu",
               "--output", str(cli_output)]
    completed = subprocess.run(command, capture_output=True, text=True, timeout=600)
    assert completed.returncode == 0, completed.stdout + completed.stderr
    assert "Material: Marble_3D of " in completed.stdout

    renderer = prism.Renderer(disable_vulkan=True)
    result = prism.preview_material(source_dir / MARBLE, width=width, height=height, samples=samples, seed=seed,
                                    adaptive_threshold=0.0, device="cpu", allow_fallback=False, renderer=renderer)
    assert result.write(str(python_output), renderer._native) == []
    compared = subprocess.run([COMPARE, str(cli_output), str(python_output), "--exact"], capture_output=True,
                              text=True, timeout=120)
    assert compared.returncode == 0, compared.stdout + compared.stderr
    pixels = np.asarray(result.aovs["color"])
    assert pixels.shape == (height, width, 4) and np.isfinite(pixels).all() and pixels.max() > 0


@pytest.mark.skipif(not CLI or not COMPARE, reason="needs PRISM_TEST_CLI and PRISM_TEST_COMPARE (CTest)")
def test_mtl_preview_matches_cli(usd, source_dir, output_dir):
    cli_output = output_dir / "preview_mtl_cli.exr"
    python_output = output_dir / "preview_mtl_python.exr"
    for path in (cli_output, python_output):
        path.unlink(missing_ok=True)
    command = [CLI, "--material", str(source_dir / MTL), "--material-name", "checker", "--width", "64", "--height", "64",
               "--spp", "8", "--adaptive-threshold", "0", "--seed", "5", "--device", "cpu", "--output", str(cli_output)]
    completed = subprocess.run(command, capture_output=True, text=True, timeout=600)
    assert completed.returncode == 0, completed.stdout + completed.stderr
    renderer = prism.Renderer(disable_vulkan=True)

    def render(material):
        return prism.preview_material(material, material_name="checker", width=64, height=64, samples=8, seed=5,
                                      adaptive_threshold=0.0, device="cpu", allow_fallback=False, renderer=renderer)

    result = render(source_dir / MTL)
    assert result.write(str(python_output), renderer._native) == []
    compared = subprocess.run([COMPARE, str(cli_output), str(python_output), "--exact"], capture_output=True,
                              text=True, timeout=120)
    assert compared.returncode == 0, compared.stdout + compared.stderr
    # The map is drawn: without it the image differs.
    plain = output_dir / "preview_plain.mtl"
    plain.write_text("newmtl checker\nKd 1 1 1\nKs 0.5 0.5 0.5\nNs 200\n", encoding="utf-8")
    difference = np.asarray(result.aovs["color"]) - np.asarray(render(plain).aovs["color"])
    assert np.abs(difference).max() > 0.1


def test_mtl_documents_and_errors(usd, renderer, source_dir, tmp_path):
    exported = tmp_path / "exported.mtlx"
    first = usd.load_material_preview(renderer.create_scene(), source_dir / MTL, export_mtlx=exported)
    names = ["checker", "cutout", "bumped", "normal"]
    assert first.material_name == "checker" and first.document_materials == names
    text = exported.read_text(encoding="utf-8")
    assert "open_pbr_surface" in text and "checker.png" in text
    # The exported material has the MTL's name, made valid and unique (the
    # document has a node called obj_shader).
    odd = tmp_path / "odd.mtl"
    for name, expected in (("red.paint-01", "red_paint_01"), ("2sided", "_2sided"), ("obj_shader", "obj_shader2")):
        odd.write_text(f"newmtl {name}\nKd 1 0 0\n", encoding="utf-8")
        preview = usd.load_material_preview(renderer.create_scene(), odd, export_mtlx=exported)
        assert preview.material_name == name
        scene = renderer.create_scene()
        assert usd.load_material_preview(scene, exported).document_materials == [expected]
        scene.commit()
    assert usd.load_material_preview(renderer.create_scene(), str(source_dir / MTL),
                                     material_name="normal").material_name == "normal"

    with pytest.raises(prism.NotFoundError, match="MTL file '.*' does not exist"):
        usd.load_material_preview(renderer.create_scene(), tmp_path / "missing.mtl")
    with pytest.raises(prism.NotFoundError, match=r"has no material 'green' \(its materials: checker, cutout, "):
        usd.load_material_preview(renderer.create_scene(), source_dir / MTL, material_name="green")
    empty = tmp_path / "empty.MTL"
    empty.write_text("# nothing\n", encoding="utf-8")
    with pytest.raises(prism.InvalidArgumentError, match="has no material"):
        usd.load_material_preview(renderer.create_scene(), empty)
    copy = tmp_path / "copy.mtl"
    copy.write_text("newmtl a\nKd 1 0 0\n", encoding="utf-8")
    with pytest.raises(prism.InvalidArgumentError, match="would replace"):
        usd.load_material_preview(renderer.create_scene(), copy, export_mtlx=copy)
    assert copy.read_text(encoding="utf-8").startswith("newmtl a")
    with pytest.raises(prism.InvalidArgumentError, match="cannot write"):
        usd.load_material_preview(renderer.create_scene(), copy, export_mtlx=tmp_path)
    with pytest.raises(prism.InvalidArgumentError, match="only the material of a .mtl or .mxsl file"):
        usd.load_material_preview(renderer.create_scene(), source_dir / TWO, export_mtlx=exported)


def test_mtl_material(renderer, source_dir):
    material = prism.obj.load_material(renderer.create_scene(), source_dir / MTL, name="bumped")
    assert material.name == "bumped" and material.names == ["checker", "cutout", "bumped", "normal"]
    assert material.desc.path.endswith(".mtlx")


def test_preview_scene_is_shipped(usd):
    scene_file = usd.material_preview_scene()
    assert os.path.isfile(scene_file)
    assert os.path.basename(scene_file) == "material_preview.usda"
    folder = os.path.join(os.path.dirname(scene_file), "shaderball")
    for name in ("LICENCE", "ATTRIBUTION.md", "material_surface_geo/subdiv.usda", "maps/ground.ACEScg.exr"):
        assert os.path.isfile(os.path.join(folder, name)), name


def test_documents_and_names(usd, renderer, source_dir):
    # A path, the asset's camera and the stage's lights.
    scene = renderer.create_scene()
    preview = usd.load_material_preview(scene, source_dir / MARBLE)
    assert preview.material_name == "Marble_3D" and preview.document_materials == ["Marble_3D"]
    assert preview.lights > 0 and preview.renderable_placements > 0
    assert scene["preview_material"].value == preview.material.value
    assert scene["preview_camera"].value == preview.camera.value

    # Several materials: the first unless one is named.
    scene = renderer.create_scene()
    first = usd.load_material_preview(scene, source_dir / TWO)
    assert first.material_name == "red" and first.document_materials == ["red", "blue"]
    scene = renderer.create_scene()
    assert usd.load_material_preview(scene, source_dir / TWO, material_name="blue").material_name == "blue"

    # XML text.
    text = (source_dir / TWO).read_text(encoding="utf-8")
    scene = renderer.create_scene()
    assert usd.load_material_preview(scene, text, material_name="blue").material_name == "blue"


def test_materialx_document(usd, renderer, source_dir):
    mx = pytest.importorskip("MaterialX")
    document = mx.createDocument()
    mx.readFromXmlFile(document, str(source_dir / TWO))
    scene = renderer.create_scene()
    preview = usd.load_material_preview(scene, document, material_name="blue")
    assert preview.material_name == "blue"


TEXTURED = """<?xml version="1.0"?>
<materialx version="1.39"{prefix}>
  <image name="image" type="color3">
    <input name="file" type="filename" value="{file}" colorspace="srgb_texture" />
  </image>
  <open_pbr_surface name="shader" type="surfaceshader">
    <input name="base_color" type="color3" nodename="image" />
  </open_pbr_surface>
  <surfacematerial name="mat" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="shader" />
  </surfacematerial>
</materialx>
"""


def test_texture_paths(usd, source_dir, tmp_path):
    texture = (source_dir / "tests/obj/checker.png").read_bytes()
    (tmp_path / "docs").mkdir()
    (tmp_path / "maps").mkdir()
    for file in ("docs/beside.png", "maps/map.png"):
        (tmp_path / file).write_bytes(texture)
    renderer = prism.Renderer(disable_vulkan=True)

    def render(material, **kwargs):
        result = prism.preview_material(material, width=32, height=32, samples=2, seed=3, adaptive_threshold=0.0,
                                        device="cpu", allow_fallback=False, renderer=renderer, **kwargs)
        return np.asarray(result.aovs["color"])

    def document(file, prefix=""):
        path = tmp_path / "docs" / "look.mtlx"
        path.write_text(TEXTURED.format(file=file, prefix=prefix), encoding="utf-8")
        return path

    beside = render(document("beside.png"))
    assert np.array_equal(beside, render(document("../maps/map.png")))
    assert np.array_equal(beside, render(document((tmp_path / "maps/map.png").as_posix())))
    assert np.array_equal(beside, render(document("map.png", ' fileprefix="../maps/"')))
    # XML text: relative to search_path.
    text = TEXTURED.format(file="../maps/map.png", prefix="")
    assert np.array_equal(beside, render(text, search_path=tmp_path / "docs"))
    # Missing: the image's default, not the error material.
    missing = render(document("../maps/gone.png"))
    assert np.array_equal(missing, render(document("")))
    scene = renderer.create_scene(strict=True)
    usd.load_material_preview(scene, document("../maps/gone.png"))
    with pytest.raises(prism.Error) as error:
        scene.commit()
    assert str(tmp_path / "maps" / "gone.png") in str(error.value)


def test_errors(usd, renderer, source_dir, tmp_path):
    with pytest.raises(prism.NotFoundError, match="does not exist"):
        usd.load_material_preview(renderer.create_scene(), source_dir / "missing.mtlx")
    with pytest.raises(prism.NotFoundError, match=r"has no material 'green' \(its materials: red, blue\)"):
        usd.load_material_preview(renderer.create_scene(), source_dir / TWO, material_name="green")
    empty = tmp_path / "empty.mtlx"
    empty.write_text('<?xml version="1.0"?>\n<materialx version="1.39" />\n', encoding="utf-8")
    with pytest.raises(prism.InvalidArgumentError, match="has no material"):
        usd.load_material_preview(renderer.create_scene(), empty)
    with pytest.raises(prism.InvalidArgumentError, match="cannot read"):
        usd.load_material_preview(renderer.create_scene(), "<materialx version=")
    with pytest.raises(TypeError):
        usd.load_material_preview(renderer.create_scene(), 42)


slx_built = pytest.mark.skipif(not prism.slx.available(), reason="this build has no ShadingLanguageX support (mxslc)")


@slx_built
@pytest.mark.skipif(not CLI or not COMPARE, reason="needs PRISM_TEST_CLI and PRISM_TEST_COMPARE (CTest)")
def test_slx_preview_matches_cli(usd, source_dir, output_dir):
    cli_output = output_dir / "preview_slx_cli.exr"
    python_output = output_dir / "preview_slx_python.exr"
    cli_document = output_dir / "preview_slx_cli.mtlx"
    for path in (cli_output, python_output, cli_document):
        path.unlink(missing_ok=True)
    command = [CLI, "--material", str(source_dir / SLX), "--material-name", "checker", "--export-mtlx", str(cli_document),
               "--width", "64", "--height", "64", "--spp", "8", "--adaptive-threshold", "0", "--seed", "5",
               "--device", "cpu", "--output", str(cli_output)]
    completed = subprocess.run(command, capture_output=True, text=True, timeout=600)
    assert completed.returncode == 0, completed.stdout + completed.stderr
    renderer = prism.Renderer(disable_vulkan=True)
    result = prism.preview_material(source_dir / SLX, material_name="checker", width=64, height=64, samples=8, seed=5,
                                    adaptive_threshold=0.0, device="cpu", allow_fallback=False, renderer=renderer)
    assert result.write(str(python_output), renderer._native) == []
    compared = subprocess.run([COMPARE, str(cli_output), str(python_output), "--exact"], capture_output=True,
                              text=True, timeout=120)
    assert compared.returncode == 0, compared.stdout + compared.stderr
    # The same compiler: Python's document is the command line's, byte for byte.
    assert prism.slx.compile(source_dir / SLX, name="checker", renderer=renderer) == cli_document.read_text(encoding="utf-8")


@slx_built
def test_slx_documents_and_errors(usd, renderer, source_dir, tmp_path):
    scene = renderer.create_scene()
    preview = usd.load_material_preview(scene, source_dir / SLX)
    assert preview.material_name == "checker" and preview.document_materials == ["checker", "plain"]
    other = usd.load_material_preview(renderer.create_scene(), source_dir / SLX, material_name="plain")
    assert other.material_name == "plain"
    source = "surfaceshader s = standard_surface(); material m = surfacematerial(s);\n"
    assert prism.slx.load_material(scene, source).names == ["m"]
    with pytest.raises(prism.NotFoundError, match="has no material 'green' \\(its materials: checker, plain\\)"):
        usd.load_material_preview(renderer.create_scene(), source_dir / SLX, material_name="green")
    with pytest.raises(prism.NotFoundError, match="does not exist"):
        usd.load_material_preview(renderer.create_scene(), tmp_path / "missing.mxsl")
    broken = tmp_path / "broken.mxsl"
    broken.write_text("surfaceshader s = standard_surface(nonsense = 1);\n", encoding="utf-8")
    with pytest.raises(prism.InvalidArgumentError):
        usd.load_material_preview(renderer.create_scene(), broken)
    none = tmp_path / "none.mxsl"
    none.write_text("float f = 1;\n", encoding="utf-8")
    with pytest.raises(prism.InvalidArgumentError, match="defines no material"):
        usd.load_material_preview(renderer.create_scene(), none)
    included = tmp_path / "included.mxsl"
    included.write_text('#include "absent.mxsl"\n', encoding="utf-8")
    with pytest.raises(prism.NotFoundError):
        usd.load_material_preview(renderer.create_scene(), included)


def test_slx_without_mxslc(renderer):
    if prism.slx.available():
        pytest.skip("this build has mxslc")
    with pytest.raises(prism.UnsupportedError, match="no ShadingLanguageX support"):
        prism.slx.load_material(renderer.create_scene(), "surfaceshader s = standard_surface();")
