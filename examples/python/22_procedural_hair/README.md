# Procedural hair

Grows a patch of hair from NumPy arrays: `Scene.add_curves` takes the control points of every strand and the vertex count of each, here Catmull-Rom curves pinned to their end points, with widths that taper from root to tip. The curves render as round tubes; an instance places them like a mesh.

```python
scene.add_curves(points, counts, basis="catmull_rom", wrap="pinned", widths=widths,
                 widths_interpolation="vertex", name="hair")
scene.add_instance("hair", materials=["straw"])
```

Curves without widths are `SceneOptions.default_curve_width` (1 scene unit) wide. The example renders them on the CPU device; the GPU devices render curves too.

## Run

Set up Python as the [examples README](../README.md#set-up) describes. From the repository root:

```
python examples/python/22_procedural_hair/procedural_hair.py
```
