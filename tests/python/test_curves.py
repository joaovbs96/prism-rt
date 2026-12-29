"""BasisCurves through prismrt (docs/python.md): add_curves renders, the
prototype field keeps the id classes of earlier releases, curves loaded from
USD and the same curves added by hand render bit-identically, and the example
scripts that need no USD run."""

from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

import numpy as np
import pytest

import prismrt as prism
from conftest import cpu_session

USD_CURVES = """#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Y"
    metersPerUnit = 1
)
def Xform "World"
{
    def Camera "Camera"
    {
        float focalLength = 35
        float horizontalAperture = 36
        float verticalAperture = 36
        float2 clippingRange = (0.1, 100)
        double3 xformOp:translate = (0, 0, 8)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
    def BasisCurves "Bezier"
    {
        uniform token type = "cubic"
        uniform token basis = "bezier"
        int[] curveVertexCounts = [4]
        point3f[] points = [(-2, 0, 0), (-1, 2, 0), (1, -2, 0), (2, 0, 0)]
        float[] widths = [0.2, 0.5] (interpolation = "varying")
    }
    def BasisCurves "Loop"
    {
        uniform token type = "cubic"
        uniform token basis = "bspline"
        uniform token wrap = "periodic"
        int[] curveVertexCounts = [4]
        point3f[] points = [(-1, 1, 0), (1, 1, 0), (1, 2, 0), (-1, 2, 0)]
        float[] widths = [0.15] (interpolation = "constant")
    }
}
"""


def test_prototype_ids():
    # The field takes and returns the id classes; equality and hashes are the
    # ids' own.
    desc = prism.InstanceDesc()
    assert isinstance(desc.prototype, prism.MeshId) and desc.prototype == prism.MeshId()
    desc.prototype = prism.SpheresId(3)
    assert isinstance(desc.prototype, prism.SpheresId) and desc.prototype == prism.SpheresId(3)
    assert hash(desc.prototype) == hash(prism.SpheresId(3))
    desc.prototype = prism.CurvesId(5)
    assert isinstance(desc.prototype, prism.CurvesId) and desc.prototype.value == 5
    assert prism.CurvesId(5) != prism.MeshId(5)
    with pytest.raises(TypeError):
        desc.prototype = 5


def test_default_curve_width_must_be_positive(renderer):
    for width in (0.0, -0.5, float("nan"), float("inf")):
        with pytest.raises(prism.InvalidArgumentError, match="defaultCurveWidth"):
            renderer.create_scene(default_curve_width=width)


def test_curve_acceleration(renderer):
    assert prism.SceneOptions(curve_acceleration="compact").curve_acceleration == prism.CurveAcceleration.Compact
    assert prism.SceneOptions(curve_acceleration="fast").curve_acceleration == prism.CurveAcceleration.Fast
    scene = renderer.create_scene(curve_acceleration=prism.CurveAcceleration.Compact)
    assert scene.options.curve_acceleration == prism.CurveAcceleration.Compact
    with pytest.raises(ValueError, match="curve_acceleration: unknown value"):
        prism.SceneOptions(curve_acceleration="exact")


def test_add_curves(renderer):
    scene = renderer.create_scene(default_dome=False, default_curve_width=0.4)
    points = np.array([[-1, 0, 0], [1, 0, 0]], np.float32)
    curves = scene.add_curves(points, np.array([2], np.int32), type="linear", name="line")
    assert isinstance(curves, prism.CurvesId) and scene["line"] == curves
    scene.add_material(diffuse=(0.8, 0.8, 0.8), name="white")
    scene.add_instance("line", materials=["white"], name="tube")
    scene.add_environment(color=(1, 1, 1), name="sky")
    scene.add_camera(camera_to_world=prism.translate(0, 0, 4), focal_length=20, near_clip=0.1, far_clip=100,
                     name="camera")
    scene.commit()
    image = np.asarray(cpu_session(renderer, scene).render().aovs["color"])
    centre, corner = image[12, 16, :3], image[0, 0, :3]
    assert centre.mean() < 0.95 * corner.mean(), "the tube is in front of the white environment"
    assert any("without widths" in d.message for d in scene.diagnostics())
    scene.update_curves("line", widths=np.array([0.1], np.float32), widths_interpolation="constant")
    scene.commit()
    scene.remove("tube")
    scene.remove(curves)
    with pytest.raises(prism.InvalidArgumentError):
        scene.add_curves(points, np.array([3], np.int32))


