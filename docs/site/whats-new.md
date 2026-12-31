# What's new in 1.1

The changes of 1.1 that you are likely to notice, grouped by what you do. If you come from 1.0, also read [Upgrading from 1.0](upgrading.md). The [changelog](changelog.md) lists every change and fix.

<div class="pr-gallery pr-gallery--large" markdown>

<figure markdown="span">
  ![A close view of striped yarn with single fibres](../images/gallery/yarn_spiral_closeup.jpg){ loading=lazy }
  <figcaption markdown="span">**[Curves and hair](../curves.md)**
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/), copyright 2026 João Vítor Silva</span>
    <span data-k="Source">`scenes/YarnSpiral` in the samples repository ([how it was made and credits](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/YarnSpiral/README.md))</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A soft white ball of fog on a blue background](../images/guides/volume_depth_1024.jpg){ loading=lazy }
  <figcaption markdown="span">**[Volumes](../volumes.md)**
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Device">CPU, 256 samples per pixel</span>
    <span data-k="About">A grid from a NumPy array</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![Two glass balls in front of many coloured spheres, which show through the glass](../images/guides/glass_over_new.jpg){ loading=lazy }
  <figcaption markdown="span">**[See-through glass](../hydra_settings.md#transparent-background)**
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Device">CPU, up to 512 samples per pixel</span>
    <span data-k="About">Two glass balls, laid over another render</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A red ball, a yellow ball and a blue cube with their shadows on a photo of cobblestones](../images/guides/shadow_catcher_catcher.jpg){ loading=lazy }
  <figcaption markdown="span">**[Shadow catcher](../shadow_catcher.md)**
    <span data-k="Device">CPU, 256 samples per pixel, denoised</span>
    <span data-k="About">A render laid over a photo. The guide has the details</span>
  </figcaption>
</figure>

</div>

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
| **Brighter rough glass and skin.** Light through rough solid glass, and in skin, wax and milk, was too dark | Nothing to set | [Images that change](upgrading.md#images-that-change) |
| **Fine textures keep their brightness on the GPU** | Nothing to set. PrismRT writes its GPU texture cache files once more | [Caches](../caches.md) |

## Speed

| New | How to use it | Reference |
| --- | --- | --- |
| **The first GPU image comes sooner** on Vulkan: an interactive render starts while the main shader still compiles. Scenes with volumes or smooth glass gain little | Automatic. The packages and wheels for Windows and Linux carry common shaders already compiled. In C++ and Python, call `prepareDevice` or `prepare_device` before you load the scene | [The first GPU image](../gpu_startup.md) |
| **Filtered previews.** While the camera moves in usdview or PrismRT Viewer, you see a short, filtered path trace that stays still when the camera does | Automatic. `prism:preview:mode` chooses `filtered` or `pathTraced` | [Previews while moving](../previews.md) |
| **The full render follows a camera move sooner** | Automatic. `prism:preview:refinementDelayMs` is now 30 | [Preview settings](../hydra_settings.md#preview-prismpreview) |
| **Instance edits are faster** | Automatic | [Changelog](changelog.md) |
| **USD scenes with many meshes and materials load faster** | Automatic | [Changelog](changelog.md) |
| **Instanced scenes need less memory** | Automatic | [Changelog](changelog.md) |
| **Control of the CPU render threads** | `--cpu-reserved-threads`, `--cpu-worker-priority`, or the `prism:device:*` settings | [Device settings](../hydra_settings.md#device-prismdevice) |

## Hosts

| New | How to use it | Reference |
| --- | --- | --- |
| **PrismRT Viewer (preview).** A small window for USD scenes and MaterialX materials | [Download it](../viewer.md#get-it) and install it. It is a package of its own | [PrismRT Viewer](../viewer.md) |
| **Hydra hosts keep their own tasks**, and stock picking and selection work | Automatic. `prism:hydra:nativeTasks` chooses PrismRT's tasks | [Hydra settings](../hydra_settings.md#hydra-prismhydra) |
| **Material values as AOVs**, such as the base colour or the roughness | Bind the AOV `shader:<name>`, for example `shader:base_color` | [Material AOVs](../hydra.md#material-aovs) |
| **Tiles show as they finish** for hosts that read the colour AOV | Automatic | [Hydra internals](../hydra_internals.md#interactive-rendering) |
| **A converged render is of the current scene and camera** | Read `IsConverged()`, then the `renderError` statistic | [Converged images](../hydra_internals.md#converged-images) |
| **Turn the preview off** for still captures | `prism:preview:enabled` false; `preview_enabled` in Python | [Preview settings](../hydra_settings.md#preview-prismpreview) |
| **Houdini render settings** in the Solaris dialogs | Add `lib/usd/plugins/prism/houdini_plugins` of the package to `HOUDINI_PATH`. The render delegate loads only into a host with the same OpenUSD version; not tried in Houdini | [Render settings](../hydra_settings.md) |
| **Slider ranges** for numeric settings | Hosts read them from `prism:device:settingDescriptors` | [Render settings](../hydra_settings.md) |

## Install

| New | How to use it | Reference |
| --- | --- | --- |
| **OpenUSD 26.11.1 and MaterialX 1.39.6** in the packages and wheels | Install the new package or `pip install -U prismrt` | [Supported versions](supported-versions.md) |
| **The C++ SDK in the packages.** It is the core library: your program builds the scene. To load glTF or OBJ files or to write image files from C++, build PrismRT from source | `find_package(Prism CONFIG)` with `CMAKE_PREFIX_PATH` set to the package. To load USD files, you also need OpenUSD's headers | [C++ SDK](../sdk.md#use-it-from-a-release-package) |
| **The `prismrt` command** in the wheel | `prismrt --scene <file> --camera <camera path> --output out.png` after `pip install prismrt` | [Python](../python.md#the-prismrt-command) |
| **No command-line package for Linux** any more | `pip install prismrt`, or `prism_render.sh` in the Linux package | [Upgrading](upgrading.md#linux-command-line-package) |
| **Six more sample scenes and a material:** a ball of yarn, a valley of clouds, a glass mug of beads, a hill of dandelions and two on the studio backdrop, and a car paint | Render a scene in `bin/assets/scenes` or a material in `bin/assets/materials` of the package, where each has a folder of its own | [Sample scenes](quickstart.md#sample-scenes) |
| **A self-test** that checks your GPU against the CPU | `PrismRT --self-test`, or `python -m prismrt.self_test` | [Self-test](../self_test.md) |
| **`find_package(Prism)` keeps the dependencies** PrismRT was built with | `CMAKE_PREFIX_PATH` needs no entries for them | [C++ SDK](../sdk.md) |
| **macOS builds without Rosetta 2** (source builds) | Follow the build page | [Build PrismRT](../building.md) |
| **Prebuilt dependencies** (source builds) | `python tools/fetch_deps.py --profile full` | [Build PrismRT](../building.md) |
