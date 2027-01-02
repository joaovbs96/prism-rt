# FAQ

## Why is the first render slow?

PrismRT compiles the materials and shaders and prepares the textures. The result goes to the [cache](../caches.md), so the next render starts faster.

## Why is a material magenta?

The material did not load or compile. The log names it and gives the reason. `PRISM_MDL_VERBOSE=1` prints all MaterialX and MDL messages. `--strict` stops with an error instead.

<figure markdown="span">
  ![A magenta shaderball](../images/guides/preview_error.jpg){ loading=lazy width="240" }
  <figcaption markdown="span">A material that failed to compile, on the [material preview](../material_preview.md). CPU, 1600 × 1600.
    <span data-k="Geometry">[Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), Chris Rydalch, USD Working Group assets, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Material">a document with an unknown node, written for this page, PrismRT, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
  </figcaption>
</figure>

## Why is my scene lit without lights?

A scene with no lights, no dome light and no emissive geometry or volume gets the [default dome](usd_support.md#default-dome). Use `--default-dome false`, or turn off **Lights > Enable Default Dome Light** in usdview.

<figure markdown="span">
  ![An orange chair lit by a soft grey environment](../images/guides/cli_light_default.jpg){ loading=lazy width="400" }
  <figcaption markdown="span">A glTF file without lights, under the default dome.
    <span data-k="Device">Metal, 1024 samples per pixel, denoised</span>
    <span data-k="Author">Eric Chadwick</span>
    <span data-k="Licence">[CC0](https://creativecommons.org/publicdomain/zero/1.0/)</span>
    <span data-k="Source">SheenChair, from the [Khronos glTF Sample Assets](https://github.com/KhronosGroup/glTF-Sample-Assets/tree/main/Models/SheenChair)</span>
  </figcaption>
</figure>

## Should I use usdview or PrismRT Viewer?

Both render with PrismRT's Hydra delegate. usdview is OpenUSD's own viewer: it shows the prims, properties and layers of a stage and plays its animation. It is in the PrismRT package. [PrismRT Viewer](../viewer.md) is a small window for one scene or material, with PrismRT's settings in a menu. It is a preview, and a download of its own.

## Which device renders my scene?

By default, the GPU if it is supported, else the CPU. `PrismRT --list-devices` lists the devices. Select one with `--device`, `PRISM_DEVICE` or `prism:device:type`. See [Render devices](../devices.md).

## Why does my scene render on the CPU when I asked for Vulkan?

The log gives the reason, such as a missing DXC or a set of materials that is too large to compile. usdview shows it in the device line. See [Troubleshooting](../devices.md#troubleshooting).

## How do I get reproducible renders?

Fix the device, the number of samples and the seed:

```
PrismRT --scene scene.usda --camera /Camera --device cpu --adaptive-threshold 0 --spp 64 --seed 1 --output a.exr
```

- A CPU render then repeats exactly. A GPU render can differ slightly from run to run, within the noise.
- Different devices and PrismRT versions agree within noise, not bit for bit.
- Compare EXR files, not PNG files.

## Why are the PNG colours different from the EXR?

EXR files hold linear colour. PNG and JPEG files go through a display and view: by default the sRGB display and the `Un-tone-mapped` view (the view of usdview), or ACES 2.0 SDR with `--view "ACES 2.0 - SDR 100 nits (Rec.709)"`. See [Colour management](../color_management.md).

<figure class="pr-compare" markdown="span">
  ![A sunlit Paris street through the ACES 2.0 SDR view](../images/guides/view_aces.jpg){ loading=lazy data-label="PNG: ACES 2.0 SDR view" }
  ![The same street without tone mapping, with clipped highlights](../images/guides/view_untonemapped.jpg){ loading=lazy data-label="Un-tone-mapped view (default)" }
  <figcaption markdown="span">The same render through the ACES 2.0 SDR view and through the default Un-tone-mapped view.
    <span data-k="Device">Vulkan, 256 samples per pixel, denoised</span>
    <span data-k="Author">Amazon Lumberyard</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Source">"Bistro", via [NVIDIA ORCA](https://developer.nvidia.com/orca/amazon-lumberyard-bistro) and [pbrt-v4-scenes](https://github.com/mmp/pbrt-v4-scenes), as a pbrt-v4 scene loaded through the usd-pbrt plugin</span>
  </figcaption>
</figure>

## Can usdview open glTF and OBJ files?

Only with [a file format plugin of your own](../gltf.md#loaders). PrismRT's Hydra delegate (hdPrism) then renders them. The command line, C++ and Python open [glTF](../gltf.md) and [OBJ](../obj.md) files without a plugin.

## Why does usdview look wrong with an ACES 2.0 view?

OpenUSD 26.08 and 26.11.1 cannot display OpenColorIO views that use lookup textures: the viewport is black on Windows and Linux, and darker on macOS. This affects every renderer in usdview and usdrecord. The images that PrismRT writes are correct.

- Use the `Un-tone-mapped` view, the default of the launchers and of PrismRT's written images. With your own `OCIO` config, the launchers start on a view that OpenUSD can display.
- Or use the `sRGB` colour correction mode.
- Or render the final image with the command line.

OpenUSD tracks this in [pull request 3419](https://github.com/PixarAnimationStudios/OpenUSD/pull/3419) and [issue 3274](https://github.com/PixarAnimationStudios/OpenUSD/issues/3274).

## Windows says "entry point not found", or a DLL is missing

In a build, run `. .\prism_env.ps1` first. The usual cause is another OpenUSD on `PATH`. In Python, import `pxr` and `prismrt` before PySide6.

## PrismRT says the install path is too long

Move the package to a shorter folder or [enable long paths](get-started/install.md#keep-the-path-short).

## Where do I get help or report a bug?

Open a [GitHub issue](https://github.com/joaovbs96/prism-rt/issues). [CONTRIBUTING.md](../../CONTRIBUTING.md) says what to include. Report security problems privately, as [SECURITY.md](../../SECURITY.md) describes.