def test_curves_in_dictionaries(renderer):
    counts, widths = np.array([4, 3], np.int32), np.array([0.3, 0.2, 0.1, 0.05, 0.3, 0.2, 0.1], np.float32)
    description = {
        "options": {"default_dome": False, "default_curve_width": 0.4},
        "materials": {"white": {"diffuse": (0.8, 0.8, 0.8)}},
        "curves": {
            "strands": {"points": [[-1, -1, 0], [-0.5, 0, 0], [-1, 0.5, 0], [-0.5, 1, 0],
                                   [0, -1, 0], [0.3, 0, 0], [0, 1, 0]],
                        "counts": counts, "basis": "catmullRom", "wrap": "pinned",
                        "widths": widths, "widths_interpolation": "vertex",
                        "primvars": [("root_color", np.ones((2, 3), np.float32), "uniform")]},
            "loop": {"points": [[0.8, -0.8, 0], [1.4, -0.8, 0], [1.1, 0.8, 0]], "counts": [3], "indices": [2, 1, 0],
                     "type": "linear", "wrap": "periodic"},
        },
        "instances": {"hair": {"prototype": "strands", "materials": ["white"]},
                      "ring": {"prototype": "loop", "materials": ["white"], "transform": prism.scale(0.8)}},
        "environments": {"sky": {"color": (1, 1, 1)}},
        "cameras": {"camera": {"look_at": {"eye": (0, 0, 5), "target": (0, 0, 0), "vertical_fov": 40}}},
    }
    scene = prism.Scene.from_dict(renderer, description)
    scene.commit()
    image = np.asarray(cpu_session(renderer, scene).render().aovs["color"]).copy()
    assert image[..., 0].min() < 0.95 * image[0, 0, 0], "curves are in front of the white environment"
    assert np.array_equal(scene.params["strands.curve_vertex_counts"], counts)

    # Round trip: arrays as given, defaults left out, the same image.
    written = scene.to_dict()
    assert set(written["curves"]) == {"strands", "loop"}
    strands, loop = written["curves"]["strands"], written["curves"]["loop"]
    assert strands["curve_vertex_counts"] is counts and strands["widths"] is widths
    assert strands["basis"] == prism.CurveBasis.CatmullRom and strands["wrap"] == prism.CurveWrap.Pinned
    assert [primvar.name for primvar in strands["primvars"]] == ["root_color"] and "type" not in strands
    assert loop["type"] == prism.CurveType.Linear and loop["curve_indices"] == [2, 1, 0]
    assert "widths" not in loop and "basis" not in loop
    again = prism.Scene.from_dict(renderer, written)
    again.commit()
    assert np.array_equal(image, np.asarray(cpu_session(renderer, again).render().aovs["color"]))

    with pytest.raises(prism.InvalidArgumentError, match=r"scene\.curves\['bad'\]: "):
        prism.Scene.from_dict(renderer, {"curves": {"bad": {"points": [[0, 0, 0], [1, 0, 0]], "counts": [3]}}})


def test_absent_curve_arrays(renderer):
    # None is an absent array, as for meshes: points in order, the default width.
    scene = prism.Scene.from_dict(renderer, {
        "options": {"default_dome": False, "default_curve_width": 0.4},
        "curves": {"line": {"points": [[-1, 0, 0], [1, 0, 0]], "counts": [2], "indices": None, "type": "linear",
                            "normals": None, "widths": None, "widths_interpolation": "constant"}},
        "instances": {"tube": {"prototype": "line"}}})

    def default_width():
        scene.commit()
        return any("without widths" in d.message for d in scene.diagnostics())

    assert default_width()
    assert not {"curve_indices", "normals", "widths"} & set(scene.to_dict()["curves"]["line"])
    scene.update_curves("line", widths=[0.1])
    assert not default_width()
    scene.update_curves("line", widths=None)
    assert default_width()
    assert "widths" not in scene.to_dict()["curves"]["line"]


