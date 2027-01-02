# Colour management

PrismRT renders in a scene-linear working space, linear Rec.709 by default. OpenColorIO (OCIO) converts every input into it, and converts 8-bit outputs to a display and view.

```
PrismRT --scene scene.usda --camera /World/Cam --output out.png
PrismRT --scene scene.usda --camera /World/Cam --working-space acescg --output out.exr
PrismRT --scene scene.usda --camera /World/Cam --view Un-tone-mapped --output out.png
```

- EXR files hold linear colour in the working space, without tone mapping.
- PNG, JPEG and other 8-bit files, and 16-bit PNG and TIFF (`oiio:BitsPerSample=16`), use the sRGB display and the `Un-tone-mapped` view, as usdview does. For ACES 2.0 SDR, add `--view "ACES 2.0 - SDR 100 nits (Rec.709)"`.
- A float TIFF (the default for `.tif` and `.tiff`, or `oiio:BitsPerSample=32`) holds the linear colour in the working space, like EXR, without the view.
- A Radiance file (`.hdr`) holds the colour of an 8-bit file, through the view and clipped at 1, and a warning says so. For an environment map, write an EXR.

<figure class="pr-compare" markdown="span">
  ![A sunlit Paris street through the ACES 2.0 SDR view](images/guides/view_aces.jpg){ loading=lazy data-label="ACES 2.0 SDR" }
  ![The same street through the Un-tone-mapped view, with clipped highlights](images/guides/view_untonemapped.jpg){ loading=lazy data-label="Un-tone-mapped" }
  <figcaption markdown="span">One EXR shown through two views of the sRGB display.
    <span data-k="Device">Vulkan, 256 samples per pixel, denoised</span>
    <span data-k="Author">Amazon Lumberyard</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Source">"Bistro", via [NVIDIA ORCA](https://developer.nvidia.com/orca/amazon-lumberyard-bistro) and [pbrt-v4-scenes](https://github.com/mmp/pbrt-v4-scenes), as a pbrt-v4 scene loaded through the usd-pbrt plugin</span>
  </figcaption>
</figure>

## Settings

| Setting | CLI | Hydra render setting | Default |
| --- | --- | --- | --- |
| Config | `--ocio-config FILE\|URI` | `prism:color:ocioConfig` | `$OCIO`, else `ocio://studio-config-latest` |
| Working space | `--working-space NAME` | `prism:color:workingSpace` | `lin_rec709` |
| Output space | `--output-space NAME` | `prism:color:outputSpace` | the working space |
| Exposure | `--exposure STOPS` | `prism:color:exposure` | 0 |
| Display | `--display NAME` | `prism:color:display` | the config's default display |
| View | `--view NAME` | `prism:color:view` | `Un-tone-mapped` with the built-in config, else the display's default view |
| Untagged colours | `--untagged-colors` | `prism:materials:untaggedColors` | `lin_rec709` |

