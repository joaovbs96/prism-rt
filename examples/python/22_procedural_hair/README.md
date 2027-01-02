# Procedural hair

Grows a patch of 2000 thin curves from NumPy arrays, on the CPU.

![A patch of thin straw-coloured blades on a grey ground](hair.jpg)

*Rendered on the CPU at 1920 × 1080 with 256 samples per pixel, not denoised.*

`Scene.add_curves` takes the control points of every strand and the vertex count of each, here Catmull-Rom curves pinned to their end points, with widths that taper from root to tip. The curves render as round tubes; an instance places them like a mesh.

```python
scene.add_curves(points, counts, basis="catmull_rom", wrap="pinned", widths=widths,
                 widths_interpolation="vertex", name="hair")
scene.add_instance("hair", materials=["straw"])
```

## Run

Set up Python as the [examples README](../README.md#set-up) describes. From the repository root:

```
python examples/python/22_procedural_hair/procedural_hair.py
```

| Option | Default | Meaning |
| --- | --- | --- |
| `--width`, `--height` | 640, 400 | Image size |
| `--spp` | 64 | Samples per pixel |
| `--strands` | 2000 | Number of curves |
| `--output` | `hair.png` | Output file |

It writes `hair.png`.

## Points to note

- The material is a plain diffuse one, so that the script stays short: the strands look like dry grass. For real hair, use MaterialX's `chiang_hair_bsdf` ([hair materials](../../../docs/curves.md#materials)).
- Widths are diameters. Curves without widths are `SceneOptions.default_curve_width` (1 scene unit) wide.
- The example renders on the CPU device. The GPU devices render curves too.

## See also

- [Curves and hair](../../../docs/curves.md)
- [02_scene_from_numpy](../02_scene_from_numpy/)
- [16_data_plots](../16_data_plots/)
