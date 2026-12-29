# Python examples

Small programs that use the `prismrt` package. The [Python page](../../docs/python.md) describes the API.

## Set up

You need Python 3.12 or later and NumPy. Install the package:

```
pip install prismrt
```

This is enough for every example except [09](09_usd_unsaved_edits/), which needs `pxr`: use a build or a release package for it.

Or use a build, from the repository root. On Windows:

```powershell
. .\prism_env.ps1
$env:PYTHONPATH = "$PWD\build\python;$env:PYTHONPATH"
```

On Linux (on macOS, the folder is `build-mac`):

```sh
. ./prism_env.sh
export PYTHONPATH="$PWD/build-linux/python:$PYTHONPATH"
```

Run the examples from the repository root, because some load files from `assets/`. They write their output to the current folder. Every script has `--help`, and renders on the CPU by default. `PRISM_THREADS=4` limits the CPU threads.

## Examples

### First steps

| | Example | Shows |
| --- | --- | --- |
| <img src="01_quickstart_usd/quickstart.jpg" width="160"> | [01_quickstart_usd](01_quickstart_usd/) | Load a USD file, render it, and read the AOVs |
| <img src="02_scene_from_numpy/procedural.jpg" width="160"> | [02_scene_from_numpy](02_scene_from_numpy/) | Build a scene from arrays, with instances, lights and a camera |

### Scenes

| | Example | Shows |
| --- | --- | --- |
| <img src="07_scene_from_dict/from_dict.jpg" width="160"> | [07_scene_from_dict](07_scene_from_dict/) | Describe a scene as a dictionary and add a glTF model |
| <img src="09_usd_unsaved_edits/usd_after.jpg" width="160"> | [09_usd_unsaved_edits](09_usd_unsaved_edits/) | Render a USD stage with unsaved edits |
| <img src="16_data_plots/scatter.jpg" width="160"> | [16_data_plots](16_data_plots/) | Plot data as spheres and a coloured surface |

### Sessions

| | Example | Shows |
| --- | --- | --- |
| <img src="03_turntable/turntable_002.jpg" width="160"> | [03_turntable](03_turntable/) | Move the camera without a commit |
| <img src="04_parameter_sweep/sweep.jpg" width="160"> | [04_parameter_sweep](04_parameter_sweep/) | Edit values with `scene.params` |
| <img src="05_progressive_preview/final.jpg" width="160"> | [05_progressive_preview](05_progressive_preview/) | Render in the background, with previews and a time limit |
| <img src="18_click_to_focus/rack_focus.jpg" width="160"> | [18_click_to_focus](18_click_to_focus/) | Depth of field, and picking an object |
| <img src="20_simulation_motion_blur/bounce/frame_0003.jpg" width="160"> | [20_simulation_motion_blur](20_simulation_motion_blur/) | Motion blur from a simulation |

### AOVs and data

| | Example | Shows |
| --- | --- | --- |
| <img src="06_aovs_masks_picking/masks.png" width="160"> | [06_aovs_masks_picking](06_aovs_masks_picking/) | Ids, normals and depth as arrays, and object masks |
| <img src="08_synthetic_dataset/dataset/00002.jpg" width="160"> | [08_synthetic_dataset](08_synthetic_dataset/) | Random scenes with masks and depth, for training |
| <img src="15_nerf_dataset/nerf_dataset/images/0004.jpg" width="160"> | [15_nerf_dataset](15_nerf_dataset/) | Images with exact cameras, for 3D reconstruction |

### Materials

| | Example | Shows |
| --- | --- | --- |
| <img src="11_gltf_material_swap/looks.png" width="160"> | [11_gltf_material_swap](11_gltf_material_swap/) | Change the material of a glTF model |
| <img src="12_material_preview/previews.png" width="160"> | [12_material_preview](12_material_preview/) | Preview a material on the shader ball |
| <img src="21_studio_backdrop/backdrops.png" width="160"> | [21_studio_backdrop](21_studio_backdrop/) | Render a model on a studio backdrop |
| <img src="22_procedural_hair/hair.jpg" width="160"> | [22_procedural_hair](22_procedural_hair/) | Grow hair as curves from NumPy arrays |
| <img src="23_volumes/volumes.jpg" width="160"> | [23_volumes](23_volumes/) | Fog from a NumPy density grid, with beams of light |
| <img src="24_shadow_catcher/composite.jpg" width="160"> | [24_shadow_catcher](24_shadow_catcher/) | Lay objects and their shadow over a picture |

### Measurements

| | Example | Shows |
| --- | --- | --- |
| | [10_convergence_study](10_convergence_study/) | Noise against the number of samples |
| <img src="13_light_mixer/light_mixer.jpg" width="160"> | [13_light_mixer](13_light_mixer/) | Change the lighting without a new render |
| <img src="14_fit_by_rendering/fit.jpg" width="160"> | [14_fit_by_rendering](14_fit_by_rendering/) | Find the sun direction from an image |
| <img src="17_white_furnace/furnace.png" width="160"> | [17_white_furnace](17_white_furnace/) | Test the energy of a material |
| <img src="19_denoise_budget/denoise_budget.jpg" width="160"> | [19_denoise_budget](19_denoise_budget/) | Samples needed with and without the denoiser |

## Notes

- Import `pxr` before `prismrt`, and both before PySide6.
- Adaptive sampling is on by default. Set `adaptive_threshold=0` when you need an exact number of samples.
- `"cameraDepth"` is a distance. `"depth"` is not.
- Set `normalize=True` on a distant light. Otherwise its brightness depends on its angular size, and a small sun is almost dark.
- Images are read-only arrays. Use `.copy()` to change them.
- Colours are linear. A PNG file gets the display conversion, an EXR file does not.
