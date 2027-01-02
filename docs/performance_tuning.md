# Faster renders

How to get a clean image sooner.

| Goal | Do this |
| --- | --- |
| Quick preview | `--spp 16 --denoise replace` and a small image size |
| Final image | Keep adaptive sampling on and set `--spp` to the maximum you accept |
| Fixed time | `--time-limit SECONDS` |
| Large image or many samples | A GPU: `--device vulkan` or `--device metal` |
| Scene too large for the GPU | `--device cpu` |

The command line prints the load time and the sampling time. Find out which one is long before you change settings.

## Compare settings correctly

Use `--adaptive-threshold 0`, a fixed `--spp` and a fixed `--seed`. Change one setting at a time, on the same device.

## Load time

- The first render of a scene prepares textures and compiles materials and shaders. Later renders use the [caches](caches.md). Keep them on a fast local disk.
- A short render of a new scene can finish sooner on the CPU, because the GPU must compile shaders first.
- Use textures no larger than the image needs.
- Keep the default `--compile-mode auto`: it folds the material parameters that no material changes into the compiled code.
- Use instances for repeated geometry. They share one copy in memory.
- Reduce `--subdivision-level` and `--displacement-level` for previews. Each subdivision level multiplies the face count by four.
- `--bvh-quality` sets the build quality on the CPU. High quality builds slower and can trace faster.
- The first GPU image of a scene waits for shaders. [The first GPU image](gpu_startup.md) says how to shorten the wait.

## Sampling

- **Samples.** Four times the samples halve the noise.
- **Adaptive sampling** stops each pixel when its error is below `--adaptive-threshold`. A lower threshold gives a cleaner image and a longer render. See [Adaptive sampling](hydra_settings.md#adaptive-sampling-and-time-limit).
- **Image size.** Use `--data-window` to render a part of a large image.
- **Motion blur.** Turn it off with `--motion-blur false` while you work on lighting.
- **Subsurface.** `--sss-fallback true` renders subsurface as diffuse, for previews.
- **Path depth.** Reduce `--max-depth` only if the scene needs few bounces. Glass, interiors and subsurface need many.
- **Volumes.** `--max-volume-depth` limits the scattering in [volumes](volumes.md). A low value is faster but darkens thick clouds and smoke.

## Denoising

[Denoising](denoising.md) gives a usable image with far fewer samples. It cannot restore detail that the samples did not capture, so add samples if the result looks too soft. Use `--denoise aov` to keep the raw colour in the EXR.

## Fireflies

<figure class="pr-compare" markdown="span">
  ![A lantern behind glass on a backdrop, with bright speckles on the wall and floor](images/guides/fireflies_plain.jpg){ loading=lazy data-label="Plain" }
  ![The same lantern with --max-indirect-radiance 10: no speckles, and the caustics are gone](images/guides/fireflies_clamp.jpg){ loading=lazy data-label="Indirect clamp 10" }
  <figcaption markdown="span">`--max-indirect-radiance 10` removes the fireflies, but also the caustics that the textured glass throws on the wall.
    <span data-k="Device">Vulkan, 256 samples per pixel, not denoised</span>
    <span data-k="Author">Poly Haven</span>
    <span data-k="Licence">CC0</span>
    <span data-k="Source">"Lantern 01" from [Poly Haven](https://polyhaven.com/)</span>
    <span data-k="About">On a studio backdrop</span>
  </figcaption>
</figure>

Isolated bright pixels come from rare paths that carry much light. Try these in order:

1. Make small, bright lights larger, or move them out from behind glass.
2. Increase the roughness of very smooth surfaces a little.
3. Check that `--mnee` is `auto`. It connects surfaces to small lights through smooth glass that is a triangle mesh; analytic USD spheres of glass are skipped.
4. Set `--caustic-pass on` (`auto` does the same) for caustics on rough surfaces.
5. Set `--max-indirect-radiance`. This removes energy, so caustics and bright reflections get darker.

<figure class="pr-compare" markdown="span">
  ![A glass ball on a floor, its shadow dark with a few bright speckles](images/guides/mnee_off.jpg){ loading=lazy width="1600" height="1000" data-label="--mnee off" }
  ![The same ball with a bright, clean caustic in its shadow](images/guides/mnee_auto.jpg){ loading=lazy width="1600" height="1000" data-label="--mnee auto" }
  <figcaption markdown="span">A sphere light of 5 mm radius above a solid glass ball (a mesh, smooth, IOR 1.5). 256 samples per pixel on Vulkan, not denoised. Without MNEE, the path tracer almost never reaches the light through the glass, and the caustic is a few speckles.</figcaption>
</figure>

The caustic pass and MNEE work on clear or tinted glass without dispersion.

[Render settings](hydra_settings.md#paths-prismpaths) lists the ranges of these options, the cases where they do not apply, and the light selection modes.

## Curves and hair

`--curve-acceleration` sets how [cubic curves](curves.md) are stored. `compact` takes less memory and is slower. `fast` takes more memory on a GPU and traces faster there; on the CPU it is the same as `balanced`, the default. The picture is the same.

## CPU threads

`--threads` limits the CPU threads of a render and its loading. In usdview and other viewports, a CPU render leaves two threads free for the program: `prism:device:cpuReservedThreads` changes the number. On Windows, `prism:device:cpuWorkerPriority` set to `below` keeps other programs responsive during a render. The command line reads both settings too, and has `--cpu-reserved-threads` and `--cpu-worker-priority`; without them it renders with every thread.

## GPU memory

When the textures exceed the GPU budget, and in final images also when they are large, PrismRT loads only the mip levels that the camera needs. If these do not fit either, it reduces the texture resolution and prints a message. If the GPU has free memory, raise `--gpu-texture-budget-mib`. Keep `--texture-streaming` on for scenes with many large textures. See [GPU memory](devices.md#gpu-memory).

To use less memory on every device, set `--texture-size-limit`, for example to 2048: larger textures then render from a smaller mip level. In usdview and other viewports, `prism:materials:viewportTextureSizeLimit` (`PRISM_VIEWPORT_TEXTURE_SIZE_LIMIT`) sets a limit for the viewport alone, and the final frames keep the full textures. See [Texture size limit](hydra_settings.md#texture-size-limit).

## usdview

Use a GPU device and a smaller window. If the first frame is slow, the device is compiling shaders. The next session uses the cached result.

While the camera moves, the viewport shows a quick preview. If it stutters, use the `filtered` preview (`prism:preview:mode`, the default) or allow a smaller one with `prism:preview:minScale`. `pathTraced` shows all of the light but is coarser or slower. [Previews while moving](previews.md) compares the two.
