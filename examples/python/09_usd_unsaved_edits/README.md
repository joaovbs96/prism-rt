# Render unsaved USD edits

Changes a USD stage in memory and renders it without writing a file.

![The file on disk](usd_before.jpg) ![After the edits in memory](usd_after.jpg)

*Left: the file on disk. Right: after the edits in memory. Rendered on the CPU at 1600 × 1600, not denoised.*

## Run

Set up Python as the [examples README](../README.md#set-up) describes. From the repository root:

```
python examples/python/09_usd_unsaved_edits/usd_unsaved_edits.py assets/scenes/CornellBox.usda --camera /World/Camera
```

| Option | Default | Meaning |
| --- | --- | --- |
| `scene` | Required | USD file |
| `--camera` | Required | Camera prim path |
| `--size` | 400 | Width and height |
| `--spp` | 32 | Samples per pixel |

It writes `usd_before.png` and `usd_after.png`. It needs the Python module `pxr` from the same OpenUSD build as `prismrt`. `pip install prismrt` has no `pxr`, and `usd-core` does not work with it: use a source build or a release package ([USD stages](../../../docs/python.md#usd)).

## Points to note

- Import `pxr` before `prismrt`.
- `prism.usd.load(scene, stage)` accepts an open `Usd.Stage`, with its unsaved edits. It does not change the stage.
- The scene is a copy. Later edits to the stage do not reach it, so load the stage again into a new scene.
- Cameras keep their prim path as their name: `camera="/World/Camera"`.
- `prism.usd.load_cached(scene, stage_id)` loads a stage from a `UsdUtils.StageCache` by its id.

## See also

- [01_quickstart_usd](../01_quickstart_usd/)
- [07_scene_from_dict](../07_scene_from_dict/)
- [12_material_preview](../12_material_preview/)
