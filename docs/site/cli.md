# Command line

`PrismRT` renders a USD, glTF or OBJ scene, or a MaterialX material, to an image file. The packages and the wheel also open [pbrt-v4 and Mitsuba 3 scenes](../scene_plugins.md).

```sh
PrismRT --scene scene.usda --camera /World/Camera --spp 256 --output render.exr
```

In the PrismRT package, use `prism_render.bat` or `./prism_render.sh` in place of `PrismRT`. In a build, first run `. .\prism_env.ps1` (`. ./prism_env.sh` on Linux and macOS). The sample scenes and materials are in `assets` in the repository and in `bin/assets` in the package.

## Examples

```sh
# Every RenderProduct in the RenderSettings of the scene
PrismRT --scene scene.usda --output-dir renders

# A glTF or OBJ scene from a given position
PrismRT --scene model.glb --camera-position 3,2,4 --camera-target 0,0.5,0 --output model.png

# A scene on a studio backdrop, from a camera that frames it
PrismRT --scene robot.glb --backdrop light --output robot.png

# The objects of a scene and their shadow on a transparent background, to lay over a photo
PrismRT --scene scene.usda --camera /World/Camera --shadow-catcher /World/Floor --dome-camera-visibility false --output shadow.exr

# A pbrt-v4 or Mitsuba 3 scene, from the camera that the file sets
PrismRT --scene scene.pbrt --output pbrt.png

# A material on the shaderball
PrismRT --material assets/materials/open_pbr_car_paint.mtlx --spp 64 --output paint.png

# A repeatable render, for comparisons
PrismRT --scene scene.usda --camera /Camera --adaptive-threshold 0 --spp 64 --seed 1 --output a.exr
```

Example results of these commands, on Metal with `--spp 1024 --adaptive-threshold 0 --seed 1 --denoise replace`. The material picture uses `standard_surface_marble_solid.mtlx`, which is in the repository only:

<div class="pr-gallery pr-gallery--small" markdown>

