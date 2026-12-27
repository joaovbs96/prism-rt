# What's new in 1.1

The changes of 1.1 that you are likely to notice, grouped by what you do. If you come from 1.0, also read [Upgrading from 1.0](upgrading.md). The [changelog](changelog.md) lists every change and fix.

## Look

| New | How to use it | Reference |
| --- | --- | --- |
| **Curves and hair.** USD `BasisCurves` render as round tubes on the CPU, Vulkan and Metal | Open a scene that has curves. Bind a material with `chiang_hair_bsdf` for hair | [Curves and hair](../curves.md) |
| **Volumes.** OpenVDB fog, smoke and fire render on the CPU, Vulkan and Metal | Open a scene with `UsdVol` `Volume` prims. Bind a MaterialX `volumematerial` for the look | [Volumes](../volumes.md) |
| **A softer pixel filter.** Slanted edges are smoother and thin lines such as hair show fewer steps | Automatic. `--pixel-filter box` or `prism:sampling:pixelFilter = "box"` restores the sharper images of 1.0 | [Pixel filter](../hydra_settings.md#pixel-filter) |
| **Backdrop without the subject's colour.** Light that the subject bounces to the studio backdrop can stay neutral | `--backdrop-light-bounce neutral` or `prism:geometry:backdropLightBounce` | [Light bounce](../backdrop.md#light-bounce) |
| **Shadow catchers.** A floor or wall that shows only the shadow on it, to lay a render over a photo | `--shadow-catcher PRIMPATH`, or `bool primvars:prism:shadowCatcher = true` in the USD file | [Shadow catcher](../shadow_catcher.md) |
| **See-through glass.** Glass keeps its colour and its reflections when you lay a render over a photo | Hide the dome from the camera (`--dome-camera-visibility false`) and write an EXR or a PNG | [Transparent background](../hydra_settings.md#transparent-background) |
| **Smooth tangents.** Normal maps and anisotropic reflections no longer show the faces of a smooth USD mesh | Nothing to set | [Render settings](../hydra_settings.md) |
| **Displacement on GeomSubsets.** Each subset's material displaces its own faces | Nothing to set | [USD support](usd_support.md#geometry) |
| **Fewer fireflies in low-roughness glass** | Nothing to set | [Changelog](changelog.md) |
| **Fine textures keep their brightness on the GPU** | Nothing to set. PrismRT writes its GPU texture cache files once more | [Caches](../caches.md) |

## Speed

| New | How to use it | Reference |
| --- | --- | --- |
| **The first GPU image comes sooner** on Vulkan: an interactive render starts while the main shader still compiles. Scenes with volumes or smooth glass gain little | Automatic. The packages and wheels for Windows and Linux carry common shaders already compiled. In C++ and Python, call `prepareDevice` or `prepare_device` before you load the scene | [The first GPU image](../gpu_startup.md) |
| **Approximate previews.** While the camera moves in usdview, you see a short, filtered path trace that stays still when the camera does | Automatic. `prism:preview:mode` chooses `approximate`, `direct` or `pathTraced` | [Preview settings](../hydra_settings.md#preview-prismpreview) |
| **The full render follows a camera move sooner** | Automatic. `prism:preview:refinementDelayMs` is now 30 | [Preview settings](../hydra_settings.md#preview-prismpreview) |
| **Instance edits are faster** | Automatic | [Changelog](changelog.md) |
| **USD scenes with many meshes and materials load faster** | Automatic | [Changelog](changelog.md) |
| **Instanced scenes need less memory** | Automatic | [Changelog](changelog.md) |
| **Control of the CPU render threads** | `--cpu-reserved-threads`, `--cpu-worker-priority`, or the `prism:device:*` settings | [Device settings](../hydra_settings.md#device-prismdevice) |

## Hosts

| New | How to use it | Reference |
| --- | --- | --- |
| **PrismRT Viewer (preview).** A small window for USD scenes and MaterialX materials | [Download it](../viewer.md#get-it), extract it and start it. It is a package of its own | [PrismRT Viewer](../viewer.md) |
| **Hydra hosts keep their own tasks**, and stock picking and selection work | Automatic. `prism:hydra:nativeTasks` chooses PrismRT's tasks | [Hydra settings](../hydra_settings.md#hydra-prismhydra) |
| **Tiles show as they finish** for hosts that read the colour AOV | Automatic | [Hydra internals](../hydra_internals.md#interactive-rendering) |
| **A converged render is of the current scene and camera** | Read `IsConverged()`, then the `renderError` statistic | [Converged images](../hydra_internals.md#converged-images) |
| **Turn the preview off** for still captures | `prism:preview:enabled` false; `preview_enabled` in Python | [Preview settings](../hydra_settings.md#preview-prismpreview) |
| **Houdini render settings** in the Solaris dialogs | Add `lib/usd/plugins/prism/houdini_plugins` of the package to `HOUDINI_PATH`. The render delegate loads only into a host with the same OpenUSD version; not tried in Houdini | [Render settings](../hydra_settings.md) |
| **Slider ranges** for numeric settings | Hosts read them from `prism:device:settingDescriptors` | [Render settings](../hydra_settings.md) |

## Install

| New | How to use it | Reference |
| --- | --- | --- |
| **OpenUSD 26.11.1 and MaterialX 1.39.6** in the packages and wheels | Install the new package or `pip install -U prismrt` | [Supported versions](supported-versions.md) |
| **The C++ SDK in the packages** | `find_package(Prism CONFIG)` with `CMAKE_PREFIX_PATH` set to the package | [C++ SDK](../sdk.md#use-it-from-a-release-package) |
| **The `prismrt` command** in the wheel | `prismrt --scene <file> --camera <camera path> --output out.png` after `pip install prismrt` | [Python](../python.md#the-prismrt-command) |
| **Five more sample scenes:** two on the studio backdrop, a glass mug of beads, a car paint and a ball of yarn | Render a file of `bin/assets/scenes` in the package | [Sample scenes](quickstart.md#sample-scenes) |
| **A self-test** that checks your GPU against the CPU | `PrismRT --self-test`, or `python -m prismrt.self_test` | [Self-test](../self_test.md) |
| **`find_package(Prism)` keeps the dependencies** PrismRT was built with | `CMAKE_PREFIX_PATH` needs no entries for them | [C++ SDK](../sdk.md) |
| **macOS builds without Rosetta 2** (source builds) | Follow the build page | [Build PrismRT](../building.md) |
| **Prebuilt dependencies** (source builds) | `python tools/fetch_deps.py --profile full` | [Build PrismRT](../building.md) |
