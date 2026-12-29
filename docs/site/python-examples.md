# Python examples

<!-- The images come from the images repository, fetched into docs/images/ by tools/docs/fetch_images.py. -->

Twenty-four small scripts for the [`prismrt` package](../python.md). They need only NumPy, except example 19 (a build with a denoiser) and example 09, which needs `pxr` from the same OpenUSD build as `prismrt`: use a source build or a release package, not the wheel with `usd-core` (see [USD stages](../python.md#usd)).

The examples load files from the repository's `assets/`. Clone the repository at the tag of the version that you installed. Then run the examples from its root:

```
git clone --branch v<version> https://github.com/joaovbs96/prism-rt.git
cd prism-rt
python examples/python/02_scene_from_numpy/scene_from_numpy.py
```

The images go to the current folder. The [examples README](https://github.com/joaovbs96/prism-rt/tree/main/examples/python) describes the setup for a source build.

## First steps

| | Example | Shows |
| --- | --- | --- |
| ![01_quickstart_usd](../images/examples/python/01_quickstart_usd/quickstart.png){ width="160" loading=lazy } | [01_quickstart_usd](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/01_quickstart_usd) | Load a USD file, render it, and read the AOVs |
| ![02_scene_from_numpy](../images/examples/python/02_scene_from_numpy/procedural.png){ width="160" loading=lazy } | [02_scene_from_numpy](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/02_scene_from_numpy) | Build a scene from arrays, with instances, lights and a camera |
| ![22_procedural_hair](../images/examples/python/22_procedural_hair/hair.png){ width="160" loading=lazy } | [22_procedural_hair](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/22_procedural_hair) | Grow hair as curves from NumPy arrays |
| ![23_volumes](../images/examples/python/23_volumes/volumes.png){ width="160" loading=lazy } | [23_volumes](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/23_volumes) | Fog from a NumPy density grid, with beams of light |
| ![07_scene_from_dict](../images/examples/python/07_scene_from_dict/from_dict.png){ width="160" loading=lazy } | [07_scene_from_dict](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/07_scene_from_dict) | Describe a scene as a dictionary and add a glTF model |
| ![09_usd_unsaved_edits](../images/examples/python/09_usd_unsaved_edits/usd_after.png){ width="160" loading=lazy } | [09_usd_unsaved_edits](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/09_usd_unsaved_edits) | Render a USD stage with unsaved edits |

## Controlling a render

| | Example | Shows |
| --- | --- | --- |
| ![03_turntable](../images/examples/python/03_turntable/turntable_002.png){ width="160" loading=lazy } | [03_turntable](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/03_turntable) | Move the camera without a commit |
| ![04_parameter_sweep](../images/examples/python/04_parameter_sweep/sweep.png){ width="160" loading=lazy } | [04_parameter_sweep](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/04_parameter_sweep) | Edit values with `scene.params` |
| ![05_progressive_preview](../images/examples/python/05_progressive_preview/final.png){ width="160" loading=lazy } | [05_progressive_preview](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/05_progressive_preview) | Render in the background, with previews and a time limit |
| ![18_click_to_focus](../images/examples/python/18_click_to_focus/rack_focus.png){ width="160" loading=lazy } | [18_click_to_focus](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/18_click_to_focus) | Depth of field, and picking an object |
| ![20_simulation_motion_blur](../images/examples/python/20_simulation_motion_blur/bounce/frame_0003.png){ width="160" loading=lazy } | [20_simulation_motion_blur](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/20_simulation_motion_blur) | Motion blur from a simulation |

## Materials and looks

| | Example | Shows |
| --- | --- | --- |
| ![11_gltf_material_swap](../images/examples/python/11_gltf_material_swap/looks.png){ width="160" loading=lazy } | [11_gltf_material_swap](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/11_gltf_material_swap) | Change the material of a glTF model |
| ![12_material_preview](../images/examples/python/12_material_preview/previews.png){ width="160" loading=lazy } | [12_material_preview](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/12_material_preview) | Preview a material on the shaderball |
| ![21_studio_backdrop](../images/examples/python/21_studio_backdrop/backdrops.png){ width="160" loading=lazy } | [21_studio_backdrop](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/21_studio_backdrop) | Render a model on a studio backdrop |
| ![24_shadow_catcher](../images/examples/python/24_shadow_catcher/composite.png){ width="160" loading=lazy } | [24_shadow_catcher](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/24_shadow_catcher) | Lay objects and their shadow over a picture |
| ![17_white_furnace](../images/examples/python/17_white_furnace/furnace.png){ width="160" loading=lazy } | [17_white_furnace](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/17_white_furnace) | Test the energy of a material |

## Renders as data

| | Example | Shows |
| --- | --- | --- |
| ![06_aovs_masks_picking](../images/examples/python/06_aovs_masks_picking/masks.png){ width="160" loading=lazy } | [06_aovs_masks_picking](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/06_aovs_masks_picking) | Ids, normals and depth as arrays, and object masks |
| ![08_synthetic_dataset](../images/examples/python/08_synthetic_dataset/dataset/00002.png){ width="160" loading=lazy } | [08_synthetic_dataset](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/08_synthetic_dataset) | Random scenes with masks and depth, for training |
| ![15_nerf_dataset](../images/examples/python/15_nerf_dataset/nerf_dataset/images/0004.png){ width="160" loading=lazy } | [15_nerf_dataset](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/15_nerf_dataset) | Images with exact cameras, for 3D reconstruction |
| ![16_data_plots](../images/examples/python/16_data_plots/scatter.png){ width="160" loading=lazy } | [16_data_plots](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/16_data_plots) | Plot data as spheres and a coloured surface |

## Lighting and inverse problems

| | Example | Shows |
| --- | --- | --- |
| ![13_light_mixer](../images/examples/python/13_light_mixer/light_mixer.png){ width="160" loading=lazy } | [13_light_mixer](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/13_light_mixer) | Change the lighting without a new render |
| ![14_fit_by_rendering](../images/examples/python/14_fit_by_rendering/fit.png){ width="160" loading=lazy } | [14_fit_by_rendering](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/14_fit_by_rendering) | Find the sun direction from an image |

## Measuring quality

| | Example | Shows |
| --- | --- | --- |
| ![10_convergence_study: the Cornell box at 1, 8, 64 and 2048 samples per pixel](../images/guides/python_convergence_strip.jpg){ width="160" loading=lazy } | [10_convergence_study](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/10_convergence_study) | Noise against the number of samples |
| ![19_denoise_budget](../images/examples/python/19_denoise_budget/denoise_budget.png){ width="160" loading=lazy } | [19_denoise_budget](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/19_denoise_budget) | Samples needed with and without the denoiser |
