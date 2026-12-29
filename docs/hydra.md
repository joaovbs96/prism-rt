# Hydra render delegate

PrismRT is a Hydra render delegate (hdPrism). It renders in usdview and usdrecord, and loads into other Hydra applications whose OpenUSD matches ([Other Hydra hosts](#other-hydra-hosts)). The PrismRT package includes usdview and an hdPrism built for it. This page covers usdview, batch renders from `RenderSettings` prims, and the AOVs.

## Open a scene in usdview

| From | Windows | macOS and Linux |
| --- | --- | --- |
| A release package | `.\usdview.bat scene.usda` | `./usdview.sh scene.usda` |
| A [source build](building.md) | `.\run_usdview.ps1 scene.usda --renderer PrismRT` | `./run_usdview.sh scene.usda --renderer PrismRT` |

Without a scene, the package opens the Cornell box. On Windows you can also drop a file on `usdview.bat`.

The packaged usdview opens USD files, and pbrt-v4 and Mitsuba 3 scenes through the included [scene plugins](scene_plugins.md). Render [glTF](gltf.md) and [OBJ](obj.md) files from the [command line](site/cli.md), C++ or Python.

To select PrismRT in a running usdview, use the viewport's **Renderer** menu.

### Status

The heads-up display (**Display > Heads-Up Display**) shows:

- `Device`: the device in use, and the reason if it is not the one you chose.
- `Status`: what the scene is waiting for, such as compiling materials.
- `Samples` and `State`: the progress, and `refining` or `converged`.

The first render of a scene compiles its materials and takes longer. While a GPU prepares, the CPU renders a preview. While you move the camera, the viewport shows quick [previews](previews.md).

### Settings

**Renderer > Hydra Settings > More...** shows the everyday settings, such as the samples, the device, denoising, the backdrop and the exposure. usdview lists the delegate's settings in one form without a scroll bar, so the usdview launchers set `PRISM_HYDRA_SETTINGS=basic`, which limits the delegate's list to the everyday settings; without it the delegate lists every setting, as other Hydra hosts see it. **Prism > Render Settings...** shows every setting: one tab per group, a search box across all groups, a list of choices for the settings that have them and a **Default** button per setting. A change applies as it is made, and like one made in usdview's own dialog it takes precedence over the scene's `RenderSettings` prim. The window is available while PrismRT renders the viewport. [Render settings](hydra_settings.md) describes every setting. Useful ones are:

| Setting | Use |
| --- | --- |
| Device | CPU, Vulkan or Metal |
| Sampling: Samples | The maximum samples per pixel |
| Sampling: Adaptive sampling threshold | The noise level at which a pixel stops; 0 is off |
| Denoise: Denoise the displayed colour | The [denoiser](denoising.md), on by default |

To choose the device before usdview starts, set `PRISM_DEVICE`.

When it opens a file, usdview applies the `prism:*` settings of the `RenderSettings` prim that the stage's `renderSettingsPrimPath` names. To apply another one, right-click it in the prim browser and choose **Set As Active Render Settings**.

### Lights

usdview's default dome light, which the PrismRT usdview launchers turn on, lights every scene, as it does with every renderer: it adds to the stage's own lights and dome lights, and emissive geometry does not turn it off ([Default dome](site/usd_support.md#default-dome)). **Lights > Enable Default Dome Light** turns it off. `prism_hydra_render` acts as a host that supplies this dome, and applies it to every scene, lit or not; `--default-dome false` turns it off.

**Prism > Environment...** lights the scene with an HDR image of your choice. It writes a dome light to the session layer only, never to your files. The default dome is off while that light is on; **Off** in the dialog brings your setting back, and usdview never saves the temporary state.

### Colour

The launchers start usdview with the OpenColorIO colour correction and the `Un-tone-mapped` view. Change the mode in **Display > Color Management**. With OpenUSD 26.11.1, as with 26.08, usdview displays the ACES 2.0 views wrongly: black on Windows and Linux, darker on macOS. See [Colour management](color_management.md#usdview).

### AOVs and picking

- **Renderer > Hydra AOVs** shows another AOV in the viewport: `color`, `primId`, `depth`, `normal`, `Neye` or `primvars:st`. usdview lists only these. The [other AOVs](#aovs) come from [render products](#example-several-aovs-in-one-exr) and the [AOV list of PrismRT Viewer](viewer.md#aovs).
- Click to select a prim. Prim, instance and face picking work; edge, vertex and deep picking do not.

### Skinned meshes

OpenUSD skins the points of a mesh for Hydra, and removes its authored normals, which would otherwise be those of the bind pose. A mesh with `subdivisionScheme = "none"` then has no normals and renders faceted, in PrismRT as in Storm. Subdivided meshes are not affected.

Set `USDSKELIMAGING_ENABLE_NORMAL_COMPUTATIONS=1` before the application starts to have OpenUSD skin the normals too. It is a setting of OpenUSD, since 26.03, for every renderer, off by default. PrismRT and its launchers do not change it. The normals then match those of the command line, C++ and Python, which always skin them ([Skinned normals](site/usd_support.md#skinned-normals)), except for:

- Indexed normals (`primvars:normals` with indices). OpenUSD 26.11 does not skin them, and the mesh stays faceted.
- Normals per face or for the whole mesh, when the joint weights are per point. OpenUSD 26.11 warns and leaves them in the bind pose, so the shading is wrong; without the setting the mesh is faceted.
- Motion blur. The normals stay at the frame time while the points move.

### Launcher variables

Set these before you start usdview. usdview saves its colour correction mode and the default dome light toggle between sessions; PrismRT's usdview plugin (`prismUsdview`) changes them at start-up only when a variable below names a state, which the usdview launchers (`run_usdview`, the packages' `usdview`) do. A `usdview` started another way, with the plugin on its plug-in path, keeps its saved state, whatever the renderer.

| Variable | Default | Effect |
| --- | --- | --- |
| `PRISM_DEVICE` | `auto` | `auto`, `cpu`, `vulkan` or `metal` |
| `PRISM_HYDRA_SETTINGS` | `all` (`basic` in the usdview launchers) | The settings the delegate lists to Hydra hosts: `all` lists every setting, `basic` only the everyday ones. Case is ignored; another value is warned about once and means `all`. Every setting works by its key either way, and `prism:device:settingDescriptors` always lists them all |
| `PRISM_HYDRA_NATIVE_TASKS` | `0` (`1` in the usdview launchers) | `1` runs PrismRT's own presentation, pick and selection tasks in place of the host's stock Hydra tasks, `0` keeps the host's. The default of `prism:hydra:nativeTasks`: a host's own setting takes precedence |
| `PRISM_HYDRA_GPU_PRESENTATION` | `1` | `1` copies the previews of a moving camera into the viewport on the graphics card where it can, `0` always through host memory. The default of `prism:hydra:gpuPresentation`: a host's own setting takes precedence |
| `PRISM_USDVIEW_DEFAULT_DOME_LIGHT` | `on` in the usdview launchers, else unset | `on` or `off` starts with the default dome on or off. Unset or `saved` keeps the last setting of usdview |
| `PRISM_USDVIEW_COLOR_CORRECTION` | `openColorIO` in the usdview launchers, else unset | Colour correction mode at start: `openColorIO` (`sRGB` when `OCIO` is not set), `sRGB` or `disabled`. Unset or `saved` keeps the last mode of usdview |
| `PRISM_USDVIEW_OCIO_VIEW` | `Un-tone-mapped` when `OCIO` is not set, else the config's default view, or [another one](color_management.md#usdview) when OpenUSD cannot display it | OpenColorIO view. `default` selects the default view of the config |
| `PRISM_USDVIEW_OCIO_DISPLAY` | `sRGB - Display` | OpenColorIO display |
| `PRISM_USDVIEW_ENVIRONMENT_DIR` | | Folders whose HDR images **Prism > Environment...** offers |

## usdrecord

In a source build, load `prism_env.ps1` or `prism_env.sh`, then:

```sh
usdrecord --renderer PrismRT --camera /World/Camera --imageWidth 1280 scene.usda out.png
```

The packages do not include usdrecord. Its defaults differ from the `PrismRT` command:

| usdrecord | To change it |
| --- | --- |
| Adds a light at the camera | `--disableCameraLight` |
| Hides dome lights from the camera | `--enableDomeLightVisibility` |
| Applies the sRGB curve to the image | `--colorCorrectionMode disabled` |
| Renders up to 2048 samples per pixel and prints no progress, so a large image can seem to hang | A lower `prism:sampling:samples` on a `RenderSettings` prim, selected with `--renderSettingsPrimPath` |
| Uses the stage's render settings | `--renderSettingsPrimPath`, `--sessionLayer` |

<figure class="pr-compare" markdown="span">
  ![The Cornell box from usdrecord, lit from the front by its camera light](images/guides/usdrecord_camera_light.jpg){ loading=lazy width="1280" height="1280" data-label="default" }
  ![The same box with --disableCameraLight, lit only by its ceiling light](images/guides/usdrecord_no_camera_light.jpg){ loading=lazy width="1280" height="1280" data-label="--disableCameraLight" }
  <figcaption markdown="span">The Cornell box of `assets/scenes`, recorded by usdrecord with PrismRT on the CPU, 2048 samples per pixel, not denoised, 1280 x 1280. The camera light flattens the shadows.</figcaption>
</figure>

In a source build, if `run_usdview` stops with `No module named 'PySide6'`, point it at the Python that OpenUSD was built with: `PRISM_PYTHON` names the interpreter (`run_usdview.sh`), `PRISM_PYTHON_ROOT` its folder (both scripts).

## Render settings and products

The `PrismRT` command and the batch tool `prism_hydra_render` (a test tool of source builds, in the build's output folder; the packages do not include it) render the products of a USD `RenderSettings` prim:

```powershell
PrismRT --scene tests/hydra/fixtures/render_products.usda --output-dir build/products
```

The active prim is the stage's `renderSettingsPrimPath`, or the one you pass with `--render-settings`. The command writes every `RenderProduct` to its `productName`, relative to `--output-dir`. An absolute `productName`, or one with `..`, is written where it points, outside `--output-dir`: check the product names of scenes from others before rendering them. With `--output` or a camera option it writes one image instead and takes the other values from the prim.

### Example: several AOVs in one EXR

This file adds render settings to a scene without changing it. Save it as `aovs.usda` beside `scene.usda`, and put the path of your camera in it:

```usda
#usda 1.0
(
    subLayers = [@./scene.usda@]
    renderSettingsPrimPath = "/Render/Settings"
)

def Scope "Render"
{
    def RenderSettings "Settings"
    {
        rel camera = </World/Camera>
        uniform int2 resolution = (1280, 720)
        rel products = </Render/Image>
        int prism:sampling:samples = 256
    }

    def RenderProduct "Image"
    {
        token productName = "render.exr"
        rel orderedVars = [</Render/Color>, </Render/Albedo>, </Render/Depth>]
    }

    def RenderVar "Color"
    {
        uniform string sourceName = "color"
    }

    def RenderVar "Albedo"
    {
        uniform string sourceName = "albedo"
    }

    def RenderVar "Depth"
    {
        uniform string sourceName = "cameraDepth"
    }
}
```

```sh
PrismRT --scene aovs.usda --output-dir renders
```

`renders/render.exr` has the channels `R`, `G`, `B`, `Albedo.R`, `Albedo.G`, `Albedo.B` and `Depth.Z`. [AOVs](#aovs) lists the values of `sourceName`.

### Which attributes apply

| Attribute | usdview | `PrismRT` and `prism_hydra_render` |
| --- | --- | --- |
| `prism:*` | Yes | Yes; options take precedence |
| `materialBindingPurposes` | Yes | Yes |
| `camera`, `resolution`, `pixelAspectRatio`, `aspectRatioConformPolicy` | usdview's own camera and viewport replace them | Yes; options take precedence |
| `dataWindowNDC` | usdview's own | Yes; `--data-window` replaces it. A window reaching outside the image (overscan) renders only the part inside, with a warning |
| `includedPurposes` | usdview's own display purposes | Yes |
| `products` | No | Yes |
| `disableMotionBlur` | Yes | Yes |
| `renderingColorSpace` | Yes | Yes |
| `disableDepthOfField` | No | No, with a warning |
| `instantaneousShutter` | No | No |

The C++ SDK and Python never apply a `RenderSettings` prim on their own: `prism::usd::Load` and `prism.usd.load` ignore it. `prism::usd::ResolveRenderSettings` and `prism.usd.resolve_render_settings` return what the command line applies from the prim (the view, products, purposes, `renderingColorSpace` and `prism:*` settings), and `ApplyTo` / `apply_to` writes it into the SDK's options. The command line uses the same resolver, so a file renders the same way through all three. See [Render settings of a USD file](sdk.md#render-settings-of-a-usd-file).

**Precedence inside a Hydra host.** A `prism:*` setting that the host sets (`SetRenderSetting`, for example from usdview's renderer settings panel) takes precedence over the same setting on the active `RenderSettings` prim. It stays in effect when the prim changes, when the scene is updated or re-synced, and when another prim becomes active. A setting the host has not set follows the prim, then the environment variable, then the default. The defaults of `prism:denoise:enabled` and `prism:preview:mode` depend on Hydra's `enableInteractive` setting: denoising on and filtered previews in an interactive host, denoising off and path-traced previews in a batch one, which has no preview anyway ([Denoise](hydra_settings.md#denoise-prismdenoise), [Preview](hydra_settings.md#preview-prismpreview)). Hydra has no "reset to default" call: a host unsets a setting by passing an empty `VtValue`, after which the setting follows the prim again. A host value equal to the setting's current value changes nothing (usdview's Apply sends every widget); a changed value, the default included, is explicit. Framing (camera, resolution, data window, purposes) is not a `prism:*` setting and stays with the host, as the table shows.

### Output files

- **EXR** files hold every `RenderVar` as a layer of linear floats. `bool prism:output:exrMultiPart = true` on the product writes one part per var.
- **Float TIFF** (the default for `.tif`, or `oiio:BitsPerSample=32`) holds only the colour, scene-linear like EXR, without the view.
- **PNG, JPEG, other 8-bit and 16-bit integer** files (`oiio:BitsPerSample=16` for PNG and TIFF) hold only the colour, encoded with the display and view. Float outputs are never viewed; integer outputs always are.
- A data window writes only its pixels. An EXR also records the full image size. The colour matches the full render within the noise.
- The colour is RGB. A var of type `color4f` adds alpha: 0 where the camera sees no surface and no dome, and less than 1 on glass in front of such a [transparent background](hydra_settings.md#transparent-background).
- A var that PrismRT does not support is skipped with a warning.

### Product settings

| Attribute (on the `RenderProduct`) | Default | `PrismRT` option | Effect |
| --- | --- | --- | --- |
| `prism:output:exrMultiPart` | false | | An EXR with a part per var instead of one part with every layer |
| `string[] prism:output:oiioAttributes` | none | `--output-oiio-attrib NAME=VALUE` (repeatable) | OpenImageIO attributes of the file, as `"name=value"` strings |

An attribute is `name=value`, split at the first `=`. The value is an integer if all of it parses as one, else a float if all of it parses as a number, else a string. An empty name is an error (a warning for the product attribute, which skips that entry). The options apply to `--output` and to every product, and replace a product's attribute of the same name; attributes of other names merge.

```
string[] prism:output:oiioAttributes = ["compression=dwaa:45", "oiio:dither=0"]
```

Names follow [OpenImageIO's format documentation](https://openimageio.readthedocs.io/en/latest/builtinplugins.html). A format ignores the attributes it does not use. The colour space tags (`oiio:ColorSpace`, `chromaticities`), `oiio:UnassociatedAlpha`, `oiio:subimagename` and `DateTime` are PrismRT's own: a value for one is ignored with a warning. The SDK (`WriteOptions::oiioAttributes`) and Python (`oiio_attributes`) take the same attributes and have the same defaults.

| Format | Attributes |
| --- | --- |
| EXR | `compression`: `zip` (default), `zips`, `piz`, `dwaa:45`, `dwab`, `none` |
| JPEG | `compression=jpeg:90` (quality 1 to 100), `jpeg:subsampling=4:4:4` (`4:2:0`, `4:2:2`, `4:1:1`) |
| PNG | `png:compressionLevel` (0 to 9) |
| 8-bit files | `oiio:dither` |

PNG, JPEG and other 8-bit colour outputs are dithered by default (`oiio:dither=1`), which hides banding in smooth gradients. The dither is deterministic: the same image gives the same file. `oiio:dither=0` turns it off. Data layers (ids, masks, depth, normals) are never dithered.

## AOVs

| `sourceName` | Contents | EXR channels |
| --- | --- | --- |
| `color`, `Ci`, `C` | Colour | `R G B` for the first; `<var>.R/G/B` for others |
| `denoised` | [Denoised](denoising.md) colour | `<var>.R/G/B` |
| `albedo` | Surface colour, also through mirrors and clear glass | `<var>.R/G/B` |
| `diffuse`, `specular`, `emission` | Parts of the colour: see [Light AOVs](#light-aovs) | `<var>.R/G/B` |
| `cameraDepth` | Distance along the view axis | `<var>.Z` |
| `depth` | Normalised device depth, 0 to 1 | `<var>.Z` |
| `normal`, `Neye` | Normal in world or eye space | `<var>.X/Y/Z` |
| `Pworld` or `P`, `Peye` | Position in world or eye space | `<var>.X/Y/Z` |
| `primvars:st`, or `st` with `sourceType` `primvar` | Texture coordinates | `<var>.U/V` |
| `primId`, `instanceId`, `elementId` | Ids of the prim, instance and face | `<var>.id` |

`<var>` is the name of the `RenderVar` prim. Depth, normal, position, texture coordinate and id AOVs are exact values at the pixel centre, without anti-aliasing: the [pixel filter](hydra_settings.md#pixel-filter) does not apply to them. Spheres and curves have no faces, so their `elementId` is -1. `primId` holds the Hydra render index's prim ids, which name no USD prim by themselves and depend on the order in which the host adds prims; `instanceId` holds Hydra's instance index.

<figure class="pr-compare" markdown="span">
  ![A bathroom, the denoised colour](images/guides/hydra_aov_color.jpg){ loading=lazy data-label="denoised" }
  ![The albedo AOV](images/guides/hydra_aov_albedo.jpg){ loading=lazy data-label="albedo" }
  ![The normal AOV, world space](images/guides/hydra_aov_normal.jpg){ loading=lazy data-label="normal" }
  ![The cameraDepth AOV, near surfaces bright](images/guides/hydra_aov_depth.jpg){ loading=lazy data-label="cameraDepth" }
  ![The primId AOV, one colour per prim](images/guides/hydra_aov_primid.jpg){ loading=lazy data-label="primId" }
  <figcaption markdown="span">Five AOVs of one render, from one EXR product. For display, the normal is shown as 0.5 + 0.5n, the depth is inverted and scaled to the visible range, and each prim id has a random colour.
    <span data-k="Device">Vulkan, 1024 samples per pixel</span>
    <span data-k="Author">nacimus</span>
    <span data-k="Licence">[CC BY 3.0](https://creativecommons.org/licenses/by/3.0/)</span>
    <span data-k="Source">"Salle de bain" ([source](https://blendswap.com/blends/view/73937)), via [Benedikt Bitterli's rendering resources](https://benedikt-bitterli.me/resources/), as a Mitsuba scene</span>
  </figcaption>
</figure>

Of the light path expressions, only the beauty (`C.*`) is supported. Use the light AOVs for the others.

### Light AOVs

These AOVs split the colour by the first surface that each path hits. `diffuse + specular + emission` equals the colour.

<figure class="pr-compare" markdown="span">
  ![A bathroom, the colour AOV](images/guides/light_aov_color.jpg){ loading=lazy data-label="color" }
  ![The diffuse AOV](images/guides/light_aov_diffuse.jpg){ loading=lazy data-label="diffuse" }
  ![The specular AOV](images/guides/light_aov_specular.jpg){ loading=lazy data-label="specular" }
  ![The emission AOV: only the window](images/guides/light_aov_emission.jpg){ loading=lazy data-label="emission" }
  <figcaption markdown="span">The four AOVs of one render, from one EXR product.
    <span data-k="Device">Vulkan, 1024 samples per pixel, not denoised</span>
    <span data-k="Author">nacimus</span>
    <span data-k="Licence">[CC BY 3.0](https://creativecommons.org/licenses/by/3.0/)</span>
    <span data-k="Source">"Salle de bain" ([source](https://blendswap.com/blends/view/73937)), via [Benedikt Bitterli's rendering resources](https://benedikt-bitterli.me/resources/), as a Mitsuba scene</span>
  </figcaption>
</figure>

| AOV | Light |
| --- | --- |
| `emission` | Emissive surfaces, lights and domes seen directly |
| `diffuse` | Scattered by the diffuse part of the first surface, including subsurface scattering |
| `specular` | The rest: reflections, glass and metals |

`albedo` is the reflectance of the first diffuse or rough surface, and 0 where the path hits none.

### Material AOVs

A host that binds the AOV `shader:<name>` gets a value of the materials, such as `shader:base_color`, `shader:specular_roughness` or, by the path of a MaterialX element, `shader:NG/Mul/in2`. `shader:` is OpenUSD's prefix for shading values (`HdAovTokensMakeShader`). The names and the values are those of the command line's [`--material-aov`](hydra_settings.md#material-aovs), which writes them to files: a `RenderVar` cannot select them.

- The inputs' names depend on the surface shader: the base colour is `base_color` in OpenPBR, Standard Surface and glTF PBR and `diffuseColor` in UsdPreviewSurface, the roughness `specular_roughness` in the first two and `roughness` in the others. An input that the material does not set has its default value.
- The AOV has three 32-bit floats. A value of one float is in all three.
- Pixels are 0 where nothing has the value: the background and materials without that name. A warning says when no material of the scene has it.
- A value that cannot be computed is NaN on its material, and a warning names the material.
- The render waits while values compile, and the other AOVs bound with them wait too: at the first render with a name, and after an edit of a material, whose values alone compile again. A material that changes faster than its values compile shows no new image. A later switch back to a name compiles nothing, and the materials themselves never compile again for an AOV.
- On many `Sphere` prims, a value read from the object's own space, such as a position, can be wrong where the material does not read that space itself.

## Other Hydra hosts

hdPrism uses only Hydra's render delegate API, so any Hydra application can use it. It is a compiled plugin, though: it loads only into an application whose OpenUSD has the same version and a compatible build (ABI), such as the same compiler runtime, Python and namespace. The packaged hdPrism is built against stock OpenUSD 26.11.1. Applications that ship their own OpenUSD build, such as DCC applications, need an hdPrism [built from source](building.md) against that OpenUSD.

An application loads hdPrism from its plugin folder through `PXR_PLUGINPATH_NAME`. The folder also holds hdPrismImaging, a small library that links only OpenUSD and gives Hydra the colour spaces of lights and MaterialX documents ([Colour-space adapters](hydra_internals.md#colour-space-adapters)). [Third-party hosts](hydra_internals.md#third-party-hosts) describes what the delegate expects from a host.

The materials also need the MaterialX libraries and the MDL SDK. Without them hdPrism loads and renders, but every material is magenta. Set these variables before the application loads hdPrism:

| Variable | Folder in the PrismRT package |
| --- | --- |
| `PXR_PLUGINPATH_NAME` | `lib/usd/plugins/prism/resources` |
| `PRISM_MATERIALX_LIBRARY_PATH` | `materialx/libraries` |
| `PRISM_MATERIALX_MDL` | `materialx/libraries/mdl` |
| `MDL_SDK_ROOT` | `mdl` |

`env_setup.bat` and `env_setup.sh` in the package show everything that its launchers set, such as the folders of the DLLs on Windows. In a source build, `prism_env.ps1` and `prism_env.sh` set these variables.

A host that saves images once the render converges should first check the `renderError` and `snapshotError` render statistics: a converged render can be a failed one, whose AOVs are then empty. The `displayedFrameCurrent` statistic says whether the image on show is of the current scene and camera. See [Converged images](hydra_internals.md#converged-images).

The previews of a moving camera stay on the graphics card in hosts that draw with OpenGL (Windows and Linux) or Metal (macOS) on the card that renders, also with Hydra's stock tasks. A program with its own drawing asks for them: see [For a program with its own viewport](hydra_internals.md#for-a-program-with-its-own-viewport).

A host that wants to draw only when there is something new to show reads the `imageRevision` statistic. See [Skipping an `Execute`](hydra_internals.md#skipping-an-execute).

Hosts other than usdview get whole-prim selection highlights for instances, unless they supply complete selection data.

With denoising on (the default), the `color` AOV that a host reads is the denoised colour, and the statistic `denoisedSamples` says how many passes it stands for ([Denoising](denoising.md#in-a-viewport)). `prism:hydra:nativeTasks` chooses between PrismRT's own tasks for the viewport image, picking and selection, and the host's stock Hydra tasks. A host keeps its stock tasks by default; the usdview launchers turn PrismRT's tasks on (`PRISM_HYDRA_NATIVE_TASKS=1`) because OpenUSD's stock selection highlight cannot show single instances: `HdxSelectionTracker` encodes an instance selection with the code 4 and `HdxColorizeSelectionTask` decodes it as 3 ([Render settings](hydra_settings.md#hydra-prismhydra)).

## Known limitations

- `BasisCurves` render as round tubes on every device. `NurbsCurves` and points are not rendered. Volume prims (UsdVol, OpenVDB) render under their MaterialX volume material, or from their `density` field with the default volume, on every device; an edit of a volume, its field or its material rebuilds the scene ([Volumes](volumes.md)). Media inside closed meshes do render. See [USD support](site/usd_support.md).
- If the GPU device is lost during a render on the automatic device, the render starts again on the CPU ([Devices](devices.md#fallback-to-the-cpu)). Other GPU failures during a render stop it with the warning `PrismRT: the render failed: <reason>`.
- The extra clip planes of a camera are ignored.
- The Linux package has empty OpenColorIO menus in usdview. Use the [launcher variables](#launcher-variables).
- On Windows, OpenUSD in a host whose code page is not UTF-8 finds neither plugins in a `PXR_PLUGINPATH_NAME` folder with non-ASCII characters nor `.mtlx` files that a stage references in such a folder. The packaged usdview has no such limit.
