# Denoising

PrismRT can denoise its images with Intel Open Image Denoise 2.5.1. A render with fewer samples then looks clean, at the cost of some fine detail.

```
PrismRT --scene scene.usda --camera /World/Camera --spp 64 --denoise replace --output clean.png
```

<figure class="pr-compare" markdown="span">
  ![A bathroom rendered with 16 samples per pixel, grainy](images/guides/denoise_raw.jpg){ loading=lazy data-label="16 spp" }
  ![The same bathroom denoised](images/guides/denoise_on.jpg){ loading=lazy data-label="16 spp, denoised" }
  <figcaption markdown="span">Without and with `--denoise replace`.
    <span data-k="Device">Vulkan, 16 samples per pixel</span>
    <span data-k="Author">nacimus</span>
    <span data-k="Licence">[CC BY 3.0](https://creativecommons.org/licenses/by/3.0/)</span>
    <span data-k="Source">"Salle de bain" ([source](https://blendswap.com/blends/view/73937)), via [Benedikt Bitterli's rendering resources](https://benedikt-bitterli.me/resources/), as a Mitsuba scene</span>
  </figcaption>
</figure>

## How to turn it on

| Where | How |
| --- | --- |
| Command line | `--denoise replace` writes the denoised colour. `--denoise aov` adds a `denoised` layer to the EXR and keeps the raw colour |
| usdview and other Hydra hosts | On by default in interactive hosts (`prism:denoise:enabled`). In usdview the setting is **Denoise: Denoise the displayed colour** |
| Render products | A `RenderVar` with `sourceName` `denoised` |
| Python | `create_session(..., denoise=True, aovs=["color", "denoised"])`, then `result.aovs["denoised"]` |
| C++ | `SessionOptions::denoise` |

In interactive Hydra hosts, such as usdview, denoising is on by default. It is off in batch hosts (`enableInteractive` false), on the command line, in C++ and in Python. The packages and wheels include the denoiser. A source build needs [Open Image Denoise](building.md).

## Settings

| Setting | Default | CLI flag | Meaning |
| --- | --- | --- | --- |
| `prism:denoise:quality` | `high` | `--denoise-quality` | `fast`, `balanced` or `high` |
| `prism:denoise:prefilter` | true | `--denoise-prefilter` | Denoises the guides first. Better detail, more time |
| `prism:denoise:memoryBudgetMiB` | 1024 | `--denoise-memory-budget-mib` | Working memory of Open Image Denoise, on the CPU and with Metal. See [Memory](#memory) |
| `prism:denoise:interval` | 16 | Hydra | Passes between updates of the viewport |

The denoiser uses two guide images, the albedo and the normal of the first surface that is not a mirror or clear glass. PrismRT renders them automatically.

<figure class="pr-compare" markdown="span">
  ![The bathroom denoised with the fast quality](images/guides/denoise_fast.jpg){ loading=lazy data-label="fast" }
  ![With the balanced quality](images/guides/denoise_balanced.jpg){ loading=lazy data-label="balanced" }
  ![With the high quality](images/guides/denoise_on.jpg){ loading=lazy data-label="high" }
  <figcaption markdown="span">The three qualities on the same 16-sample render. Zoom in to see the differences in fine detail.
    <span data-k="Device">Vulkan</span>
    <span data-k="Author">nacimus</span>
    <span data-k="Licence">[CC BY 3.0](https://creativecommons.org/licenses/by/3.0/)</span>
    <span data-k="Source">"Salle de bain" ([source](https://blendswap.com/blends/view/73937)), via [Benedikt Bitterli's rendering resources](https://benedikt-bitterli.me/resources/), as a Mitsuba scene</span>
  </figcaption>
</figure>

## Devices

| Device | Denoiser | If it is not available |
| --- | --- | --- |
| `cpu` | Open Image Denoise on the CPU | |
| `vulkan` | vk_oidn 0.2.0, the same network on the GPU | The CPU |
| `metal` | Open Image Denoise on the GPU | The CPU |

PrismRT prints which denoiser it uses. All of them give nearly the same image.

If vk_oidn fails (out of GPU memory, a lost device), PrismRT prints a warning and denoises on the CPU, then and for the rest of the process. NaN and infinite pixels of a render reach vk_oidn as 0. The Metal device does the same with OIDN's Metal device.

## Memory

Open Image Denoise, on the CPU and with Metal, denoises an image that needs more than `prism:denoise:memoryBudgetMiB` of working memory in overlapping tiles. The default is 1024 MiB. On the CPU the image is the same, value for value.

- A lower limit takes longer, because the tiles overlap. A higher one is faster for large images.
- 0 is no limit. Open Image Denoise then splits only images of more than 4.7 million pixels.
- 512 is the smallest limit that has an effect: 1 to 511 count as 512, because the smallest tiles need nearly as much.
- The limit is the denoiser's own working memory, not that of the whole process. The images themselves and the memory of the system's libraries come on top.
- With Metal, graphics memory that Open Image Denoise does not count comes on top, several times as much, for the colour and for each prefiltered guide. With a limit, also the default one, PrismRT releases each guide's part after its use, which about halves the memory. With 0 it keeps them, which is faster when one session renders many frames in a row. For still less memory, set the limit to 512 or turn `prism:denoise:prefilter` off. An image denoised in tiles can differ slightly.
- In a viewport a new limit applies to the next denoise. The render goes on.

vk_oidn does not read this setting. At 1920x1080 it needs about 1.5 GiB of GPU memory with `--denoise-prefilter` (the default), or 385 MiB without it. When PrismRT denoises a Vulkan render on the CPU, the limit applies.

## In a viewport

- The displayed image is denoised every `interval` passes, and again when the render converges or pauses. `prefilter` applies only when the render converges or pauses.
- The `color` AOV that a Hydra host reads (`HdRenderBuffer::Map`) is the same denoised image, in any colour format the host allocates. Between denoises it is the last denoise, up to `interval` passes behind the render; after a camera move it is the raw colour until the next denoise. The render statistic `denoisedSamples` gives the passes the last denoise read, 0 before the first. A converged render always holds its final denoise.
- The accumulation itself stays raw, and so does the rest of the render: the light AOVs, the albedo and the ids. For the raw colour and the denoised one side by side, turn `prism:denoise:enabled` off and bind the `denoised` AOV.
- The denoiser does not run on the preview during camera moves. The `filtered` preview has a filter of its own ([Previews while moving](previews.md)).

## Environment variables

| Variable | Effect |
| --- | --- |
| `PRISM_DENOISE_MEMORY_BUDGET_MIB` | The default of `prism:denoise:memoryBudgetMiB` |
| `PRISM_GPU_DENOISER=cpu` | Denoises on the CPU |
| `PRISM_VK_OIDN_WEIGHTS=<folder>` | The folder of the prefilter weights; default `vk_oidn/` beside the prism library. The package launchers clear it |
| `VK_OIDN_COOPMAT=0` or `1` | vk_oidn without or with cooperative matrices |
| `VK_OIDN_PROFILE=1` | Prints vk_oidn's GPU times |

## Limitations

- The denoiser does not know about motion blur.
- The normal guide does not contain normal maps, so the denoiser can soften their detail.
- Asking for denoising in a build without it is an error on the command line and a warning in Hydra, which then shows the raw colour.

<figure class="pr-compare" markdown="span">
  ![The bathroom from 2 samples per pixel, denoised: smooth, with soft detail](images/guides/denoise_2spp.jpg){ loading=lazy data-label="2 spp, denoised" }
  ![The bathroom at 4096 samples per pixel, not denoised](images/guides/denoise_reference.jpg){ loading=lazy data-label="4096 spp" }
  <figcaption markdown="span">With very few samples, the denoiser has to guess: compare the shadows and the small objects with a 4096-sample render.
    <span data-k="Device">Vulkan; the 4096-sample render is not denoised</span>
    <span data-k="Author">nacimus</span>
    <span data-k="Licence">[CC BY 3.0](https://creativecommons.org/licenses/by/3.0/)</span>
    <span data-k="Source">"Salle de bain" ([source](https://blendswap.com/blends/view/73937)), via [Benedikt Bitterli's rendering resources](https://benedikt-bitterli.me/resources/), as a Mitsuba scene</span>
  </figcaption>
</figure>

To choose between samples and denoising, see [Faster renders](performance_tuning.md).
