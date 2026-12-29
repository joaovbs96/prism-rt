# Volumes

Fills a room with fog from a NumPy density grid. Slats in front of a small spot light cut its light into beams, and a ball casts its shadow through the fog.

![Beams of warm light fall through patchy fog onto a red ball](volumes.jpg)

*Rendered on the CPU at 1920 × 1200 with 1024 samples per pixel and `--voxels 192`, not denoised.*

`Scene.add_volume` takes the density as an array of shape (z, y, x), and a matrix that places its voxels. An instance puts the volume in the scene, like a mesh.

```python
scene.add_volume(values=density, index_to_object=prism.scale(step) @ prism.translate(*low),
                 extinction=(0.5, 0.5, 0.5), albedo=(0.92, 0.94, 0.97), anisotropy=0.3, name="fog")
scene.add_instance("fog")
```

## Run

Set up Python as the [examples README](../README.md#set-up) describes. From the repository root:

```
python examples/python/23_volumes/volumes.py
```

| Option | Default | Meaning |
| --- | --- | --- |
| `--width`, `--height` | 480, 300 | Image size |
| `--spp` | 256 | Samples per pixel |
| `--voxels` | 96 | Voxels along the longest side of the fog |
| `--density` | 1 | Multiplies the density of the fog |
| `--device` | `cpu` | `cpu`, `vulkan`, `metal` or `auto` |
| `--output` | `volumes.png` | Output file |

It writes `volumes.png`.

## Points to note

- `extinction` is the light lost per scene unit where the density is 1. `albedo` is the part of it that is scattered; the rest is absorbed. `anisotropy` above 0 scatters more of the light forward.
- The density falls to 0 at the sides and the top of the grid. Otherwise the box of the grid shows.
- Fog needs more samples than surfaces. With a build that has the [denoiser](../../../docs/denoising.md), fewer are enough.
- A source build reads volume grids only with `PRISM_ENABLE_OPENVDB=ON`. The wheels do.

## See also

- [Volumes](../../../docs/volumes.md)
- [22_procedural_hair](../22_procedural_hair/)
- [02_scene_from_numpy](../02_scene_from_numpy/)