- Names are OCIO colour space names or aliases, and case does not matter: `acescg`, `lin_rec709`, `lin_displayp3`, `lin_rec2020`.
- The working space must be scene-linear.
- A display or view that the config does not have falls back to the config's default, with a warning.
- OpenColorIO 2.2 has no `studio-config-latest`. PrismRT then uses the newest built-in studio config and says so in one informational line. That config lacks the `Gamma 2.2 Rec.709 - Display` display and the ACES 2.0 views. A request for one of them becomes the config's default, with a warning; a run that asks for none of them prints no warning. USD's colour space names that it lacks resolve through [older names of the same spaces](deployment.md#older-opencolorio).

The built-in config has these displays and views, among others:

| Displays | Views |
| --- | --- |
| `sRGB - Display` (default), `Gamma 2.2 Rec.709 - Display`, and displays for Display P3, Rec.1886 and Rec.2100 | `ACES 2.0 - SDR 100 nits (Rec.709)` (the config's default), `Un-tone-mapped` (PrismRT's default), `Video (colorimetric)`, `Raw` |

The built-in config is used when neither `$OCIO` nor `--ocio-config` names a config. With it and no view set, PrismRT uses `Un-tone-mapped`, so a written image matches usdview. A config of your own keeps its own default view. For the ACES 2.0 tone-mapped look, ask for the view: `--view "ACES 2.0 - SDR 100 nits (Rec.709)"` (Hydra: `prism:color:view`; Python: `view=`).

For a plain gamma 2.2 image, use `--display "Gamma 2.2 Rec.709 - Display" --view Un-tone-mapped`.

### Working space of a USD stage

The working space comes from the first of these that is set:

1. `--working-space`
2. `prism:color:workingSpace` on the active RenderSettings prim, or set by the Hydra host
3. `PRISM_WORKING_SPACE`
4. `renderingColorSpace`, the standard `UsdRenderSettings` attribute
5. linear Rec.709

`renderingColorSpace` accepts USD's names, for example `lin_ap1_scene` for ACEScg. `data`, `raw` and `identity` mean linear Rec.709. An unknown or non-linear space uses the default and prints a message.

In Hydra, a new config or working space rebuilds the scene. Each hdPrism instance (each viewport) has its own colour settings.

## Inputs

| Input | Read as |
| --- | --- |
| MaterialX values and images | Their `colorspace`: input, then node, graph and document |
| USD attributes | Their `colorSpace` metadata, then `UsdColorSpaceAPI` on the prim or its nearest ancestor |
| `UsdUVTexture` files | `sourceColorSpace`. `auto` is sRGB for 8-bit files with three or four channels, else raw |
| MaterialX `raw`, `data`, `non-color` | Data, not converted |
| `--env` image, `--env-color` | Linear Rec.709 |
| [glTF](gltf.md) and [OBJ](obj.md) | Colour textures as sRGB, colour values as linear Rec.709, other maps as data |

sRGB images are decoded before filtering, so mip levels have the correct brightness. One exception: if a material reads a single channel (`r`, `g` or `b`) of an sRGB `UsdUVTexture`, that texture is not decoded.

If the alpha of a texture is the opacity of its material, as on most leaves, the mip levels average the colours weighted by the alpha. If the colour and the opacity are in separate files, the colour is averaged without the opacity, so give the empty parts of the colour texture the colour of the leaf.

### Untagged colours

A colour without a colour space follows the untagged colour policy. Set it with `--untagged-colors`, `prism:materials:untaggedColors`, `PRISM_UNTAGGED_COLORS`, or `Renderer(untagged_colors=...)` in Python.

| Input without a tag | `lin_rec709` (default) | `working` |
| --- | --- | --- |
| MaterialX and USD shading colours, colour images | Linear Rec.709 | The working space |
| `displayColor` | Linear Rec.709 | The working space |
| `UsdUVTexture` files | `auto` | The working space |
| Lights, light textures, domes, `--env` | Linear Rec.709 | Linear Rec.709 |

USD and MaterialX define untagged colours as linear Rec.709. Use `working` with ACEScg for assets whose untagged values are ACEScg.

### Light colours

`inputs:color`, the focus tint and the texture files of UsdLux lights use their `colorSpace` metadata, then `UsdColorSpaceAPI`, then linear Rec.709. An unknown tag counts as untagged, and a warning names it. An untagged 8-bit dome texture is not decoded from sRGB: tag it `srgb_rec709_scene` if it needs that.

<figure class="pr-compare" markdown="span">
  ![The tea set lit by a 2700 K light](images/guides/usd_temp_2700.jpg){ loading=lazy data-label="2700 K" }
  ![The tea set lit by a 4000 K light](images/guides/usd_temp_4000.jpg){ loading=lazy data-label="4000 K" }
  ![The tea set lit by a 6500 K light](images/guides/usd_temp_6500.jpg){ loading=lazy data-label="6500 K" }
  ![The tea set lit by a 10000 K light](images/guides/usd_temp_10000.jpg){ loading=lazy data-label="10000 K" }
  <figcaption markdown="span">One sphere light with `enableColorTemperature` at 2700, 4000, 6500 and 10000 K.
    <span data-k="Device">CPU, denoised</span>
    <span data-k="Author">Poly Haven</span>
    <span data-k="Licence">CC0</span>
    <span data-k="Source">"Tea Set 01" from [Poly Haven](https://polyhaven.com/a/tea_set_01)</span>
    <span data-k="About">On a generated backdrop</span>
  </figcaption>
</figure>

## Outputs

| Output | Colour |
| --- | --- |
| EXR (CLI, C++, Python) | Linear, in the working space (or the output space), with `oiio:ColorSpace` and, for common primaries, `chromaticities` |
| 8-bit files (CLI, C++, Python) | Through the display and view, clamped to [0, 1], then dithered (`oiio:dither=0` turns it off; [Product settings](hydra.md#product-settings)) |
| Radiance files (`.hdr`) | As 8-bit files, without the dither |
| C++ and Python images | Linear RGBA in the working space. Use `prism::io::ToDisplay` or `result.to_display()` for display values |
| Hydra colour AOV | Linear, in the output space. The host applies the view |

### Output space

A Hydra host cannot tell the delegate which colour space it expects. Most hosts expect linear Rec.709, the default.

If a host renders in ACEScg but expects linear Rec.709, set:

```
prism:color:workingSpace = acescg
prism:color:outputSpace = lin_rec709
```

- Empty or `working` means the working space. Other values are scene-linear OCIO names.
- The setting converts `color`, `denoised` and the light AOVs. Data AOVs do not change.
- Colours outside the output gamut become negative in float AOVs and are clamped in 8-bit AOVs.
- A change restarts the accumulation but does not rebuild the scene.
- `GetRenderSetting("prism:color:aovColorSpace")` returns the resolved space. The render stats `prismOutputColorSpace` and `prismWorkingColorSpace` report both.

The CLI, C++ and Python write EXR images in the same way: `--output-space`, `ColorOptions::outputSpace` (`ColorOptions.output_space`) and the `prism:color:outputSpace` attribute of a `RenderSettings` prim convert the colour, denoised and light layers to the output space and tag the file with it. Data layers do not change. 8-bit files are encoded from the working space through the view, whatever the output space is. A name that is not a scene-linear space of the config is an error.

### Exposure

`--exposure STOPS`, `RenderSettings::exposure` (`RenderSettings.exposure`) and `prism:color:exposure` scale the colour, the denoised colour and the radiance AOVs by 2^STOPS, on top of the camera's own exposure. The albedo does not scale.

### Failures never reach the host

If the config or working space cannot be used, the delegate warns and tries in order: the built-in config with the same working space, the built-in defaults, and pass-through.

Pass-through uses no OCIO config. It converts only sRGB and gamma 2.2 Rec.709 inputs, and warns once for each other colour space. `PRISM_COLOR_PASS_THROUGH=1` forces it for tests.

The CLI stops with an error when a config you name does not load.

## usdview

The launchers set `OCIO` if it is unset and start usdview with the `openColorIO` colour correction and the `Un-tone-mapped` view. Change them under **Display > Color Management**.

With your own `OCIO`, usdview starts on the default view of that config. If OpenUSD cannot display it (see the known problem below), usdview starts on another view of the same display, and says so: on `Un-tone-mapped` if the config has it, else on the first view that OpenUSD can display and that is neither data nor a log encoding. Without such a view it starts in the `sRGB` mode; with `PRISM_USDVIEW_COLOR_CORRECTION=saved` it keeps the saved mode and only warns that the viewport may be black. `PRISM_USDVIEW_OCIO_VIEW=default` keeps the config's view.

The plugin finds this out with `PyOpenColorIO`. Without it, as in the Linux packages, it reads only the name or the text of the config:

- A built-in config (`ocio://`) with ACES 1.x keeps its default view. Every other one starts on `Un-tone-mapped`.
- A config file that names a lookup table (`FileTransform`) or an ACES 2.0 output transform starts in the `sRGB` mode. So does an `.ocioz` archive. This also happens when only an input colour space uses the table and the default view would display: set `PRISM_USDVIEW_OCIO_VIEW=default` then.
- Any other config file keeps its default view.

| Mode | Result |
| --- | --- |
| `openColorIO` | The config's display and view |
| `sRGB` | The sRGB curve without tone mapping. Correct for a linear Rec.709 output space only |

PrismRT's usdview plugin (`prismUsdview`) sets usdview's input colour space to the delegate's output space.

`PRISM_USDVIEW_COLOR_CORRECTION`, `PRISM_USDVIEW_OCIO_DISPLAY` and `PRISM_USDVIEW_OCIO_VIEW` select the mode, display and view at start. Without them, as in a `usdview` not started by a launcher, usdview keeps its saved mode and view. See [Launcher variables](hydra.md#launcher-variables).

Known problem: **ACES 2.0 views display wrongly in usdview and usdrecord** with OpenUSD 26.08 and 26.11.1, for every renderer: black on Windows and Linux, darker on macOS. OpenUSD's colour correction cannot display views that use lookup textures. The images PrismRT writes are not affected. PrismRT Viewer is not affected either: it shows the view that a file stores (`prism:color:view`), ACES 2.0 included, as the command line does. The [FAQ](site/faq.md#why-does-usdview-look-wrong-with-an-aces-20-view) has the alternatives. usdrecord has no view option: to use another view with `usdrecord --colorCorrectionMode openColorIO`, set `OCIO_ACTIVE_VIEWS`, for example to `Un-tone-mapped`.

usdview's OCIO menu needs `PyOpenColorIO`. Import `pxr` before it, so that both use the same OpenColorIO library.