<figure markdown="span">
  ![The Cornell box written as a PNG render product](../images/guides/cli_example_products.jpg){ loading=lazy }
  <figcaption markdown="span">**Render products**
    <span data-k="About">The PNG product of a stage that sublayers `assets/scenes/CornellBox.usda` and adds a RenderSettings prim with a PNG and an EXR RenderProduct, from `PrismRT --scene <stage> --output-dir renders`</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![An orange velvet chair seen from the front right](../images/guides/cli_example_gltf.jpg){ loading=lazy }
  <figcaption markdown="span">**glTF from a position**
    <span data-k="Author">Eric Chadwick</span>
    <span data-k="Licence">[CC0](https://creativecommons.org/publicdomain/zero/1.0/)</span>
    <span data-k="Source">SheenChair, from the [Khronos glTF Sample Assets](https://github.com/KhronosGroup/glTF-Sample-Assets/tree/main/Models/SheenChair)</span>
    <span data-k="About">With `--camera-position 1.1,0.75,1.5 --camera-target 0,0.32,0 --vfov 30`</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A marble shaderball](../images/guides/cli_example_material.jpg){ loading=lazy }
  <figcaption markdown="span">**Material**
    <span data-k="About">`PrismRT --material standard_surface_marble_solid.mtlx --width 1280 --height 1280`</span>
    <span data-k="Geometry">[Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), Chris Rydalch, USD Working Group assets, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Material">`standard_surface_marble_solid.mtlx`, [MaterialX project](https://github.com/AcademySoftwareFoundation/MaterialX), Apache License 2.0</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![Green quads on a grey background](../images/guides/cli_example_repeatable.jpg){ loading=lazy }
  <figcaption markdown="span">**Repeatable render**
    <span data-k="About">`assets/scenes/QuadTest.usda --camera /World/Camera --width 1280 --height 1280`</span>
  </figcaption>
</figure>

</div>

`PrismRT --self-test [report file]` checks a machine and writes a report to attach to an issue ([Self-test](../self_test.md)).

An option overrides the scene's RenderSettings, which override `PRISM_*` environment variables. The most used render options are:

| Option | Default | Effect |
| --- | --- | --- |
| `--spp N` | 2048 | Maximum samples per pixel |
| `--adaptive-threshold F` | 0.01 | Noise level at which a pixel stops. 0: every pixel gets all samples |
| `--time-limit SECONDS` | 0 (none) | Stops the render after this time |
| `--device NAME` | `auto` | `cpu`, `vulkan` or `metal` |
| `--denoise MODE` | `none` | `aov` adds a denoised layer, `replace` denoises the image |

The other options for sampling, light paths, geometry, materials, devices, denoising and colour are in [Render settings](../hydra_settings.md). `PrismRT --help` prints all of them.

## Scene and camera

| Option | Default | Effect |
| --- | --- | --- |
| `--scene FILE` | | The scene: USD, glTF, GLB or OBJ. Also pbrt-v4 (`.pbrt`) and Mitsuba 3 (`.xml`) where PrismRT has the [plugins](../scene_plugins.md) |
| `--camera PATH` | The RenderSettings' camera | A USD camera path, or the name or index of a glTF camera |
| `--camera-position X,Y,Z`, `--camera-target X,Y,Z` | | A camera at a position, looking at a target. Replaces `--camera` |
| `--camera-up X,Y,Z` | 0,1,0 | Up direction of that camera |
| `--vfov DEGREES` | 40 | Its vertical field of view |
| `--focus-distance D`, `--defocus-angle DEGREES` | 10, 0 | Its depth of field. An angle of 0 keeps everything sharp |
| `--time T` | USD's default time code (`UsdTimeCode::Default()`), so nothing blurs | Time code of the frame |
| `--shutter OPEN,CLOSE` | The camera's shutter | Time code offsets from `--time` for [motion blur](../motion_blur.md) |
| `--render-settings PATH` | The stage's `renderSettingsPrimPath` | RenderSettings prim to use |
| `--shadow-catcher PRIMPATH` | | The geometry at or under the prim is a [shadow catcher](../shadow_catcher.md): only the shadow on it shows. Repeat it for more prims |
| `--gltf-variant NAME` | | Material variant of a glTF file |
| `--gltf-light-scale F` | 1 | Multiplies the [lights](../gltf.md) of a glTF file |

<figure class="pr-compare" markdown="span">
  ![Coloured spheres, all sharp](../images/guides/cli_defocus_0.jpg){ loading=lazy data-label="--defocus-angle 0" }
  ![The same spheres, sharp at 10 units and blurred nearer and farther](../images/guides/cli_defocus_2.jpg){ loading=lazy data-label="--defocus-angle 2" }
  <figcaption markdown="span">`assets/scenes/InOneWeekend.usda` with `--camera-position 13,2,3 --camera-target 0,0.7,0 --vfov 22 --focus-distance 10`, without and with a defocus angle of 2 degrees. CPU, 1024 samples per pixel, denoised.</figcaption>
</figure>

## Lighting

| Option | Default | Effect |
| --- | --- | --- |
| `--env FILE` | | Lights the scene with an environment image |
| `--env-color R,G,B` | | Lights the scene with a constant colour, in linear Rec.709 |
| `--env-exposure STOPS` | 0 | Scales `--env` or `--env-color` by 2^STOPS |
| `--default-dome true\|false` | true | Lights a scene with no lights, no dome light and no emissive geometry or volume with the [default dome](usd_support.md#default-dome) |

`--env` acts as a USD DomeLight of intensity 1 without a transform. `--env` and `--env-color` replace the scene's own dome lights.

<figure class="pr-compare" markdown="span">
  ![The chair lit by the default dome](../images/guides/cli_light_default.jpg){ loading=lazy data-label="no option" }
  ![The chair lit by a constant white environment](../images/guides/cli_light_env_color.jpg){ loading=lazy data-label="--env-color 1,1,1" }
  ![The chair in a photo studio, lit by its image](../images/guides/cli_light_env.jpg){ loading=lazy data-label="--env studio.exr" }
  <figcaption markdown="span">A glTF file without lights: the default dome, a constant colour, and an environment image.
    <span data-k="Device">Metal, 1024 samples per pixel, denoised</span>
    <span data-k="Author">Eric Chadwick</span>
    <span data-k="Licence">[CC0](https://creativecommons.org/publicdomain/zero/1.0/)</span>
    <span data-k="Source">SheenChair, from the [Khronos glTF Sample Assets](https://github.com/KhronosGroup/glTF-Sample-Assets/tree/main/Models/SheenChair)</span>
    <span data-k="Environment">"Studio Small 08" from [Poly Haven](https://polyhaven.com/a/studio_small_08) (CC0)</span>
  </figcaption>
</figure>

## Studio backdrop

| Option | Default | Effect |
| --- | --- | --- |
| `--backdrop none\|light\|dark` | `none` (`PRISM_BACKDROP`) | Puts the scene on a [studio backdrop](../backdrop.md): a floor curving into a wall, with its own lights and a camera that frames the scene |
| `--backdrop-shape cyclorama\|wall` | `cyclorama` | `wall`: a flat wall in a sharp corner instead of the curve, where the curve would start |
| `--backdrop-light-bounce color\|neutral` | `color` | `neutral`: light the subject bounces to the backdrop loses the subject's colour and keeps its brightness ([Light bounce](../backdrop.md#light-bounce)); not physically correct |
| `--backdrop-up-axis y\|z` | The stage's `upAxis`; `y` for glTF and OBJ | Up axis of the scene |
| `--backdrop-azimuth DEGREES` | 0 | Turns the backdrop, its lights and its camera about the up axis, counter-clockwise seen from above |
| `--backdrop-bounds X0,Y0,Z0,X1,Y1,Z1` | The scene's bounds | World bounds of the subject, to leave out a ground plane or a sky |

The backdrop's camera renders unless `--camera` or `--camera-position` is given; the backdrop then turns its open side to that camera (a quarter turn about the up axis, plus `--backdrop-azimuth`), so its wall never hides the subject. The scene's own lights and domes, and `--default-dome`, are not used; `--env` and `--env-color` replace the backdrop's dome.

## Materials

| Option | Effect |
| --- | --- |
| `--material FILE` | Renders a `.mtlx` or `.mtl` material on the [shaderball](../material_preview.md), at 512x512 by default |
| `--material-name NAME` | Selects a material of the file. The default is the first |
| `--export-mtlx FILE` | Writes the MaterialX document that an `.mtl` material converts to |
| `--strict` | Stops with an error if a material or texture fails to load, or if the `.vdb` file of a volume is missing |

## Output

| Option | Default | Effect |
| --- | --- | --- |
| `--output FILE` | `output.exr` | Image to write. The extension selects the format. It has an alpha channel with `--dome-camera-visibility false`, and for a [shadow catcher](../shadow_catcher.md) in a scene without a dome |
| `--output-dir DIR` | `.` | Folder for render products with relative names |
| `--width N`, `--height N` | 1280, 720 | Resolution. The default is the RenderSettings' resolution, if there is one |
| `--data-window X0,Y0,X1,Y1` | The full image | Renders part of the image. 0,0 is the bottom left corner and 1,1 the top right |
| `--output-space NAME` | the working space | Scene-linear colour space of EXR images, such as `lin_rec709` or `acescg`. The colour and light layers are converted to it and the file is tagged with it |
| `--exposure STOPS` | 0 | Exposure in stops on top of the camera's. Scales the colour and the radiance layers |
| `--output-oiio-attrib NAME=VALUE` | | An OpenImageIO attribute of the output and of every product, such as `compression=dwaa:45` (EXR), `compression=jpeg:90` or `jpeg:subsampling=4:4:4` (JPEG), `png:compressionLevel=6`. Can be repeated. 8-bit colour outputs are dithered by default; `oiio:dither=0` turns it off. See [Product settings](../hydra.md#product-settings) |
| `--material-aov NAME[=SOURCE]` | | Adds a material value, such as `base_color`, as an EXR layer. Can be repeated. See [Material AOVs](../hydra_settings.md#material-aovs) |
| `--debug-contributions LIST` | `all` | Keeps only the listed contributions, a comma-separated subset of `visible`, `direct` and `indirect`, to find the source of noise |

Without `--output` or a camera option, the command line writes every RenderProduct of the scene's RenderSettings.

EXR files hold linear colour in the working space, or in `--output-space`. Other formats go through a display and view. See [Colour management](../color_management.md).

<figure markdown="span">
  ![Only the lower right part of the Cornell box is rendered, the rest is black](../images/guides/cli_data_window.jpg){ loading=lazy width="320" }
  <figcaption markdown="span">`--data-window 0.4,0,1,0.6`. A PNG holds only the window; here it is placed in the full frame. An EXR keeps the full frame. Metal, 1024 samples per pixel, denoised.</figcaption>
</figure>

<figure class="pr-compare" markdown="span">
  ![Only the ceiling light, on black](../images/guides/cli_contrib_visible.jpg){ loading=lazy data-label="visible" }
  ![Direct light: hard shadows, a black ceiling](../images/guides/cli_contrib_direct.jpg){ loading=lazy data-label="direct" }
  ![Indirect light: dim, the light itself black](../images/guides/cli_contrib_indirect.jpg){ loading=lazy data-label="indirect" }
  <figcaption markdown="span">`--debug-contributions visible`, `direct` and `indirect` on `assets/scenes/CornellBox.usda`. Metal, 1024 samples per pixel, denoised.</figcaption>
</figure>

## Run

| Option | Effect |
| --- | --- |
| `--threads N` | Limits the CPU threads. The default is `PRISM_THREADS`, else all threads |
| `--cpu-reserved-threads N` | Leaves N CPU threads free for other programs while the CPU renders. The default is 0 |
| `--cpu-worker-priority below` | On Windows, runs the CPU render threads below normal priority. The default is `normal` |
| `--no-progress` | Hides the progress line |
| `--no-banner` | Hides the version header |
| `--profile` | Prints a `[PrismProfile]` JSON line after the render (stage times, sample counts, texture counters). `PRISM_PROFILE=1` does the same |

## Cache

| Option | Environment variable | Default | Effect |
| --- | --- | --- | --- |
| `--cache-dir DIR` | `PRISM_CACHE_DIR` | [By platform](../caches.md#location) | Cache folder |
| `--no-cache` | `PRISM_CACHE=off` | | Uses a temporary folder, removed at exit |
| `--cache-budget-gb N` | `PRISM_DISK_CACHE_GB` | 5% of the volume, 4 to 16 | Size limit for textures and materials |
| `--shader-cache-budget-gb N` | `PRISM_SHADER_CACHE_GB` | 2.5% of the volume, 2 to 8 | Size limit for shaders and GPU programs |
| `--session-cache-gb N` | `PRISM_SESSION_CACHE_GB` | 0 (no limit) | What one run can add to the texture and material cache |
| `--cache-max-age-days N` | `PRISM_CACHE_MAX_AGE_DAYS` | 30 | Days to keep unused textures and materials. 0: no limit |
| `--shader-cache-max-age-days N` | `PRISM_SHADER_CACHE_MAX_AGE_DAYS` | 60 | Days to keep unused shaders. 0: no limit |
| `--cache-recent-use-hours N` | `PRISM_CACHE_RECENT_USE_HOURS` | 24 | Keeps files used within this time when the cache is over its limit. 0: off |
| `--cache-min-free-gb N` | `PRISM_CACHE_MIN_FREE_GB` | 10% of the volume, 2 to 10 | Free space to leave on the volume. 0: the default |

Sizes are in GiB: the `gb` and `GB` names mean GiB. The volume is the one that holds the cache folder. `PRISM_CACHE_VERBOSE=1` logs what the cache does. RenderSettings cannot change the cache settings. See [Caches](../caches.md).

## Commands

These options do not render.

| Option | Effect |
| --- | --- |
| `--help` | Prints all options |
| `--version` | Prints the version and build information |
| `--list-devices` | Lists the render devices |
| `--self-test [FILE]` | [Checks the machine](../self_test.md) and writes a report |
| `--cache-info` | Shows the cache folders, sizes and limits |
| `--cache-trim` | Cleans the caches now |
| `--clear-cache [textures\|materials\|shaders\|all]` | Deletes cached files that no PrismRT process uses |

## Exit status

| Status | Meaning |
| --- | --- |
| 0 | The image was written and every material loaded, or a command that runs alone finished (`--help`, `--version`, `--list-devices`, the cache commands), or no test of `--self-test` failed |
| 1 | A test of `--self-test` failed or no report could be written; the run failed (a bad option or value, a scene that does not load, no camera), or a material did not load. With `--strict`, also if a texture or the `.vdb` file of a volume is missing |

PrismRT sets no other status; a run that you interrupt ends with the one of your system. Without `--strict`, a run with a failed material still writes the image, with that material in magenta, and exits with status 1. With `--strict` it exits with status 1 before writing an image. The same status applies on every device.

The C++ SDK and Python report the same problems as a diagnostic and render the material in magenta; they raise only for a strict scene. The Hydra delegate warns and skips. See [Strict mode](../hydra_settings.md#strict-mode).
