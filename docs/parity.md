# Parity

PrismRT has four front ends (the command line, the C++ SDK, the `prismrt` Python package and the hdPrism Hydra delegate) and three devices (CPU, Vulkan, Metal). They share one scene model, one material compiler and one path tracer. This page says how close their images are, how the test suite checks it, and where they differ on purpose.

## Summary

| Compared | Result | How it is checked |
| --- | --- | --- |
| Command line, C++ SDK, Python | Identical images on the CPU, pixel for pixel | Exact comparison |
| Command line and Hydra | The same image within the sampling noise; geometric AOVs identical | Noise tolerance; exact comparison for geometric AOVs |
| CPU, Vulkan, Metal | The same image within the sampling noise | Tolerance derived from the noise between two seeds |
| Settings | The same settings, defaults and precedence in every front end | Coverage and defaults tests |
| No GPU | The command line, the SDK and Python render on the CPU | Clean Linux image with no GPU libraries |

All image comparisons render a fixed number of samples with a fixed seed (adaptive sampling off), unless a test names adaptive sampling.

## Command line, C++ SDK and Python

The command line, the SDK and Python load USD, glTF and OBJ through the same loaders and render through the same code. With the same scene, settings, seed and sample count, they write identical images on the CPU. In C++, glTF and OBJ files have two loaders to choose from: see [Deliberate differences](#deliberate-differences).

- **Python.** 48 scenes are rendered by the command line and through the Python API, and compared pixel for pixel. They cover the UsdLux lights, IES profiles, light and shadow linking, domes, UsdPreviewSurface and MaterialX materials, glTF and OBJ files, texture filtering, texture coordinate sets, UDIM tiles, instancing, subdivision, displacement, skinning, motion blur, camera exposure, clipping ranges, subsurface scattering, media, the studio backdrop, glTF cameras, render products (compared part by part) and the environment options (`--env`, `--env-color`). The Python side reads the file's render settings through `resolve_render_settings`.
- **C++ SDK.** A program built against the installed SDK's public headers renders the Cornell box; the command line renders it with the same camera, size, samples and seed, and the two images are identical.

`usd::Load` (Python `usd.load`) never reads a stage's `RenderSettings` prim. To render a USD file as the command line does, pass the prim's settings on with `ResolveRenderSettings` (Python `resolve_render_settings`): see [C++](sdk.md#render-settings-of-a-usd-file) and [Python](python.md#render-settings-of-a-usd-file).

## Command line and Hydra

hdPrism reads USD through Hydra, the command line through its own USD loader. Both use the same material service, mesh conversion, light table and integrator.

- **Beauty and light AOVs** agree within the sampling noise: the normalized RMSE (below) is at most 1% by default, and the mean luminance agrees within 1%. A few fixtures have a larger, noise-based tolerance, with the reason next to the test.
- **Geometric AOVs** (normal, position, element and instance ids) are compared exactly. Prim ids are compared exactly up to a renumbering, since each loader numbers its prims.
- **Light order.** Both loaders build the light table in the same order, sorted by the lights' world-space positions and shapes rather than by load order, so they draw the same light samples.

The fixtures cover lights and linking, domes, colour spaces, materials and textures, instancing, subdivision and displacement, skinning, motion blur, cameras, media, render products, AOVs and the default dome. Most render on the CPU device in both front ends. A second set renders the same scene on each GPU (Vulkan, Metal) in both front ends, and a third keeps adaptive sampling at its defaults.

The images are not identical pixel for pixel. The delegate keeps every mesh as an instance so that edits stay fast, while the command line can bake a single mesh into world space. Ray hits then differ in the last bits, and a path can take another turn.

## Devices

Every device runs the same integrator source: compiled as C++ for the CPU, and as HLSL for Vulkan and Metal. Their images agree within the sampling noise, not pixel by pixel.

How a test measures this:

1. Render the scene on the CPU twice, with two seeds. Their difference is the *noise floor*: what sampling noise alone gives at that sample count.
2. Render it on the GPU with the first seed.
3. Compute the normalized RMSE of the GPU image against the CPU image: the root-mean-square pixel difference divided by the CPU image's root-mean-square value.
4. Pass if it is below a set fraction of the noise floor, and if the mean luminance agrees within a small tolerance.

Some tests measure the floor while they run; others use a fixed tolerance set from a measured floor (about 1.5 times the seed-to-seed difference). The checks cover lights, IES profiles, textured emitters, domes, dispersion, nested and thin dielectrics, subsurface scattering, media, caustics, glTF and OBJ textures, primvars, colour spaces, AOVs, motion blur and denoising.

The noise floor catches errors that change the image as a whole or in larger regions. A difference confined to a few pixels can stay below it.

## Settings

Every setting has the same name, default and meaning in all four front ends. [Settings by front end](settings_reference.md) lists each setting's command-line flag, `prism:` key, C++ field and Python name; a test fails when a flag, key or field is missing from it. Other tests check that the command line, Hydra and Python start from the same defaults, with and without the environment variables set.

Precedence, highest first:

| Command line | C++ SDK and Python | Hydra |
| --- | --- | --- |
| The flag | The field you set | The host's setting (for example usdview's settings panel) |
| `prism:*` on the `RenderSettings` prim | `prism:*` on the prim, through `ResolveRenderSettings` | `prism:*` on the active `RenderSettings` prim |
| The `PRISM_*` variable | The `PRISM_*` variable | The `PRISM_*` variable |
| The default | The default | The default |

The variables that set defaults are the class A variables of [Environment variables](environment.md). Class C variables (unsupported overrides) are outside this guarantee.

## Deliberate differences

| Difference | Why | To get the other behaviour |
| --- | --- | --- |
| GPUs filter textures with the hardware sampler; the CPU uses PrismRT's own filter. Textured surfaces differ slightly | The hardware sampler is much faster | `--gpu-texture-filter reference` (`prism:materials:gpuTextureFilter`) runs the CPU's filter on the GPU; `--gpu-texture-precision 16` keeps more precision in 8-bit textures |
| Floating-point results differ between devices, and between the CPU and GPU compilers | Different hardware and compilers round differently | None: compare within the noise floor |
| On Vulkan and Metal all pixels of a pass share one shutter time; on the CPU each sample has its own | How the GPU devices sample the shutter | More samples: both converge to the same blur ([Motion blur](motion_blur.md#limitations)) |
| Vulkan streams textures, and lowers their resolution above the memory budget | GPU memory is limited | `--gpu-texture-budget-mib`, `--texture-streaming` |
| On Metal, two renders with the same seed can differ where triangles coincide exactly; on the CPU they are identical | Coinciding triangles can be hit in either order | None |
| glTF and OBJ files have two [loaders](gltf.md#loaders), the built-in ones and OpenUSD's plugins. The command line and Python choose alike, Hydra always uses the plugins, and `prism::gltf::Load` and `prism::obj::Load` in C++ the built-in loaders | The C++ functions work without USD; Hydra only sees USD | `prism::usd::Load` opens the files through the plugin; `PRISM_SCENE_LOADER` chooses in the command line and Python |
| Inside a Hydra host, the host owns the camera, resolution, data window, purposes and frame time | Hydra hands these to the delegate | The command line and SDK take them from the `RenderSettings` prim or their options |
| Inside a Hydra host, the host's default light decides whether a scene gets the default dome, and it is applied to every scene, lit or not; the command line, SDK and Python add it themselves, to unlit scenes | The host owns its lights ([Default dome](site/usd_support.md#default-dome)) | `--default-dome false`, or the host's setting (usdview: **Lights > Enable Default Dome Light**) |
| Denoising is on by default in interactive Hydra hosts and off elsewhere | The viewport shows a denoised preview | `prism:denoise:enabled`, `--denoise` |
| After a camera move, interactive Hydra hosts wait 30 ms before the full render; C++ and Python sessions do not wait | A viewport lets camera input settle | `prism:preview:refinementDelayMs`; `ProgressiveOptions::refinementDelayMs` (`refinement_delay_ms`) |
| Interactive Hydra hosts keep the render's working storage between camera moves; C++ and Python sessions do not | It trades memory for a faster restart | `prism:hydra:keepPassScratch`; `ProgressiveOptions::keepPassScratch` (`keep_pass_scratch`) |
| A named device that cannot start is an error in the command line, SDK and Python, and falls back to the CPU in Hydra | A viewport should still show the scene ([Fallback](devices.md#fallback-to-the-cpu)) | `allowFallback` in C++, `allow_fallback=True` in Python |
| Viewport-only settings (selection outline, live-edit timings) exist only in Hydra | They belong to the viewport, not to the image | None |

## Operating systems

The CPU tests, including every CPU parity check above, run on Windows, Linux and macOS. The GPU checks run where the device is available. Images are not compared across operating systems; different compilers and math libraries can change the last bits.

## No GPU needed

The command line, the C++ SDK and the Python package render on the CPU on a machine with no GPU, GPU driver, Vulkan loader or OpenGL. The `auto` device falls back to the CPU and says why; a named GPU device is an error that names the missing loader.

- **Linux.** Each package and wheel is tested in a clean image without a Vulkan loader or OpenGL: every library resolves, the Cornell box renders the same pixels twice, `--device vulkan` fails with the loader's message, and a program built against the public headers renders through the SDK.
- **Windows.** PrismRT loads the Vulkan loader and the denoiser's GPU libraries only when a device needs them; a test checks that they are not loaded at start-up.

The usdview in the packages needs OpenGL for its own viewport.

## Check it yourself

In a source build, the parity tests are part of the test suite ([Contribute and test](site/development.md)):

```
ctest --test-dir build -C RelWithDebInfo -R "parity" -LE gpu
```

`-LE gpu` skips the GPU tests; drop it on a machine with a supported GPU.
