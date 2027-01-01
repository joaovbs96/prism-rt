# Upgrading from 1.0

What can behave differently after you move from 1.0 to 1.1, and how to get the old behaviour back. No command-line option, render setting or render statistic was removed or renamed.

## Check these first

| You | Read |
| --- | --- |
| Use usdview or another Hydra host | [Hydra hosts](#hydra-hosts) |
| Run batch renders through Hydra, such as usdrecord | [Batch renders](#batch-renders) |
| Compare images against 1.0 renders | [Images that change](#images-that-change) |
| Build against the C++ SDK | [C++ SDK](#c-sdk) |
| Run the command line with hidden domes, or check its exit status in scripts | [Command line](#command-line) |
| Render with a software Vulkan driver, or a scene with thousands of lights | [Render devices](#render-devices) |
| Render the sample scenes of a package from a script | [Sample scenes](#sample-scenes) |
| Download the Linux command-line package | [Linux command-line package](#linux-command-line-package) |
| Build from source, or load hdPrism in your own application | [Versions](#versions) |

## Hydra hosts

| 1.1 does this | To get the 1.0 behaviour |
| --- | --- |
| A host that creates the renderer from a scene index, such as a `UsdImagingGLEngine` application, keeps its own Hydra tasks. `prism:hydra:nativeTasks` defaults to false. The usdview launchers still turn PrismRT's tasks on | Set `prism:hydra:nativeTasks` to true in the host, or `PRISM_HYDRA_NATIVE_TASKS=1` before it starts |
| Hosts that run the stock pick and selection tasks can now pick meshes, spheres and curves, and their instances. The `primId` AOV holds the render index's prim ids | No switch. Read ids as Hydra defines them |
| usdview keeps its saved colour correction mode and **Enable Default Dome Light** toggle. The launchers (`run_usdview`, `usdview.bat`, `usdview.sh`) still start with OpenColorIO and the dome on | For a `usdview` started another way, set `PRISM_USDVIEW_COLOR_CORRECTION=openColorIO` and `PRISM_USDVIEW_DEFAULT_DOME_LIGHT=on` |
| usdview's default dome lights every scene, also one with emissive geometry or its own lights | Turn off **Lights > Enable Default Dome Light** |
| The preview while the camera moves is `filtered` | Set `prism:preview:mode` to `pathTraced` |
| The full render starts 30 ms after a camera move, and its tiles show as they finish | Set `prism:preview:refinementDelayMs` to 100. For filtered previews, `prism:preview:holdMs` 500 replaces them whole after at most half a second |
| On Windows, the host thread that runs the render pass is one step above normal priority while an interactive render refines | Set `prism:hydra:hostThreadPriority` to `normal` |
| The render keeps its working storage between camera moves | Set `prism:hydra:keepPassScratch` to false |
| A host that reads the `color` AOV sees finished tiles during a pass | No switch. Final images are the same |

[Render settings](../hydra_settings.md) describes each setting. [Launcher variables](../hydra.md#launcher-variables) describes the usdview variables.

The `renderError` statistic is now empty as soon as you move the camera or edit the scene. `IsConverged()` is true only for an image of the current scene and camera, or when no such image can come ([Converged images](../hydra_internals.md#converged-images)).

If you copy the plugin folder by hand, copy the new `hdPrismImaging` library too.

## Batch renders

A host that sets Hydra's `enableInteractive` to false, such as usdrecord, now gets the raw colour: the same image as the command line, C++ and Python. It also gets no preview.

To get the denoised colour as before, set `prism:denoise:enabled` on a `RenderSettings` prim or in the host:

```usda
def RenderSettings "Final" {
    bool prism:denoise:enabled = true
}
```

## Command line

With `--dome-camera-visibility false`, `--output` now writes an alpha channel. A format without alpha keeps the image over black, with a warning.

A USD material whose surface shader PrismRT does not know now counts as failed: the object is magenta, the message names the material and the shader, and the exit status is 1. The image is still written, unless you pass `--strict`. 1.0 rendered the object in its `displayColor` with exit status 0. Correct the shader's `info:id`, or remove the material binding to get the `displayColor` back. C++, Python and Hydra also show magenta.

A `--display` or `--view` that the OpenColorIO config does not have now stops the run with exit status 1. 1.0 warned and used the default. A name from the scene's render settings still only warns.

`--strict`, C++ `SceneOptions::strict` and Python `strict=True` now also stop at a volume whose `.vdb` file is missing. Without them, the image is written without the volume, with a warning.

## Render devices

| 1.1 does this | To get the 1.0 behaviour |
| --- | --- |
| `auto` does not take a software Vulkan driver, such as Mesa's lavapipe. It renders on the CPU device, with a warning | Name the device: `--device vulkan`, `device="vulkan"` or `PRISM_DEVICE=vulkan` |
| A scene with more than 8,000 lights (at the default maximum depth) renders on the CPU, or stops with an error when you named the GPU device. Domes and emissive geometry do not count | `PRISM_GPU_MAX_LIGHTS=0` removes the limit. A slow GPU can then lose its device ([details](../devices.md#time-limits)) |
| Vulkan loads the textures of a scene before the render: at the mip levels that the camera needs, or whole in viewports when they fit the GPU texture budget. 1.0 loaded them as rays asked for them, so a viewport of a scene that fits now uses more GPU memory | A smaller budget: `--gpu-texture-budget-mib`, `prism:materials:gpuTextureBudgetMiB` |

These environment variables tuned the loading of 1.0 and no longer do anything: `PRISM_GPU_STREAMING_FEEDBACK`, `PRISM_GPU_STREAMING_FEEDBACK_STRIDE`, `PRISM_GPU_STREAMING_LOD_MARGIN`, `PRISM_GPU_STREAMING_RESTART_SAMPLES`, `PRISM_GPU_STREAMING_SETTLE_MIN_ROUNDS`, `PRISM_GPU_STREAMING_SETTLE_ROUNDS`, `PRISM_GPU_STREAMING_SETTLE_SECONDS`, `PRISM_GPU_STREAMING_TAIL` and `PRISM_GPU_STREAMING_THRESHOLD`. You can remove them from your scripts.

## Linux command-line package

A release no longer has `prismrt-<version>-linux-x86_64-cli.tar.gz`. Use one of these instead:

- `pip install prismrt`: its `prismrt` command is the same command line ([The `prismrt` command](../python.md#the-prismrt-command)).
- `prismrt-<version>-linux-x86_64.tar.gz`: `prism_render.sh` runs the command line, also on a machine without OpenGL, X11 or a Vulkan loader.

## Sample scenes

Each sample scene in a package now has a folder of its own: `bin/assets/scenes/CornellBox.usda` is now `bin/assets/scenes/CornellBox/CornellBox.usda`, and the same for InOneWeekend and QuadTest. Change these paths in your scripts.

## Package launchers

The launchers of the packages now pass your `PRISM_*` variables on. 1.0 cleared all but a few. If you set such a variable for the whole system, it also applies to the package from now on. The launchers still clear the ones that [name a part of an installation](../environment.md#in-the-packages).

## Images that change

| What changes | Why | To get the 1.0 image |
| --- | --- | --- |
| Every image is slightly softer | The samples of a pixel follow a Blackman-Harris filter 3 pixels wide, which smooths slanted edges and thin lines such as hair | The `box` filter: `--pixel-filter box`, `prism:sampling:pixelFilter = "box"`, `PRISM_PIXEL_FILTER=box`, `RenderSettings::pixelFilter = PixelFilter::Box` in C++ or `pixel_filter="box"` in Python ([details](../hydra_settings.md#pixel-filter)) |
| Scenes with `BasisCurves` or `Volume` prims now show them | 1.0 did not render curves and volumes | Hide the prims (`visibility = "invisible"`) |
| Normal maps and anisotropic reflections on USD meshes are smoother | Tangents are averaged over the faces around a vertex | In Hydra, set `prism:geometry:sharedTangents` to `off` |
| Glass is see-through in the alpha where the background is transparent: the dome is hidden from the camera, or there is none | 1.0 gave glass an alpha of 1, with the dome behind it in the colour | An output without alpha: a JPEG, or a render product whose colour var is `color3f`. In C++ and Python: no switch ([details](../hydra_settings.md#transparent-background)) |
| A displacing material on a GeomSubset moves the faces of that subset | 1.0 displaced with the mesh's own material only, and moved every face | No switch |
| Skinned meshes with authored normals are lit differently on the command line, in C++ and in Python | Fix: the normals now follow the skeleton | No switch |
| Metallic materials differ by noise at a fixed sample count | MaterialX 1.39.6 layers its conductors instead of mixing them | A source build against MaterialX 1.39.5 |
| `gltf_pbr` with IOR 1 and no `specular` input has no white grazing reflection. A double-sided emissive USD mesh with `gltf_pbr` also emits from its back | Fixes, to match the glTF loader | No switch ([details](../materialx_compatibility.md#gltf_pbr-at-ior-1)) |
| A USD texture that does not say how it continues past its edge is black and clear there, instead of repeating | Fix: `UsdUVTexture` now follows the UsdPreviewSurface specification | Author `"repeat"` ([below](#textures-without-a-wrap-mode)) |
| A `UsdUVTexture` without texture coordinates has one colour | Fix: the UsdPreviewSurface specification reads the point (0, 0) of the image; 1.0 took the coordinates of the mesh | Connect its `st` to a `UsdPrimvarReader_float2` whose `varname` is `st` |
| Some textured GPU renders differ slightly | GPU mip levels now keep their mean | No switch |
| Leaves and other cutouts look different from far away | Fixes: their opacity is no longer filtered, and texels that the cutout removes have no part in the colour | No switch |
| Models coloured from a palette texture change colour, where the corners of a face share one texture coordinate or lie along a line in the texture. So do meshes without texture coordinates that have a textured material | Fix: the face shows the texture at that point, or at (0, 0) without coordinates, instead of the texture's average | No switch |
| Textures whose size is not a power of two look different from far away | Fix: the small mip levels average the whole texture | No switch |
| Rare very bright pixels in smooth glass are gone | Fix | No switch |
| Light through rough solid glass is brighter, as are lamps inside it or behind one sheet of it | Fix: it was too dark, by up to the square of the glass's IOR | No switch |
| Subsurface and other dense scattering materials (skin, wax, milk) are brighter and cleaner, and a sample takes longer | Fix: light was lost, with colour casts and fireflies | No switch |
| A USD light in a `PointInstancer` prototype or a native instance lights the scene once per visible instance | Fix | No switch |
| Textured domes seen directly differ slightly | The CPU and the GPU now filter them in the same way | No switch |
| From the Python wheels, scenes without lights are darker, with the colours of usdview's default dome | Fix: the wheels now use USD's default dome texture, as the packages and the command line do | Pass `default_dome_texture=` with the package's `resources/default_dome/default_dome.hdr` |
| Skin, thin walls and glass on coarse meshes with smooth normals no longer show grey patches at the edges of shadows | Fix: no light passes between the interpolated and the triangle's surface | No switch |
| Large images denoised with Metal can differ slightly. Denoising them takes a little longer there and on the CPU, where the image is the same. With Metal, denoising many frames in a row in one session is slower | Open Image Denoise keeps to 1024 MiB of working memory and splits larger images into overlapping tiles. With Metal, the memory of the guide images is released after each denoise | `prism:denoise:memoryBudgetMiB`, `--denoise-memory-budget-mib` or `PRISM_DENOISE_MEMORY_BUDGET_MIB` 0 ([details](../denoising.md#memory)) |

Do not expect bit-identical images between versions ([Versioning](versioning.md#not-stable)).

If you compare renders with stored reference images of 1.0, render with the `box` filter or store new references.

### Textures without a wrap mode

A `UsdUVTexture` whose `wrapS` or `wrapT` is not authored, or is `useMetadata`, now takes the mode that its image file names. Most files name none; the texture is then black, with an alpha of 0, wherever the texture coordinates lie outside 0 to 1. A tiled floor, for example, shows its image once.

To repeat the image as in 1.0, author both modes on the texture:

```usda
def Shader "Texture" {
    uniform token info:id = "UsdUVTexture"
    asset inputs:file = @tiles.png@
    token inputs:wrapS = "repeat"
    token inputs:wrapT = "repeat"
}
```

If you cannot change the file, author them in a stronger layer. Textures with coordinates from 0 to 1 look the same. MaterialX documents, glTF and OBJ files do not change: their images repeat by default.

## Colour space names

A MaterialX colour space that PrismRT cannot convert now gives a warning. Its values are read unconverted, as in 1.0. To fix the warning, use a name from [Colour space names](../materialx_compatibility.md#colour-space-names).

## Versions

| | 1.0 | 1.1 |
| --- | --- | --- |
| OpenUSD in the packages and wheels | 26.08 | 26.11.1 |
| Oldest OpenUSD for a source build | 26.08 | 26.08 |
| MaterialX in the packages and wheels | 1.39.5 | 1.39.6 |
| Oldest MaterialX for a source build | 1.39.3 | 1.39.3 |

The hdPrism in a package loads only into a host with the same OpenUSD build. For a host on OpenUSD 26.08, [build PrismRT](../building.md) against it.

## C++ SDK

Compile your program again, as for every release.

`InstanceDesc::prototype` is now a `PrototypeId`, so it can also name curves and volumes. In Python, it can return a `CurvesId` or a `VolumeId`. Code that reads it as a `std::variant<MeshId, SpheresId>` still compiles, through a deprecated conversion. `std::get` and `std::visit` on the field no longer compile:

```cpp
// 1.0
prism::MeshId mesh = std::get<prism::MeshId>(instance.prototype);
// 1.1
if (instance.prototype.kind() == prism::PrototypeId::Kind::Mesh)
    prism::MeshId mesh = instance.prototype.mesh();
```

On Windows, the file names in the strings of the C++ API are now UTF-8. If your program passes names in the system's code page, convert them.

`find_package(Prism)` now stops with an error when a `<Package>_DIR` names another build than the one PrismRT used. Pass `-DPRISM_ALLOW_DEPENDENCY_MISMATCH=ON` to skip the check.

## If you come from 1.0.0

1.0.1 also changed these:

- With the built-in OpenColorIO config, PNG, JPEG and other 8-bit and 16-bit outputs use the `Un-tone-mapped` view. For the old default, pass `--view "ACES 2.0 - SDR 100 nits (Rec.709)"` (`prism:color:view`, `view=`).
- Float TIFF output is scene-linear, and `oiio:BitsPerSample=16` writes a real 16-bit file.
- Materials that read object space now use each instance's transform.
- The release files have new names ([Install](get-started/install.md)).