def test_loaded_curves_match_added_curves(renderer, output_dir):
    usd = pytest.importorskip("prismrt.usd")
    path = Path(output_dir) / "curves_sdk_parity.usda"
    path.write_text(USD_CURVES)

    loaded = renderer.create_scene(default_dome=False)
    usd.load(loaded, path)
    loaded.add_environment(color=(0.6, 0.7, 0.8), name="sky")

    added = renderer.create_scene(default_dome=False)
    added.add_camera(loaded.camera("/World/Camera"), name="/World/Camera")
    bezier = added.add_curves(np.array([[-2, 0, 0], [-1, 2, 0], [1, -2, 0], [2, 0, 0]], np.float32),
                              np.array([4], np.int32), widths=np.array([0.2, 0.5], np.float32),
                              widths_interpolation="varying")
    loop = added.add_curves(np.array([[-1, 1, 0], [1, 1, 0], [1, 2, 0], [-1, 2, 0]], np.float32),
                            np.array([4], np.int32), basis="bspline", wrap="periodic",
                            widths=np.array([0.15], np.float32), widths_interpolation="constant")
    added.add_instance(bezier)
    added.add_instance(loop)
    added.add_environment(color=(0.6, 0.7, 0.8), name="sky")
    loaded.commit()
    added.commit()

    images = [np.asarray(cpu_session(renderer, scene, camera="/World/Camera", width=48, height=48, samples=4,
                                     seed=3).render().aovs["color"]) for scene in (loaded, added)]
    assert np.array_equal(images[0], images[1])


# Two placements of curves whose counts do not match their points.
REJECTED_CURVES = """
def PointInstancer "Field"
{
    rel prototypes = </Field/Strand>
    int[] protoIndices = [0, 0]
    point3f[] positions = [(-1, 0, 0), (1, 0, 0)]
    def BasisCurves "Strand"
    {
        uniform token type = "linear"
        int[] curveVertexCounts = [3]
        point3f[] points = [(0, -1, 0), (0, 1, 0)]
    }
}
"""


def test_rejected_curves_are_skipped_at_every_placement(renderer, output_dir):
    usd = pytest.importorskip("prismrt.usd")
    images = []
    for name, text in (("curves_valid", USD_CURVES), ("curves_rejected", USD_CURVES + REJECTED_CURVES)):
        path = Path(output_dir) / f"{name}.usda"
        path.write_text(text)
        scene = renderer.create_scene()
        usd.load(scene, path)
        scene.commit()
        images.append(np.asarray(cpu_session(renderer, scene, camera="/World/Camera", width=48, height=48, samples=4,
                                             seed=3).render().aovs["color"]))
    assert np.array_equal(images[0], images[1])


# Example scripts that need no USD, run as they are (small renders where they
# take sizes).
EXAMPLES = [
    ("02_scene_from_numpy/scene_from_numpy.py", ["--width", "32", "--height", "18", "--spp", "1",
                                                 "--output", "numpy.png"]),
    ("04_parameter_sweep/parameter_sweep.py", ["--size", "24", "--spp", "1", "--output", "sweep.png"]),
    ("07_scene_from_dict/scene_from_dict.py", []),
    ("23_volumes/volumes.py", ["--width", "32", "--height", "20", "--spp", "1", "--voxels", "24"]),
    ("24_shadow_catcher/shadow_catcher.py", ["--width", "32", "--height", "20", "--spp", "1"]),
]


@pytest.mark.parametrize("script,arguments", EXAMPLES, ids=[e[0].split("/")[0] for e in EXAMPLES])
def test_examples_run_unchanged(script, arguments, renderer, source_dir, output_dir):
    if script.startswith("23_volumes") and not renderer.capabilities().volumes:
        pytest.skip("built without PRISM_ENABLE_OPENVDB")
    folder = Path(output_dir) / ("example_" + script.split("/")[0])
    folder.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, PYTHONPATH=os.pathsep.join(p for p in sys.path if p))
    completed = subprocess.run([sys.executable, str(source_dir / "examples" / "python" / script), *arguments],
                               cwd=folder, env=env, capture_output=True, text=True, timeout=600)
    assert completed.returncode == 0, completed.stdout + completed.stderr
