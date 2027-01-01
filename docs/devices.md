# Render devices

PrismRT renders on the CPU, on a Vulkan GPU or on Apple silicon with Metal. All devices run the same path tracer and converge to the same image.

```
PrismRT --list-devices
PrismRT --scene scene.usda --camera /World/Camera --device vulkan --output out.png
```

`--device` takes `auto`, `cpu`, `vulkan` or `metal`. `auto`, the default, uses the GPU when it can and the CPU otherwise.

`auto` does not count a software Vulkan driver, such as Mesa's lavapipe, as a GPU: it renders on the CPU, and the warning names the driver. To use such a driver, choose `vulkan`, or name the driver with one of the Vulkan loader's variables (`VK_DRIVER_FILES`, `VK_ICD_FILENAMES` or `VK_LOADER_DRIVERS_SELECT`). `--list-devices` lists one Vulkan device, the best one: a software driver only where no GPU with ray queries is, and then without "hardware ray tracing".

## Requirements

| Device | Platform | Hardware | Software |
| --- | --- | --- | --- |
| `cpu` | Windows, Linux, macOS | Any | None |
| `vulkan` | Windows, Linux | A GPU with `VK_KHR_ray_query` and `VK_KHR_acceleration_structure`, such as NVIDIA RTX (tested), AMD Radeon RX 6000 or newer (tested on a Radeon RX 9070 XT on Windows) or Intel Arc (not tested) | A GPU driver. DXC comes with the packages and the Vulkan SDK |
| `metal` | macOS | Apple silicon; ray tracing in hardware from M3 | DXC, which comes with the packages. Builds with the converter path only also need [Apple's converter](metal_shader_paths.md) |

[Tested systems](site/get-started/install.md#tested-systems) lists the GPUs that were tried. Other AMD GPUs, AMD on Linux and Intel GPUs are not tested yet; results are welcome. The [self-test](self_test.md) checks a machine and writes a report to attach to an issue.

Source builds need the Vulkan SDK or, on macOS, the Metal tools. See [Build PrismRT](building.md).

## Choosing a device

| Where | How |
| --- | --- |
| Command line | `--device` |
| usdview and other Hydra hosts | The `prism:device:type` setting, or set `PRISM_DEVICE` before you start the host |
| USD file | `prism:device:type` on the `RenderSettings` prim (the command line and Hydra; the SDK and Python through [`ResolveRenderSettings`](sdk.md#render-settings-of-a-usd-file)) |
| Python | `create_session(device="vulkan")` |
| C++ | `SessionOptions::device` |

To keep a process off the GPU, set `PRISM_DISABLE_VULKAN=1` or `PRISM_DISABLE_METAL=1` (C++ `RendererOptions::devices`).

### Fallback to the CPU

| Case | Command line, C++, Python | Hydra |
| --- | --- | --- |
| `auto`, and no GPU device can be created or its kernel does not compile | CPU, with a warning | CPU, with a warning |
| A named device cannot be created, or its kernel does not compile | Error | CPU, with a warning |
| `auto`, and the GPU device is lost during the render | The render starts again on the CPU, with a warning | The render starts again on the CPU, with a warning |
| Another GPU failure during the render | Error, no image | The render stops, with a warning |

In C++ and Python, `allowFallback` (`allow_fallback=True`) selects the CPU instead of the error. The session's device note gives the reason.

### GPU shader failures

A GPU shader that does not compile, or a pipeline that cannot be created, is never silent. PrismRT logs an error in the `gpu` category, with the compiler's message, once per failure. C++ and Python callers receive it through the log sink (`RendererOptions::log`; in Python the `prismrt` logger), and the session's device note says when the scene renders on the CPU. Hydra hosts see it in the render stats `prismGpuShaderFailures` (the count) and `prismGpuShaderFailure` (the first line of the latest one), and the usdview HUD shows a `Shaders:` warning line.

| What fails | Result |
| --- | --- |
| The scene's kernel or pipeline | As in the table above: CPU (auto, Hydra, `allowFallback`) or an error (a named device) |
| The GPU code of some materials | Those materials render magenta on the GPU; the others render as usual |
| The light AOV variant of the kernel (Hydra, progressive renders) | The colour renders on the GPU; the light AOVs and the denoising guides are not rendered. A final-frame render fails with an error |
| A trimmed material callable | It compiles with all of the scene's material code instead (a warning) |
| The GPU denoiser's shaders | Denoising runs on the CPU |

A material that fails to load renders magenta on every device. That is a material error, not a shader failure.

Set `PRISM_GPU_STRICT=1` to make any of these, and any fallback from a GPU device to the CPU, end the process with exit code 3. The GPU tests run in this mode. A device turned off with `PRISM_DISABLE_VULKAN` or `PRISM_DISABLE_METAL` is not a fallback.

## Differences between devices

<figure class="pr-compare" markdown="span">
  ![The shaderball with a red car paint, on the CPU](images/gallery/device_shaderball_cpu.jpg){ loading=lazy data-label="CPU" }
  ![The shaderball with a red car paint, on Vulkan](images/gallery/device_shaderball_vulkan.jpg){ loading=lazy data-label="Vulkan" }
  ![The shaderball with a red car paint, on Metal](images/gallery/device_shaderball_metal.jpg){ loading=lazy data-label="Metal" }
  <figcaption markdown="span">The same render on the three devices, with equal sample counts (1024 per pixel on every device), no denoiser and adaptive sampling off: they agree within sampling noise. More in the [gallery](site/gallery.md#devices).
    <span data-k="Geometry">[Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), Chris Rydalch, USD Working Group assets, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Material">`assets/materials/open_pbr_car_paint.mtlx`, PrismRT; created with AI assistance and reviewed and edited by the author; [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
  </figcaption>
</figure>


| | `cpu` | `vulkan` | `metal` |
| --- | --- | --- | --- |
| Motion blur | Each sample has its own time | All pixels of a pass share one time | All pixels of a pass share one time |
| Denoiser | Open Image Denoise on the CPU | vk_oidn (Open Image Denoise's network on Vulkan, see [Denoising](denoising.md#devices)), else the CPU | Open Image Denoise on the GPU, else the CPU |
| Texture levels chosen from the camera above the memory budget | No | Yes | Yes |
| Volumes (a build with OpenVDB) | Yes | Yes | Yes |
| Texture filter | PrismRT's own (`PRISM_TEXTURE_SAMPLER=oiio`: OpenImageIO's; both give the same values) | The GPU's sampler | The GPU's sampler |

- Images from different devices agree within the sampling noise, not pixel by pixel.
- On the CPU, two renders with the same settings and seed are identical. On Metal they can differ where triangles coincide exactly.

To match the CPU's texture filtering more closely, use these options. Both cost speed or memory:

| Option | Effect |
| --- | --- |
| `--gpu-texture-filter reference` | Runs the CPU's filter on the GPU |
| `--gpu-texture-precision 16` | Stores 8-bit textures, or at least their mip levels, with 16 bits per channel; sRGB colour maps take twice the memory |

## Shader compilation

A GPU device compiles shaders for each new set of materials, so the first render takes longer. The results are [cached](caches.md). In usdview, the CPU renders a preview meanwhile.

On Vulkan, an interactive render (usdview, or a progressive session of the C++ and Python APIs) starts with the callables described below while the kernel compiles in the background, unless the kernel is ready first. The kernel takes over at the first pass after it is ready, and the accumulation continues, so such an image mixes samples of the two layouts, which differ only by rounding. Offline renders (the CLI, `render()`, `prism_hydra_render`) wait for the kernel, so the same command always gives the same image. `PRISM_VULKAN_BACKGROUND_KERNEL=0` makes every render wait.

Scenes with many materials use *callables*: each material compiles on its own instead of into one kernel. They compile faster and render slightly slower. `PRISM_VULKAN_CALLABLES` and `PRISM_METAL_CALLABLES` override the choice: `0` never, `1` always, `auto` (the default).

If you change DXC or its flags, run `PrismRT --clear-cache shaders`.

A source build compiles every built-in GPU shader variant with DXC (the `prism_shader_check_run` target), so a shader error fails the build instead of a render. See [Building](building.md#gpu-shader-check).

## GPU memory

- **Textures** use at most 45% of the device's memory. When they do not fit whole, PrismRT loads of each texture the mip levels that the camera needs: textures seen only from far away take little memory. Final images (the command line, `render()` of the C++ and Python APIs, and Hydra renders with `prism:materials:textureStreamingPrepass`) load only these levels also when more than 256 MiB of textures would fit. The levels are an estimate, and a few pixels can differ slightly from a render with every level. `--texture-streaming false` loads every texture whole when they all fit. A new camera loads what it needs once it rests. If those levels do not fit either, textures lose resolution, and PrismRT prints how many did; `--texture-streaming false` halves the largest textures instead of asking the camera. Change the limit with `--gpu-texture-budget-mib`. Foliage and other cutouts in view need more of this memory, because their opacity is read at full resolution also from far away. Above the limit the opacity loses resolution too. Vulkan devices without the feature `shaderResourceMinLod`, and software drivers, use slightly blurrier texture lookups at grazing angles.
- **Smaller textures.** `--texture-size-limit` sets the most texels on a side of a texture. It gives the same picture on the CPU and the GPU, unlike the budget, which depends on the memory. See [Texture size limit](hydra_settings.md#texture-size-limit).
- **Image size.** An image that is too large for the device stops with an error before the render. Render it in parts with `--data-window`, or use `--device cpu`.
- **Textures and allocations.** On Vulkan, a scene can bind as many textures (each UDIM tile counts as one) as the driver's descriptor limits allow, and use as many GPU memory allocations as the driver allows (often 4096; each texture and each mesh's acceleration structure takes one). A scene over either limit renders on the CPU, or fails with `--device vulkan`, with the counts in the message, before its shaders compile. `PRISM_GPU_VERBOSE=1` prints both limits.

## Time limits

A display driver stops GPU work that runs too long, on Windows after about two seconds, and the render then fails with "device lost" or, with `auto`, [starts again on the CPU](#fallback-to-the-cpu). PrismRT divides its work to stay below that limit:

- **Images, passes and previews** are traced in parts, each a submission of its own. A part's size follows from the GPU time of the parts before it. A new view, image size or scene starts with a small part, whatever the last one cost; the next samples of the same view are whole on a fast GPU, and in several parts on a slow one or in a scene with long paths. The image does not depend on the parts. A cancelled image or an abandoned pass ends after the part that runs, on Vulkan after up to two parts of a pass. A path-traced preview that has begun is finished when the camera moves, or ends in the same way after a tenth of a second.
- **Denoising** on Vulkan runs each of its networks in a submission of its own.
- **Lights.** Every ray tests each light of the scene, and one path cannot be divided. A scene with more than 8,000 lights at the default maximum depth of 32 (264,000 divided by the depth plus one) renders on the CPU, which is slow with that many lights, or fails with `--device vulkan` or `--device metal`, with both numbers in the message. `PRISM_GPU_MAX_LIGHTS` sets another limit; on a slow GPU, a path among more lights can outlast the driver's limit. Dome lights and emissive geometry do not count.

`PRISM_GPU_VERBOSE=1` prints how many dispatches each image, pass and preview took, and the time of the longest.

## Metal shader paths

The Metal device compiles its shaders in one of two ways: through SPIRV-Cross, or through Apple's Metal shader converter. Both give the same image up to rounding. The release packages and wheels have the SPIRV-Cross path only and need no extra software. The converter path is a source-build option.

| `PRISM_METAL_SHADER_PATH` | Needs |
| --- | --- |
| `converter` | A source build with `PRISM_METAL_SHADER_CONVERTER=ON`, and Apple's Metal shader converter installed |
| `spirv-cross` | A build with SPIRV-Cross (`PRISM_METAL_SPIRV_CROSS`, on when CMake finds it) |

[Metal shader paths](metal_shader_paths.md) describes both paths, how to build with the converter, `PRISM_METAL_IR_CONVERTER`, and how they differ.

## Environment variables

Besides the variables above, these are for tuning and diagnosis. The images stay the same unless noted.

| Variable | Effect |
| --- | --- |
| `PRISM_GPU_VERBOSE=1` | Prints the GPU device's setup steps |
| `PRISM_GPU_TIMEOUT_SECONDS` | Seconds after which an unfinished GPU submission is an error; default 60 |
| `PRISM_GPU_MAX_LIGHTS=<n>` | The most lights a scene may have on the GPU, instead of the limit [above](#time-limits); `0`: no limit. More lights can end in "device lost" on a slow GPU |
| `PRISM_GPU_SAMPLE_BATCH=1` | Traces one sample per dispatch instead of several |
| `PRISM_GPU_COST_PROFILE=1` or `=<file>.exr` | Writes the cost of each pixel to an EXR file |
| `PRISM_GPU_MEDIUM_GUIDING=0` | Turns [medium guiding](hydra_settings.md#paths-prismpaths) off on the GPU |
| `PRISM_GPU_OMIT_MEDIUM_GUIDING=1` | With `PRISM_GPU_MEDIUM_GUIDING=0`, also leaves its code out of the kernels |
| `PRISM_DXC` | The DXC executable to use |
| `PRISM_DXC_DEFAULT` | The DXC that comes with a package or wheel, which sets this variable; used when `PRISM_DXC` is not set |
| `PRISM_GPU_STRICT=1` | Ends the process (exit code 3) on any GPU shader failure or fallback from a GPU device to the CPU |
| `PRISM_TEST_BROKEN_SHADER=1`, `=2` or `=3` | Tests only: breaks every kernel (`1`), only the light AOV variant (`2`) or only the kernels that contain the materials (`3`) |
| `PRISM_DXC_MEMORY_MIB` | Memory limit of a DXC process in MiB; default a quarter of the RAM, at most 8 GiB. Windows and Linux; on Linux it limits the address space |
| `PRISM_VULKAN_RETRY_LARGE=1` | Retries kernels that exceeded `PRISM_DXC_MEMORY_MIB` in an earlier run |
| `PRISM_VULKAN_SPLIT_CUTOUTS=1` | Separates opaque and cutout triangles of a mesh, for faster shadow rays |
| `PRISM_VULKAN_HARDWARE_CULLING=0` | Culls back faces in the shader instead of the hardware |
| `PRISM_VULKAN_PERSISTENT_THREADS=1` | Uses fewer GPU threads that take new pixels as they finish |
| `PRISM_VULKAN_MAX_GROUP_COUNT_X=<n>` | Lowers the workgroups a dispatch may use in x, so dispatches take several rows (tests) |
| `PRISM_VULKAN_MAX_IMAGES=<n>` | Lowers the textures a scene may bind, so a small scene exceeds it (tests) |
| `PRISM_VULKAN_MAX_ALLOCATIONS=<n>` | Lowers the GPU memory allocations the device may make, so a small scene exceeds it (tests) |
| `PRISM_METAL_MATH_MODE` | SPIRV-Cross path: `safe` (default), `relaxed` or `fast`. The last two change the image |
| `PRISM_METAL_FP_CONTRACT=on` | SPIRV-Cross path: allows fused multiply-add. Changes the image slightly |
| `PRISM_METAL_BINARY_ARCHIVE=0` | SPIRV-Cross path: no pipeline archives |
| `PRISM_METAL_SHADER_SALT=<n>` | Compiles every shader again, to measure a first render |

## Troubleshooting

### The GPU is not used

1. Run `PrismRT --list-devices`. A working GPU prints a line such as `vulkan: <GPU name> (Vulkan) (hardware ray tracing)`.
2. Check that `PRISM_DISABLE_VULKAN` and `PRISM_DISABLE_METAL` are not set.
3. Run `vulkaninfo` and check that it lists the two extensions above. If not, update the driver.
4. On Linux, install the Vulkan loader (`libvulkan.so.1`).
5. In a source build, load `prism_env.ps1` or `prism_env.sh` first.

### The device is listed, but the scene renders on the CPU

The kernel did not compile, usually because DXC is missing. PrismRT logs the compiler's error once; in Hydra hosts, `prismDevice` reads `cpu (Vulkan fallback: ...)` and `prismGpuShaderFailures` counts the failure. Set `PRISM_DXC` to a DXC executable; version 1.8 from the Vulkan SDK works. The launchers of the packages clear this variable and use the package's DXC. To make sure a script or test never measures the CPU by mistake, set `PRISM_GPU_STRICT=1`.

### A large scene compiles slowly or fails to compile

Use `--device cpu`, or raise `PRISM_DXC_MEMORY_MIB`. PrismRT does not retry a kernel that exceeded the limit; `PRISM_VULKAN_RETRY_LARGE=1` retries it.

### The GPU render fails or hangs

Update the driver. For very long passes, raise `PRISM_GPU_TIMEOUT_SECONDS`. `--device cpu` renders an equivalent image, within the sampling noise.

### A large scene fails with "out of device memory" or "device lost"

Before it builds the acceleration structures, the Vulkan and Metal devices check that they fit in the free GPU memory (on Metal: the recommended working set less what PrismRT already holds on the GPU), and stop with "out of device memory" and the sizes when they do not. Textures that the GPU has no room for are loaded again at lower resolutions, within half of what was tried and at most three times, with a message; only then do they fail the scene. Any other failed GPU allocation for the scene or its render gives the same error and names the allocation. With the automatic device, a scene that does not fit renders on the CPU; with `--device vulkan` or `--device metal` the render fails (`OutOfMemory` in the C++ SDK, `OutOfMemoryError` in Python). Some drivers page GPU memory out instead of refusing it, and the GPU can then stop: a lost device (on Windows, Event Viewer > Windows Logs > System may show a Display or nvlddmkm event). PrismRT then prints the likely causes once and does not use the device again in that process. With the automatic device, the render in progress starts again from its first sample on the CPU (the image is the CPU device's, the GPU's samples are discarded), and later scenes render on the CPU; Hydra hosts show `cpu (Vulkan fallback: GPU device lost)` (or `Metal fallback`) in `prismDevice`. With `--device vulkan` or `--device metal` the render fails, and with `PRISM_GPU_STRICT=1` the process ends with exit code 3. On Metal a command buffer stopped by the GPU watchdog, refused access to the GPU or a removed GPU counts as a lost device. To keep the GPU, lower the texture budget (`--gpu-texture-budget-mib`), close other programs that use the GPU, or render with `--device cpu`.

### Reporting a GPU problem

Run the [self-test](self_test.md) (`PrismRT --self-test`) and attach its report. If it stops or crashes, also run a small render with the Khronos validation layer, which comes with the Vulkan SDK, and attach the output:

```powershell
$env:VK_INSTANCE_LAYERS = "VK_LAYER_KHRONOS_validation"
$env:VK_LAYER_GPUAV_ENABLE = "true"
$env:PRISM_GPU_VERBOSE = "1"
PrismRT --scene scene.usda --camera /World/Camera --device vulkan --width 64 --height 64 --spp 4 --output out.png
```

Include the output of `PrismRT --list-devices`, the driver version, and whether `--device cpu` works.
