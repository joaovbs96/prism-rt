# Render settings

Every render setting, with its default, command-line flag and environment variable. The settings work in usdview and other Hydra hosts, on the command line, and as `prism:*` attributes of a USD `RenderSettings` prim.

```usda
def RenderSettings "Final" {
    int prism:sampling:samples = 512
    string prism:color:workingSpace = "acescg"
}
```

**Precedence:** command-line flag, then `RenderSettings` attribute, then environment variable, then default. A variable in the Default column sets the default. Exceptions: the command line does not read `motionBlur` or the cache settings from a `RenderSettings` prim.

A `prism:` attribute that is not a setting is ignored with a warning. With the CLI's `--strict` it is an error.

Hydra hosts build their settings UI from the delegate's descriptors, which list every setting; with `PRISM_HYDRA_SETTINGS=basic` (the usdview launchers set it) they list only the everyday settings. Every setting works in any host by its key either way. In usdview, **Prism > Render Settings...** lists all of them; other hosts can read the full list, as JSON with each setting's group, label, type, default, choices and, for numbers, range, from the read-only setting `prism:device:settingDescriptors`.

For Houdini's Solaris there are ready-made dialogs with these settings: see [Houdini](#houdini).

The **Range** column gives the values a numeric setting takes: values outside it are clamped, except where the Meaning says otherwise. The slider and step are hints for editors. The JSON list carries them as the optional keys `min`, `max`, `softMin`, `softMax` and `step` of a numeric (`int` or `float`) descriptor, each present only when the setting has that bound; a host that ignores them keeps working. The **Change** column tells what a Hydra viewport does when the setting changes:

| Change | Meaning |
| --- | --- |
| Restart | The accumulation starts again |
| Resume | The render continues, or stops if it has reached the new limit |
| Textures | The GPU textures are prepared again |
| Materials | Every material is prepared again |
| Meshes | Every mesh is converted or built again |
| Curves | The curves are built again, and the meshes with them |
| Scene | The scene is built again |
| None | The setting applies from now on and the render continues |

In C++ and Python, the settings are fields of [`RenderSettings`](sdk.md) and the option structures. [Settings by front end](settings_reference.md) lists each setting's CLI flag, `prism:` key, C++ field and Python attribute.

In the CLI flag column, "Hydra" marks a setting that only exists in Hydra hosts. Some flags are named differently from their setting, such as `--max-indirect-radiance` for `indirectClamp` and `--rr-min-depth` for `rouletteDepth`: search this page for either name.

## Sampling (`prism:sampling:*`)

| Setting | Default | Range | CLI flag | Change | Meaning |
| --- | --- | --- | --- | --- | --- |
| `prism:sampling:samples` | 2048 | 1 and up (slider 1 to 4096) | `--spp` | Resume | Samples per pixel. With adaptive sampling, the maximum per pixel |
| `prism:sampling:seed` | 0 | | `--seed` | Restart | Random seed |
| `prism:sampling:adaptiveThreshold` | 0.01 | 0 and up (slider 0 to 0.1, step 0.001) | `--adaptive-threshold` | Restart | A pixel stops when its error estimate is below this. Lower is cleaner and slower; 0 turns [adaptive sampling](#adaptive-sampling-and-time-limit) off |
| `prism:sampling:adaptiveMinSamples` | 64 | 1 and up | `--adaptive-min-samples` | Restart | Samples before a pixel may stop |
| `prism:sampling:timeLimitSeconds` | 0 | 0 and up | `--time-limit` | Resume | [Time limit](#adaptive-sampling-and-time-limit) in seconds; 0 is none |
| `prism:sampling:indirectClamp` | 0 | 0 and up | `--max-indirect-radiance` | Restart | Limits light that arrives after a bounce; 0 is off. See [Clamps](#clamps) |
| `prism:sampling:directClamp` | 0 | 0 and up | `--max-direct-radiance` | Restart | Limits light seen directly or lighting the first surface; 0 is off |
| `prism:sampling:sampleClamp` | 0 | 0 and up | `--max-sample-radiance` | Restart | Limits each whole camera sample; 0 is off |
| `prism:sampling:pixelCenters` | false (`PRISM_PIXEL_CENTERS`) | | `--pixel-centers` | Restart | Sends every camera ray through the pixel centre. No anti-aliasing; for [baking](python.md#baking-the-data-mode) |
| `prism:sampling:pixelFilter` | `blackmanHarris` (`PRISM_PIXEL_FILTER`) | | `--pixel-filter` | Restart | How the samples of a pixel are spread: `blackmanHarris` or `box`. See [Pixel filter](#pixel-filter). No effect with `pixelCenters` |
| `prism:sampling:sobolGroups` | 4 | 4 and up | `--sobol-groups` | Restart | Groups of four path dimensions that use Sobol points; later ones are random. At least 4 |

<figure class="pr-compare" markdown="span">
  ![The Cornell box at 4 samples per pixel, very grainy](images/guides/samples_4.jpg){ loading=lazy data-label="4 spp" }
  ![At 32 samples per pixel, less grain](images/guides/samples_32.jpg){ loading=lazy data-label="32 spp" }
  ![At 256 samples per pixel, almost clean](images/guides/samples_256.jpg){ loading=lazy data-label="256 spp" }
  <figcaption markdown="span">`samples` 4, 32 and 256, with adaptive sampling off (`--adaptive-threshold 0`): more samples, less noise. Scene: `assets/scenes/CornellBox.usda`, on the CPU.</figcaption>
</figure>

## Paths (`prism:paths:*`)

| Setting | Default | Range | CLI flag | Change | Meaning |
| --- | --- | --- | --- | --- | --- |
| `prism:paths:maxDepth` | 32 | 1 and up (slider 1 to 64) | `--max-depth` | Restart | Maximum path length: 1 is emission only, 2 adds direct light, 3 adds the first indirect bounce. Cutouts and smooth thin walls do not count |
| `prism:paths:rouletteDepth` | 4 | 0 and up (slider 0 to 16) | `--rr-min-depth` | Restart | Depth at which Russian roulette starts |
| `prism:paths:maxVolumeDepth` | 1024 | 0 to 1024 | `--max-volume-depth` | Restart | Scattering events in volumes (density grids) per path, counted apart from `maxDepth`. 0: volumes only attenuate; 1: single scattering. A low value darkens thick volumes. The media of surfaces (subsurface scattering, coloured glass) are not limited by it |
| `prism:paths:rouletteMode` | `clamped` | | `--roulette-mode` | Restart | How likely a path is to continue. `clamped`: its weight, limited to 0.05 to 0.95. `unclamped`: no upper limit. Scattering in volumes, subsurface and other media never has the upper limit |
| `prism:paths:lightSelection` | `all` | | `--light-selection` | Restart | `all`: sample every light at the first hit in scenes with at most 3 analytic lights, else as `spatial`. `spatial`: one light, by its estimated contribution. `power`: one light, by its power |
| `prism:paths:environmentSampling` | `mis` | | `--environment-sampling` | Restart | `mis`: sample the environment as a light. `bsdf`: material sampling only |
| `prism:paths:neeMinProbability` | 0 | 0 to 1 (slider 0 to 1, step 0.01) | `--nee-probability-min` | Restart | Above 0, dim paths sample lights with a lower probability, at least this one. Faster samples, more noise |
| `prism:paths:neeFromDepth` | 2 | 0 and up (slider 0 to 16) | `--nee-from-depth` | Restart | First depth at which `neeMinProbability` applies |
| `prism:paths:emissiveSphereNee` | true | | `--emissive-sphere-nee` | Restart | Samples emissive spheres as lights. Less noise from small spheres |
| `prism:paths:separateDome` | true | | `--separate-dome` | Restart | Samples the dome and one other light where a single light would be chosen. Less noise when both light the scene, for one more shadow ray |
| `prism:paths:domeFolding` | false | | `--dome-folding` | Restart | Moves dome samples from below opaque surfaces to above them. Less noise under a dome |
| `prism:paths:mediumGuiding` | true | | `--medium-guiding` | Restart | Samples lights through the surface of a scattering medium. Less noise in subsurface scattering and fog |
| `prism:paths:mnee` | `auto` (`PRISM_MNEE`) | | `--mnee` | Restart | Finds small lights through smooth solid glass, such as a bulb in a globe. `auto`: when the scene has such a light and such glass. `on`: always. `off`: never. Not for dome, distant or point lights. Only glass that is a triangle mesh counts: analytic USD spheres of glass are skipped. Off in scenes with [volumes](site/usd_support.md#volumes) |
| `prism:paths:causticPass` | `off` (`PRISM_CAUSTIC_PASS`) | | `--caustic-pass` | Restart | Traces [caustics](#caustic-pass) from the lights. `auto` and `on` do the same: use it when the scene has a small light and a smooth material |
| `domeLightCameraVisibility` | true | | `--dome-camera-visibility` | Restart | Shows the dome to the camera. A hidden dome still lights the scene, and its pixels have alpha 0, also behind glass ([Transparent background](#transparent-background)). On a `RenderSettings` prim, the attribute is `prism:domeLightCameraVisibility` |

These settings change the noise and speed, not the converged image, except `maxDepth`, `maxVolumeDepth` and `domeLightCameraVisibility`. `mediumGuiding` can also change the image when a clamp is on.

<figure class="pr-compare" markdown="span">
  ![Only the ceiling light is visible on black](images/guides/max_depth_1.jpg){ loading=lazy data-label="maxDepth 1" }
  ![Direct light only: hard black shadows and a black ceiling](images/guides/max_depth_2.jpg){ loading=lazy data-label="2" }
  ![One bounce: the ceiling lit, colour bleeding from the walls](images/guides/max_depth_3.jpg){ loading=lazy data-label="3" }
  ![All bounces: brighter, softer shadows](images/guides/max_depth_32.jpg){ loading=lazy data-label="32" }
  <figcaption markdown="span">`maxDepth` 1 (emission only), 2 (direct light), 3 (one bounce) and 32, the default, at 512 samples per pixel. Scene: `assets/scenes/CornellBox.usda`, on the CPU.</figcaption>
</figure>

<figure class="pr-compare" markdown="span">
  ![The ring on a floor, with the sky behind](images/guides/subdivision_2.jpg){ loading=lazy data-label="domeLightCameraVisibility true" }
  ![The same, with black where the sky was](images/guides/dome_hidden.jpg){ loading=lazy data-label="false" }
  <figcaption markdown="span">`domeLightCameraVisibility` true and false: the hidden dome still lights the ring and its reflections. Its pixels have alpha 0; formats without alpha show them black. A torus cage of 60 quads (Catmull-Clark) on a floor under a sky dome.
    <span data-k="Device">CPU, denoised</span>
    <span data-k="Environment">"Kloofendal 48d Partly Cloudy (Pure Sky)" from [Poly Haven](https://polyhaven.com/) (CC0)</span>
  </figcaption>
</figure>

## Geometry (`prism:geometry:*`)

| Setting | Default | Range | CLI flag | Change | Meaning |
| --- | --- | --- | --- | --- | --- |
| `prism:geometry:subdivisionLevel` | 2 (`PRISM_SUBDIVISION_LEVEL`) | 0 to 6 | `--subdivision-level` | Meshes | Level of subdivision surfaces, 0 to 6 |
| `prism:geometry:subdivisionMaxFaces` | 65536 (`PRISM_SUBDIVISION_MAX_FACES`) | 1 and up | `--subdivision-max-faces` | Meshes | Faces one mesh may refine to. Denser meshes use a lower level |
| `prism:geometry:subdivisionBudgetFaces` | 25165824 (`PRISM_SUBDIVISION_BUDGET_FACES`) | 1 and up | `--subdivision-budget-faces` | Meshes | Faces all refined meshes may add up to. Above it, the densest meshes lose levels first |
| `prism:geometry:displacementLevel` | 4 (`PRISM_DISPLACEMENT_LEVEL`) | 0 to 6 | `--displacement-level` | Meshes | Subdivision level of displaced meshes, 0 to 6 |
| `prism:geometry:displacementMaxFaces` | 262144 (`PRISM_DISPLACEMENT_MAX_FACES`) | 1 and up | `--displacement-max-faces` | Meshes | Faces one displaced mesh may refine to |
| `prism:geometry:defaultCurveWidth` | 1 (`PRISM_DEFAULT_CURVE_WIDTH`) | above 0 | `--default-curve-width` | Curves | Diameter, in scene units, of BasisCurves that author no widths (each such prim is reported once). A value that is not above 0 is not clamped: Hydra warns once and keeps the previous width |
| `prism:geometry:curveAcceleration` | `balanced` (`PRISM_CURVE_ACCELERATION`) | `compact`, `balanced`, `fast` | `--curve-acceleration` | Curves | The acceleration structure of cubic curves: less memory or faster rays. The shape is the same. `compact` takes about 0.6 times the memory of `balanced`, `fast` about 1.8 times on a GPU; on the CPU `fast` is the same as `balanced`. Linear curves ignore it. Another name: Hydra warns and keeps the previous value |
| `prism:geometry:sharedTangents` | `auto` (`PRISM_SHARED_TANGENTS`) | | `--shared-tangents` | Meshes | Averages the tangents of the faces around each mesh vertex, and merges the vertices that are then equal, which saves memory. `auto` is the same as `on`; `off`: each triangle keeps its own tangents in Hydra, and the command line and the SDK average over the vertices the mesh has as authored. Triangle lists and OBJ files of the built-in loader always keep their vertices |
| `prism:geometry:bvhQuality` | `auto` (`PRISM_BVH_QUALITY`) | | `--bvh-quality` | Meshes | Build quality of the CPU device's BVH: `low`, `medium` or `high`. Higher builds slower and can trace faster. `auto` is `medium` in Hydra and for deforming meshes, else `high` |
| `prism:geometry:honorDoubleSided` | false | | `--honor-double-sided` | Scene | Hides back faces of meshes with `doubleSided = false`, unless their material transmits light |
| `prism:geometry:motionBlur` | true | | `--motion-blur` | Scene | [Motion blur](motion_blur.md) while the shutter of the camera is open. The command line ignores this setting on a RenderSettings prim: use the option |
| `prism:geometry:backdrop` | `none` (`PRISM_BACKDROP`) | | `--backdrop` | Scene | Puts the scene on a [studio backdrop](backdrop.md) with its own lights: `none`, `light` or `dark` |
| `prism:geometry:backdropShape` | `cyclorama` | | `--backdrop-shape` | Scene | Shape of the backdrop: `cyclorama` (the floor curves up into the wall) or `wall` (a flat wall in a sharp corner). An unknown name warns and keeps the previous shape |
| `prism:geometry:backdropUpAxis` | `y` | | `--backdrop-up-axis` | Scene | Up axis of the backdrop: `y` or `z`. Hosts pass the stage's `upAxis`; the command line reads it from the stage |
| `prism:geometry:backdropAzimuth` | 0 | any (slider -180 to 180, step 1) | `--backdrop-azimuth` | Scene | Turns the backdrop and its key light about the up axis, in degrees, counter-clockwise seen from above, from the quarter turn that faces the render camera |
| `prism:geometry:backdropLightBounce` | `color` | | `--backdrop-light-bounce` | Scene | Light the subject bounces to the backdrop: `color` (physically correct) or `neutral` (as bright, without the subject's colour; [Light bounce](backdrop.md#light-bounce)). An unknown name warns and keeps the previous value |
| `prism:geometry:sphereBatching` | false | | Hydra | Scene | Experimental: groups spheres in batches of up to 1024 |
| `prism:geometry:hiddenGeometryBudgetMiB` | 0 | 0 and up | Hydra | None | Memory kept for hidden meshes; 0 is unlimited |

<figure class="pr-compare" markdown="span">
  ![A faceted red ring: the cage itself](images/guides/subdivision_0.jpg){ loading=lazy data-label="subdivisionLevel 0" }
  ![The ring rounder, with a few facets left](images/guides/subdivision_1.jpg){ loading=lazy data-label="1" }
  ![A smooth ring](images/guides/subdivision_2.jpg){ loading=lazy data-label="2" }
  <figcaption markdown="span">`subdivisionLevel` 0, 1 and 2, the default. A torus cage of 60 quads (Catmull-Clark) on a floor under a sky dome.
    <span data-k="Device">CPU, denoised</span>
    <span data-k="Environment">"Kloofendal 48d Partly Cloudy (Pure Sky)" from [Poly Haven](https://polyhaven.com/) (CC0)</span>
  </figcaption>
</figure>

## Materials (`prism:materials:*`)

| Setting | Default | Range | CLI flag | Change | Meaning |
| --- | --- | --- | --- | --- | --- |
| `prism:materials:textureFiltering` | `filtered` | | `--texture-filtering` | Restart | `filtered`: mipmapped, anisotropic; the opacity of cutouts is always read at full resolution, or at the finest level that the texture size limit and the GPU texture budget allow. `bilinear`: everything at that resolution |
| `prism:materials:compileMode` | `auto` (`PRISM_MDL_COMPILE_MODE`) | | `--compile-mode` | Materials | How materials share programs. `auto`: smallest, fastest code. `class`: fewest programs, for many variants of one shader. `shared`: one program per shader, without the parts no material uses |
| `prism:materials:materialxRepairs` | `all` (`PRISM_MATERIALX_REPAIRS`) | | `--materialx-repairs` | Materials | The [MaterialX repairs](materialx_compatibility.md#switching-repairs-off) to apply: `all`, `none`, or a list such as `-thin-walled` |
| `prism:materials:sssFallback` | false (`PRISM_SSS_FALLBACK`) | | `--sss-fallback` | Materials | Renders subsurface scattering as diffuse |
| `prism:materials:untaggedColors` | `lin_rec709` (`PRISM_UNTAGGED_COLORS`) | | `--untagged-colors` | Scene | How [colours without a colour space](color_management.md#untagged-colours) are read: `lin_rec709` or `working` |
| `prism:materials:mediaUnits` | `scene` (`PRISM_MEDIA_UNITS`) | | `--media-units` | Materials | [Units of media](site/media_units.md) lengths: `scene` units, or `auto` for each specification's unit |
| `prism:materials:metersPerUnit` | 0 | 0 and up | `--meters-per-unit` | Scene | Metres per scene unit, for `auto` media units. 0: the CLI reads the file; a Hydra host must set it, else it is 0.01 |
| `prism:materials:textureSizeLimit` | 0 (`PRISM_TEXTURE_SIZE_LIMIT`) | 0 and up | `--texture-size-limit` | Textures | The most texels on the larger side of a texture; 0 is no limit. See [Texture size limit](#texture-size-limit) |
| `prism:materials:viewportTextureSizeLimit` | 0 (`PRISM_VIEWPORT_TEXTURE_SIZE_LIMIT`) | 0 and up | Hydra | Textures | The limit of interactive hosts (Hydra's `enableInteractive`, on by default) in its place; 0 is the same limit. Batch hosts do not use it |
| `prism:materials:gpuTextureBudgetMiB` | 0 (`PRISM_GPU_TEXTURE_BUDGET_MIB`) | 0 and up | `--gpu-texture-budget-mib` | Textures | GPU memory for textures, at least 64; 0 is 45% of the device's memory. Textures above it load the levels that the camera needs, or lose resolution |
| `prism:materials:gpuTextureFilter` | `hardware` (`PRISM_GPU_TEXTURE_FILTER`) | | `--gpu-texture-filter` | Textures | `hardware`: the GPU's sampler. `reference`: the CPU's filter, slower, for comparisons |
| `prism:materials:gpuTexturePrecision` | 8 (`PRISM_GPU_TEXTURE_PRECISION`) | 8 or 16 | `--gpu-texture-precision` | Textures | Bits per channel of 8-bit textures with mip levels: 8 or 16. 16 matches the CPU and uses twice the memory |
| `prism:materials:textureStreaming` | true (`PRISM_GPU_TEXTURE_STREAMING=0` turns it off) | | `--texture-streaming` | Textures | GPU devices: textures above the budget, and in final images also more than 256 MiB of textures that fit, load only the mip levels that the camera needs. Off: textures that fit are whole, and else the largest are halved until they fit |
| `prism:materials:textureStreamingPrepass` | false (the CLI always does it) | | Hydra | Restart | Final frames: waits for the GPU instead of showing a preview, and loads textures for the frame's camera alone, so that they are repeatable |
| `prism:materials:refoldDelay` | 2 | 0 and up | Hydra | None | Seconds after the last edit before edited materials are optimised again; 0 never does it |
| `prism:materials:resourceRevision` | 0 | | Hydra | Materials | Increase it to reload all material files and domes. To reload one texture, see [Third-party hosts](hydra_internals.md#third-party-hosts) |

### Texture size limit

`prism:materials:textureSizeLimit` keeps a scene with large textures light, on every device. PrismRT leaves out the mip levels of a texture whose larger side is above the limit, and renders from the first level that fits: with a limit of 1024, a texture of 4096 x 2048 texels renders as one of 1024 x 512. The CPU and the GPU leave out the same levels. OpenUSD and Hydra have no setting for this.

- The limit applies to the images that materials read. Each UDIM tile is limited on its own. The opacity of cutouts is limited as well, so fine leaves and holes lose detail with a small limit.
- Domes, light textures and displacement keep their full size, because they change the light and the shape of the scene. A file that a light and a material share is loaded for each: whole for the light, limited for the material.
- Materials that ask for the size of a texture still get the size of its file.
- PrismRT still prepares the whole texture in its cache, so a change of the limit needs no new preparation.
- The limit does not replace the [GPU texture budget](devices.md#gpu-memory), which can lower the resolution further.

To work with a light scene and render the final frames in full, set `prism:materials:viewportTextureSizeLimit` alone: interactive hosts such as usdview use it, and batch hosts and the command line do not. The two limits are independent: the viewport's limit replaces the other one there, also when it is larger.

`compileMode`, `materialxRepairs`, `sssFallback`, `untaggedColors` and `mediaUnits` apply to the whole process.

<figure class="pr-compare" markdown="span">
  ![A wax horse statue, translucent and warm](images/guides/sss_traced.jpg){ loading=lazy data-label="sssFallback false" }
  ![The same statue, opaque and white](images/guides/sss_fallback.jpg){ loading=lazy data-label="true" }
  <figcaption markdown="span">`sssFallback` false and true on a wax material.
    <span data-k="Device">CPU, denoised</span>
    <span data-k="Author">Poly Haven</span>
    <span data-k="Licence">CC0</span>
    <span data-k="Source">"Horse Statue 01" from [Poly Haven](https://polyhaven.com/a/horse_statue_01)</span>
    <span data-k="About">With a wax material, on a generated backdrop</span>
  </figcaption>
</figure>

## Device (`prism:device:*`)

| Setting | Default | Range | CLI flag | Change | Meaning |
| --- | --- | --- | --- | --- | --- |
| `prism:device:type` | `auto` (`PRISM_DEVICE`) | | `--device` | Scene | `auto`, `cpu`, `vulkan` or `metal`. The renderer does not read the host's `gpuEnabled` create argument, which concerns the host's own GPU use: this setting picks the device. See [Render devices](devices.md) |
| `prism:device:cacheEnabled` | true (`PRISM_CACHE=off` sets false) | | `--no-cache` | None | `false` turns the [caches](caches.md) off for the whole process |
| `prism:device:cacheBudgetGB` | 0 (`PRISM_DISK_CACHE_GB`) | 0 to 1048576 | `--cache-budget-gb` | None | Size limit of the texture and material caches in GiB; 0 is automatic |
| `prism:device:shaderCacheBudgetGB` | 0 (`PRISM_SHADER_CACHE_GB`) | 0 to 1048576 | `--shader-cache-budget-gb` | None | Size limit of the shader caches in GiB; 0 is automatic |
| `prism:device:sessionCacheGB` | 0 (`PRISM_SESSION_CACHE_GB`) | 0 to 1048576 | `--session-cache-gb` | None | GiB one process may add to the texture and material caches; 0 is unlimited |
| `prism:device:cacheMaxAgeDays` | -1 (`PRISM_CACHE_MAX_AGE_DAYS`) | -1 to 36500 | `--cache-max-age-days` | None | Days before unused texture and material files are removed. 0 keeps them; -1 means 30 |
| `prism:device:shaderCacheMaxAgeDays` | -1 (`PRISM_SHADER_CACHE_MAX_AGE_DAYS`) | -1 to 36500 | `--shader-cache-max-age-days` | None | The same for shader files; -1 means 60 |
| `prism:device:cacheRecentUseHours` | -1 (`PRISM_CACHE_RECENT_USE_HOURS`) | -1 to 36500 | `--cache-recent-use-hours` | None | Files used within this many hours stay even above the size limit. 0 turns this off; -1 means 24 |
| `prism:device:cacheMinFreeGB` | 0 (`PRISM_CACHE_MIN_FREE_GB`) | 0 to 1048576 | `--cache-min-free-gb` | None | Disk space the caches leave free, in GiB; 0 is automatic |
| `prism:device:gpuPreparationPreview` | true (`PRISM_GPU_PREPARATION_PREVIEW`) | | Hydra | None | Renders on the CPU while the GPU prepares the scene |
| `prism:device:cpuReservedThreads` | 2 (`PRISM_CPU_RESERVED_THREADS`) | 0 to 1024 | `--cpu-reserved-threads` | None | CPU threads a render leaves free for the host, 0 or more (at least one thread always renders). The command line leaves none free unless a flag, a RenderSettings prim or the variable says so. A value outside the range is not clamped in Hydra, which warns once and keeps the previous count; the command line and a RenderSettings prim there report an error for a negative one. C++ and Python: only `start()` reads it and `prism:device:cpuWorkerPriority`, also from a RenderSettings prim; `render()` uses every thread that `Limits::threads` allows. The image is the same |
| `prism:device:cpuWorkerPriority` | `normal` (`PRISM_CPU_WORKER_PRIORITY`) | | `--cpu-worker-priority` | None | `normal` or `below`: the CPU render threads' priority on Windows. `below` keeps other programs responsive at some cost in render speed on a busy machine. The image is the same; no effect on other platforms |
| `prism:device:gpuPreparationPreviewMaxMiB` | 8192 (`PRISM_GPU_PREPARATION_PREVIEW_MAX_MIB`) | 0 and up | Hydra | None | Skips that preview for scenes with more CPU geometry than this; 0 never skips |
| `prism:device:backgroundPreparation` | `publish` | | Hydra | None | What PrismRT prepares between the host's calls: `off`, `publish` or `full`. See [Third-party hosts](hydra_internals.md#third-party-hosts) |

A `RenderSettings` prim cannot set the cache limits, only the host, the command line and the environment. All sizes are in GiB: the `GB` in the names means GiB. [Caches](caches.md#settings) has the automatic values.

## Denoise (`prism:denoise:*`)

See [Denoising](denoising.md).

In Hydra the default of `prism:denoise:enabled` follows Hydra's `enableInteractive` setting: an interactive host (`enableInteractive` true or not set, as usdview) shows the denoised colour; a batch host (`enableInteractive` false, as usdrecord) gets the raw colour, the image the command line and the SDK give by default. A value the host sets and a `RenderSettings` prim's value take precedence over this default in both directions, as for every setting; a value the host sets counts even when it equals the current one, so it stays when `enableInteractive` changes later. An empty value from the host returns to the prim's value, else to this default. The viewport's first denoise comes after `prism:denoise:interval` passes (16 by default), so the first noisy passes are shown raw; a render that converges sooner, or a paused one, is denoised at once.

| Setting | Default | Range | CLI flag | Change | Meaning |
| --- | --- | --- | --- | --- | --- |
| `prism:denoise:enabled` | true in an interactive Hydra host, else false | | `--denoise none\|aov\|replace` | Restart | Denoises the colour. `aov` adds a `denoised` EXR layer; `replace`, or true on a prim, writes the denoised colour instead of the raw one. In Hydra, true makes the `color` AOV the denoised colour; false with a bound `denoised` AOV gives the raw colour and the denoised one, as `aov` |
| `prism:denoise:interval` | 16 | 1 and up | Hydra | Resume | Passes between denoised updates of the viewport |
| `prism:denoise:quality` | `high` | | `--denoise-quality` | Resume | `fast`, `balanced` or `high` |
| `prism:denoise:prefilter` | true | | `--denoise-prefilter` | Resume | Denoises the albedo and normal guides first. Better detail, more time |
| `prism:denoise:memoryBudgetMiB` | 1024 (`PRISM_DENOISE_MEMORY_BUDGET_MIB`) | 0 and up | `--denoise-memory-budget-mib` | Resume | Working memory of the denoiser itself (Open Image Denoise, on the CPU and with Metal). 0 is unlimited; 512 is the smallest that has an effect. Larger images are denoised in tiles. The Vulkan denoiser does not read it. See [Memory](denoising.md#memory) |

## Preview (`prism:preview:*`)

The image a viewport shows while you move the camera, before the full render. [Previews while moving](previews.md) compares the modes.

| Setting | Default | Range | CLI flag | Change | Meaning |
| --- | --- | --- | --- | --- | --- |
| `prism:preview:enabled` | true | | Hydra | None | Shows the preview, then waits `refinementDelayMs` before the full render. False: the first image after a camera change or an edit is the first full-resolution pass, with no wait |
| `prism:preview:adaptive` | true | | Hydra | None | Adapts the resolution to the render time, never below a quarter of the view on a GPU (up to 480 pixels) or 48 pixels on the CPU |
| `prism:preview:targetMs` | 33 | 1 to 1000 | Hydra | None | Target time per preview, 1 to 1000 ms |
| `prism:preview:maxDimension` | 0 | 0 to 1024 | Hydra | None | Longest edge, 16 to 1024 pixels; 0 is 96 on the CPU (up to 256 for the CPU preview that covers a GPU's preparation) and, on a GPU, the full resolution with adaptive previews (512 without) |
| `prism:preview:refinementDelayMs` | 30 | 0 to 2000 | Hydra | None | Wait after a camera move, or after material values edited faster than this, before the full render, 0 to 2000 ms |
| `prism:preview:mode` | `filtered` | | Hydra | None | `filtered`: a short path trace with an edge-aware filter, the same image for every frame of a still camera, at up to the viewport's resolution. `pathTraced`: a reduced-resolution path trace (the full light transport). The default is `filtered` in interactive hosts and `pathTraced` when `enableInteractive` is false; a value set by the host or a prim wins |
| `prism:preview:minScale` | 0.1 | 0.1 to 1 | Hydra | None | Filtered previews: the smallest preview, as a fraction of the viewport's long edge, 0.1 to 1. Previews are sized to `targetMs` between this and the full viewport, and magnified bilinearly. The default is 0.1 in interactive hosts and 0.5 when `enableInteractive` is false; a value set by the host or a prim wins |
| `prism:preview:holdSamples` | 0 | 0 and up | Hydra | None | After a filtered preview, keeps it on display until the full render has this many samples (0: from the first pass). Ends after `holdMs`, so a slow render is never frozen |
| `prism:preview:holdMs` | 0 (`PRISM_PREVIEW_HOLD_MS`) | 0 to 2000 | Hydra | None | The longest a filtered preview stays on display after the full render starts, 0 to 2000 ms. Unset with `holdSamples` above 0: 500 ms |

Hydra's own `enableInteractive` setting (`HdRenderSettingsTokens`, true by default; batch hosts set it false) also turns the preview off: there is a preview only when both `enableInteractive` and `prism:preview:enabled` are true. `prism:preview:enabled` is for interactive hosts that stay interactive (progressive passes, tiles, camera changes) but want full-resolution frames, for example a host that captures stills from the viewport after a camera jump. The C++ and Python sessions have the same switch, `ProgressiveOptions::previewEnabled` (`preview_enabled`), also true by default.

**Filtered previews.** In an interactive host the preview is filtered (`prism:preview:mode` `filtered`): one sample per pixel of a short path trace (direct light and up to three more bounces, or `prism:paths:maxDepth` when lower), through the pixel centres. An edge-aware filter then smooths it, guided by the surface each pixel's centre ray hits: its normal and its distance from the camera, so shadows stay soft and placed as in the render and silhouettes and creases stay sharp. Its noise does not depend on `prism:sampling:seed`, so a still camera shows the same image every frame. Fine shading detail is smoothed, and reflections and refractions in mirrors and glass are softened.

The first full-resolution pass replaces a filtered preview tile by tile as tiles finish; with `prism:preview:holdMs` above 0 it replaces it whole, for at most that long. Filtered previews are sized to `prism:preview:targetMs` between `prism:preview:minScale` of the viewport and the full viewport (`prism:preview:maxDimension`, when set, caps them). A GPU's first preview is at most 1024 pixels. A camera move does not abandon a filtered preview: it is finished and shown, then the next one starts from the new camera, so a camera that keeps moving still shows frames at the floor's size. The CPU preview that covers a GPU's preparation is filtered too, so a viewport that opens a scene shows a filtered preview first.

**Path-traced previews.** With `prism:preview:mode` `pathTraced` the preview has the full light transport at a reduced resolution. A CPU preview is 96 pixels by default, coarse on a large viewport until the first pass. The C++ and Python sessions, the command line and batch Hydra hosts render as before: path-traced previews, or none.

## Selection (`prism:selection:*`)

| Setting | Default | Range | CLI flag | Change | Meaning |
| --- | --- | --- | --- | --- | --- |
| `prism:selection:outline` | true | | Hydra | None | Shows the selection as an outline; false fills it. PrismRT's own selection task only (`prism:hydra:nativeTasks`) |
| `prism:selection:outlineRadius` | 2 | 0 to 16 | Hydra | None | The distance in pixels at which the outline has faded out; 0 and 1 show none. PrismRT's own selection task only |
| `prism:selection:useHostSettings` | false | | Hydra | None | Uses the host's outline settings instead. The host's stock selection task always uses them |
| `prism:selection:usdviewSelection` | unset | | Hydra | None | Set by PrismRT's usdview plugin (`prismUsdview`): the selected instances |

## Color (`prism:color:*`)

See [Colour management](color_management.md).

| Setting | Default | Range | CLI flag | Change | Meaning |
| --- | --- | --- | --- | --- | --- |
| `prism:color:ocioConfig` | empty | | `--ocio-config` | Scene | OpenColorIO config. Empty uses `OCIO`, then `ocio://studio-config-latest` |
| `prism:color:workingSpace` | empty (`PRISM_WORKING_SPACE`) | | `--working-space` | Scene | Working space, such as `acescg`. Empty uses `renderingColorSpace`, then `lin_rec709` |
| `prism:color:display`, `prism:color:view` | empty | | `--display`, `--view` | None | Display and view of 8-bit files. PrismRT Viewer uses these; other Hydra hosts use their own. With the built-in config an empty view is `Un-tone-mapped`; a config of your own keeps its default view |
| `prism:color:outputSpace` | empty | | `--output-space` | Restart | Scene-linear colour space of the images given to the host (Hydra) or written to EXR files (CLI, C++, Python). Empty is the working space |
| `prism:color:exposure` | 0 | any (slider -10 to 10, step 0.1) | `--exposure` | Restart | Exposure in stops, on top of the camera's. Scales the colour, denoised colour and radiance AOVs |
| `prism:color:aovColorSpace` | read-only | | Hydra | None | The colour space of the colour AOV |
| `renderingColorSpace` | unset | | none | Scene | USD's own attribute for the working space. `prism:color:workingSpace` and `PRISM_WORKING_SPACE` take precedence |

`prism_hydra_render` sets the output space with `--output-space` and the exposure with `--exposure`.

## Hydra (`prism:hydra:*`)

| Setting | Default | Range | CLI flag | Change | Meaning |
| --- | --- | --- | --- | --- | --- |
| `prism:hydra:nativeTasks` | false (`PRISM_HYDRA_NATIVE_TASKS`; the usdview launchers set it to 1) | | Hydra | None | True: PrismRT's own tasks show the image, pick and highlight the selection in place of the host's stock Hydra tasks (`HdxAovInputTask`, `HdxPickFromRenderBufferTask`, `HdxColorizeSelectionTask`). False: the host keeps its stock tasks |
| `prism:hydra:gpuPresentation` | true (`PRISM_HYDRA_GPU_PRESENTATION`) | | Hydra | None | Keeps the picture on the GPU: filtered previews are copied into the viewport's textures on the graphics card, where the viewport draws on the card that renders: the Vulkan device's with OpenGL (Windows and Linux) and the Metal device's with Metal (macOS), with PrismRT's own tasks (`prism:hydra:nativeTasks`) or the host's stock ones. A host with a viewport of its own finds what it needs in [For a program with its own viewport](hydra_internals.md#for-a-program-with-its-own-viewport). Everything else goes through host memory, and the statistic `presentationFallbackReason` names why. PrismRT checks the first pictures in each piece of shared memory; if the graphics driver copies one wrongly, or three in a row too late, the previews go through host memory for the rest of the session, with one warning. A single late picture goes through host memory alone. Switching the setting off and on again tries once more. False: every preview is read back from the card and uploaded to the viewport |
| `prism:hydra:hostThreadPriority` | `auto` (`PRISM_HYDRA_HOST_THREAD_PRIORITY`) | | Hydra | None | `auto`, `above`, `highest` or `normal`: the priority of the host thread that runs the render pass while an interactive render is unconverged, on Windows. `auto` is one step above normal. `normal` leaves the thread alone |
| `prism:hydra:keepPassScratch` | true in interactive hosts, false when `enableInteractive` is false (`PRISM_KEEP_PASS_SCRATCH`) | | Hydra | None | Keeps the render's working storage between camera moves at the same size, so a new render starts sooner. False frees it at each restart. The image is the same. The storage costs 20 bytes per pixel, 80 with denoising, per renderer (the `passScratchBytes` statistic reports it, see [Memory held between renders](hydra_internals.md#memory-held-between-renders)); set it to false in hosts that render stills |
| `prism:hydra:imageRevision` | read-only | | Hydra | None | The number of the `imageRevision` statistic, for hosts that read it often ([Skipping an `Execute`](hydra_internals.md#skipping-an-execute)) |

`prism:hydra:nativeTasks` applies to hosts that create the renderer from a scene index, such as usdview and other `UsdImagingGLEngine` applications, and is read when the host creates its tasks: with it false then, the stock tasks are left as they are, and turning it on afterwards needs the renderer created again (switch renderers, or set `PRISM_HYDRA_NATIVE_TASKS` before starting the host). Tasks created with it true switch at the next frame when it changes. A host that builds its own render index (`HdRenderIndex::New` with an `HdxTaskController`) always runs its stock tasks.

The default is false, so a host keeps its own tasks. The usdview launchers (`run_usdview` and the packages' `usdview`) set `PRISM_HYDRA_NATIVE_TASKS=1`, because the stock selection task cannot highlight single instances (below). A value the host sets takes precedence, then the variable (`1`, `true`, `on` or `yes` mean true; anything else, false), then the default. Set the variable to `0` before the launcher to run usdview with the stock tasks.

**Host thread priority.** While the CPU device renders, its threads keep every core busy. A host thread that waits by yielding the processor (a graphics driver's texture upload or present) then gets a core back only after a scheduler quantum, so a viewport frame can take far longer than its work. With `prism:hydra:hostThreadPriority` `auto` (the default) the thread that runs PrismRT's render pass is one step above normal while an interactive render is unconverged. The thread is raised only when it runs the pass repeatedly (a host's render loop), only from normal priority, and is set back when the render converges, pauses or stops, unless the host changed its priority meanwhile. Batch hosts (`enableInteractive` false) and other platforms are never changed. `normal` turns this off; `above` and `highest` choose the level.

With the stock tasks the viewport shows the `color` AOV, denoised when `prism:denoise:enabled` is true, with the finished tiles of a pass. Picking works as with PrismRT's tasks: prims, native instances and point instances. The stock selection task highlights selected prims, including whole point instancers, but not single native or point instances: its instance decoding does not match the encoding of OpenUSD's selection tracker (OpenUSD 26.08 and 26.11), whatever the renderer. PrismRT's tasks also highlight single instances and faces, pick by exact rays through the scene during low-resolution previews, and upload only the tiles that changed. Only PrismRT's selection task uses the `prism:selection:*` outline settings; the stock one uses the host's.

## Houdini

PrismRT has dialog scripts that show its settings in Houdini's Solaris. They have not been tried in Houdini.

1. Build the render delegate with Houdini's OpenUSD ([Build PrismRT](building.md)). It loads only into a host with the same OpenUSD version.
2. Add the folder `houdini_plugins` to `HOUDINI_PATH`. It is `lib/usd/plugins/prism/houdini_plugins` in the PrismRT package and in an installed build, and `tools/houdini_plugins` in the source tree.

| File in `soho/parameters` | Shows |
| --- | --- |
| `HdPrismRendererPlugin_Global.ds` | Every setting in the Render Settings LOP, as `prism:*` attributes in folders by group. `renderingColorSpace` is the LOP's own |
| `HdPrismRendererPlugin_Viewport.ds` | The everyday settings in the viewport's display options |

Houdini's sliders have one range: a setting with a slider range in the tables above shows that one. Steps are not carried over.

If you change the settings in PrismRT's source, run `tools/generate_houdini_settings.py` to write both files again. A test fails until you do.

## Other options

These options have no `prism:` setting.

| Option | Default | CLI flag | Meaning |
| --- | --- | --- | --- |
| Strict mode | false | `--strict` | Stops when a material or texture fails. See [Strict mode](#strict-mode) |
| Data window | the whole image | `--data-window X0,Y0,X1,Y1` | Renders part of the image. `0,0` is the bottom left, `1,1` the top right. Replaces `dataWindowNDC` of the `RenderSettings` or `RenderProduct`. Outside `0..1` (overscan), only the part inside the image is rendered |
| Material AOVs | none | `--material-aov NAME[=SOURCE]` | Writes a material value as an EXR layer. See [Material AOVs](#material-aovs) |
| Progress line | on | `--no-progress` | Prints the progress of a render |
| Profile line | off | `--profile` (or `PRISM_PROFILE=1`) | Prints a `[PrismProfile]` JSON line with stage times and counters after the render |
| Threads | all (`PRISM_THREADS`) | `--threads` | CPU threads. See [Thread count](#thread-count) |
| Default dome | true | `--default-dome` | Lights a scene with no lights, no dome light and no emissive geometry or volume. See [Default dome](site/usd_support.md#default-dome). Hydra hosts have their own setting; `prism_hydra_render` takes `--default-dome` |
| glTF light scale | 1 | `--gltf-light-scale` | Multiplies glTF light intensities. See [glTF lights](gltf.md#lights) |
| `PRISM_DF_TABLE_FILTER` | `sdk` | none | Filter of MDL's multiple-scattering tables: `sdk` or `trilinear` |
| `PRISM_TEXTURE_SAMPLER` | `native` | none | CPU texture lookups: PrismRT's (`native`) or OpenImageIO's (`oiio`). Both give the same values |

## Clamps

A clamp scales down rare, very bright samples (fireflies). It reduces noise and loses light, so all three are off by default and a render converges to the exact image.

| Clamp | Limits |
| --- | --- |
| Direct | Light seen by the camera, or lighting the first surface it sees |
| Indirect | Light that arrives after at least one bounce, where most fireflies come from |
| Sample | The sum of each camera sample, including lights seen directly |

The value is the maximum of the brightest channel; the hue is kept. For fireflies, start with an indirect clamp of 10. It also darkens caustics, light through glass and bright interreflections.

Each step inside a scattering medium counts as a bounce. The light AOVs are clamped with the colour, so their sum still equals it.

## Caustic pass

`prism:paths:causticPass` follows light from sphere, rect, disk, cylinder and point lights and emissive meshes through smooth mirrors and glass. The image converges to the same result with less noise in the caustics.

The pass is not used with:

- light or shadow linking, or `inputs:diffuse` and `inputs:specular` multipliers;
- light AOVs (denoising alone is fine);
- [volumes](site/usd_support.md#volumes);
- a [shadow catcher](shadow_catcher.md);
- motion blur, orthographic cameras or pixel-centre sampling;
- dispersive materials that are thin-walled or have cutouts.

It does not trace dome and distant lights, lights inside closed glass, or surfaces seen through a medium.

The pass needs at least one smooth mirror or smooth glass material. Dispersive glass does not count: light paths do not follow dispersion, so a scene whose only glass is dispersive (OpenPBR `transmission_dispersion_scale` above 0, standard_surface `transmission_dispersion` above 0) renders as with the pass off. Set the dispersion to 0 to use the pass.

With `on`, a scene that does not use the pass prints a warning with the reason. On the CPU, so does a frame that skips the pass for one of the reasons above; Vulkan and Metal skip it in those cases without the warning. `auto` decides alike, without the warning.

## Transparent background

To lay a render over a photo or another render, hide the domes from the camera with `domeLightCameraVisibility`: the background becomes transparent, also behind glass:

```
PrismRT --scene glasses.usda --camera /World/Camera --dome-camera-visibility false --output glasses.exr
```

A scene without a dome has a transparent background too. On the command line, still pass `--dome-camera-visibility false` for it: `--output` has an alpha only with this flag, or when the scene has a [shadow catcher](shadow_catcher.md) and no dome.

| Where the camera meets the hidden dome | Image |
| --- | --- |
| Directly, or through a cutout | Transparent |
| Through glass, clear or frosted | As transparent as the glass. Its reflections stay |
| In a reflection, or in light that a surface or a volume scatters | The dome |

The domes still light the scene. Objects, volumes and visible lights behind the glass stay in the image, and a [shadow catcher](shadow_catcher.md) behind it gives its shadow to the alpha.

The colour is premultiplied: to lay the image over a photo, add the photo times one minus alpha. Images in usdview, C++ and Python always have an alpha. For a file, write an EXR or a PNG; in a render product, the colour `RenderVar` must be of type `color4f`. An image without alpha, such as a JPEG, shows the transparent parts black and ordinary glass, with the dome behind it.

<figure class="pr-compare" markdown="span">
  ![Two glass balls laid over a picture of coloured spheres: the glass shows only a pale sky and hides the spheres](images/guides/glass_over_opaque.jpg){ loading=lazy data-label="Opaque glass" }
  ![The same balls: the spheres show through the clear and the green glass, and the reflections stay](images/guides/glass_over_new.jpg){ loading=lazy data-label="See-through" }
  <figcaption markdown="span">Two thin-walled glass balls, laid over another render (`assets/scenes/InOneWeekend.usda`). "Opaque glass" has an alpha of 1 and the dome behind the glass, as in PrismRT 1.0. "See-through" is the alpha of 1.1.
    <span data-k="Device">CPU, up to 512 samples per pixel</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
  </figcaption>
</figure>

An image has one alpha per pixel, so it cannot hold everything that glass does to a photo:

- Coloured glass keeps its colour: the alpha follows the colour that the glass lets through least, and the image adds the rest as if a neutral light stood behind the glass, as bright as the domes and lights on average. Over a background of that brightness it is right. Over a darker one the glass is lighter than real glass.
- The photo behind the glass is neither bent nor blurred.
- The alpha includes what a surface reflects. A ball with a `UsdPreviewSurface` opacity of 0.1 has an alpha of 0.25 in the middle, not 0.19, because each of its two sides also reflects 4 % of the light.
- Hair and other curves are opaque.
- With the [studio backdrop](backdrop.md) on, glass shows the backdrop: it is the background.

## Pixel filter

A pixel is the average of many camera rays. `prism:sampling:pixelFilter` says where they go, which decides how edges and thin lines look (anti-aliasing):

- `blackmanHarris`, the default: around the pixel's centre, up to 1.5 pixels away on each side and mostly close by (the Blackman-Harris window, 3 pixels wide). Edges are smooth, and thin lines such as hair show fewer steps. Pixels just beside a very bright edge, such as that of a lamp in view, need more samples than with `box`.
- `box`: evenly over the pixel itself. The sharpest image, with harder steps on thin lines and slanted edges.

<figure class="pr-compare" markdown="span">
  ![Thin brown blades and a tilted blue square: hard steps along the lines](images/guides/filter_box.jpg){ loading=lazy data-label="box" }
  ![The same picture with softer lines and edges](images/guides/filter_blackman_harris.jpg){ loading=lazy data-label="blackmanHarris" }
  <figcaption markdown="span">Curves thinner than a pixel and a slanted edge, enlarged five times.
    <span data-k="Device">CPU, 256 samples per pixel</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
  </figcaption>
</figure>

Each ray counts for its own pixel only, so the noise of neighbouring pixels stays independent, which denoising needs. The filter does not change the number of rays.

The colour, its alpha, the light AOVs and the denoiser's inputs are filtered alike, with the caustic pass too. Depth, normals, positions, ids, material AOVs, picking and the selection outline are not filtered: they are the surface at the pixel's centre.

The `pathTraced` preview uses the filter too; the `filtered` preview renders pixel centres.

## Adaptive sampling and time limit

Adaptive sampling is on by default: 64 to 2048 samples per pixel, with a threshold of 0.01. After the minimum, PrismRT checks each pixel every 8 samples. A pixel stops when the error estimates of its 3x3 neighbourhood are below the threshold.

- The threshold is relative to the brightness of the image. 0.005 to 0.02 is a useful range. Above about 0.05, pixels stop too early.
- For repeatable comparisons, set the threshold to 0 and choose a fixed number of samples.

The time limit starts at the first full-resolution sample, so loading and compilation do not count. Every pixel gets at least one sample. On the command line the limit covers all render products together. In a viewport it starts again after each edit.

## Strict mode

By default PrismRT renders what it can. A failed material is magenta, and a missing texture is left out. `--strict` (C++ `SceneOptions::strict`, Python `create_scene(strict=True)`) stops before rendering instead:

```
PrismRT: strict mode: 1 material problem
  material /World/Looks/Mat: texture './textures/missing.png': texture file not found (node /World/Looks/Mat/Tex)
```

| Problem | Default | `--strict` |
| --- | --- | --- |
| A material fails to load | Image written, exit status 1 | No image, exit status 1 |
| A material texture is missing or unreadable | Image written, exit status 0 | No image, exit status 1 |
| A dome or rect light texture is missing | Image written, exit status 0 | No image, exit status 1 |
| The `.vdb` file of a volume is missing | Image written without the volume, exit status 0 | No image, exit status 1 |
| A UDIM texture has no tiles | Image written without the texture, exit status 0, with a warning | No image, exit status 1 |
| The surface output of a USD material is connected to something that does not exist, or `outputs:surface` to a shader without an `info:id` (another renderer's) | Image written with `displayColor`, exit status 0, no message | No image, exit status 1 |
| A [file format plugin of your own](gltf.md#loaders) drops or replaces data of a glTF or OBJ file (command line, Python) | Image written, exit status 0 | No image, exit status 1 |

Strict mode does not cover IES files or a fallback to the CPU. Hydra hosts have no strict mode.

The defaults are part of the 1.x contract:

| Front end | A material fails to load | Strict mode |
| --- | --- | --- |
| Command line | Magenta material, image written, exit status 1 | `--strict` |
| C++ SDK | Magenta material, `Error` diagnostic, `commit()` succeeds | `SceneOptions::strict`, off by default |
| Python | The same | `create_scene(strict=True)`, off by default |
| Hydra delegate | Magenta material, a warning | None |

## Materials cannot be compiled

Without the MaterialX libraries or the MDL SDK, no material compiles and every material is magenta. PrismRT prints one error that names what is missing. In a package, start PrismRT with its launchers; in a build, load `prism_env.ps1` or `prism_env.sh`. Or set the variable:

| Variable | Names |
| --- | --- |
| `PRISM_MATERIALX_LIBRARY_PATH` | The MaterialX `libraries` folder |
| `PRISM_MATERIALX_MDL` | Its MDL modules; default `<libraries>/mdl` |
| `MDL_SDK_ROOT` | The MDL SDK folder |
| `PRISM_MDL_SDK_LIBRARY` | The MDL SDK library file |

`PRISM_MDL_VERBOSE=1` prints the paths tried.

## Material AOVs

`--material-aov NAME=SOURCE` writes a value of the materials as a layer of every EXR file, for example for baking. The option can be repeated.

```
PrismRT --scene scene.usda --camera /World/Camera --material-aov base_color --material-aov rough=specular_roughness --output out.exr
```

- `SOURCE` is an input of the surface shader, or the path of a MaterialX element. For USD materials the path is the NodeGraph, the shader and the input: `NG/Mul/in2` ([more](#materials-built-from-bsdf-nodes)). Without `SOURCE`, the name is used.
- Only EXR files get the layers. A Hydra host shows the same values as the AOVs `shader:<name>` ([Material AOVs](hydra.md#material-aovs)).
- Values are taken once, at the first hit of each pixel centre, without colour conversion or denoising.
- Pixels without the output are 0. A source that cannot be a value, such as a filename or a closure, gives NaN and a warning.
- Channels are `NAME.Y`, `NAME.R/G/B` for colours and `NAME.X/Y/Z` for vectors.

<figure class="pr-compare" markdown="span">
  ![A wooden shaderball](images/guides/material_aov_colour.jpg){ loading=lazy data-label="colour" }
  ![The wood colour without lighting, hard-edged](images/guides/material_aov_base_color.jpg){ loading=lazy data-label="base_color" }
  ![The roughness as grey levels](images/guides/material_aov_roughness.jpg){ loading=lazy data-label="rough" }
  <figcaption markdown="span">`PrismRT --material standard_surface_wood_tiled.mtlx --material-aov base_color --material-aov rough=specular_roughness --output wood.exr`: the colour and the two layers. `base_color` is shown with a display gamma; the EXR holds linear values. The edges are hard because each value comes from the pixel centre.
    <span data-k="Geometry">[Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), Chris Rydalch, USD Working Group assets, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Material">`standard_surface_wood_tiled.mtlx`, from the examples of the [MaterialX project](https://github.com/AcademySoftwareFoundation/MaterialX), Apache License 2.0; not included with PrismRT</span>
  </figcaption>
</figure>

### Materials built from BSDF nodes

A material AOV is one value of the material's graph, read where the pixel's ray first hits. It is never worked out from the lobes. For one colour of the whole surface, whatever its lobes, use the [`albedo` AOV](hydra.md#aovs).

`base_color` is an input of a ready-made surface shader, such as OpenPBR or Standard Surface. A material that mixes or layers its own lobes has no such input. There, give the path of the value instead:

```
NG (the node graph)
├─ diffuse1   oren_nayar_diffuse_bsdf   color
├─ metal1     conductor_bsdf            roughness
└─ mix1       mix                       fg = metal1, bg = diffuse1, mix
```

| You want | `--material-aov` | Hydra AOV | Result |
| --- | --- | --- | --- |
| The colour of the diffuse lobe | `diffuse=NG/diffuse1/color` | `shader:NG/diffuse1/color` | The colour, also when a texture or other nodes feed it |
| The roughness of the metal lobe | `rough=NG/metal1/roughness` | `shader:NG/metal1/roughness` | The two roughness values, `rough.X` and `rough.Y` in the EXR |
| How much metal there is | `metal=NG/mix1/mix` | `shader:NG/mix1/mix` | The weight of `fg`, as the material gives it; `bg` has 1 minus it |
| The base colour | `base_color` | `shader:base_color` | 0: this material's surface shader has no input of that name |
| A lobe | `lobe=NG/mix1/fg` | `shader:NG/mix1/fg` | NaN and a warning (an error with `--strict`): a lobe depends on the light and the view, so it has no single value |

**What you get**

- Each AOV holds the value as it goes into its lobe, before any weight. For the share of a lobe in the material, write the weights as AOVs too and multiply them. The `mix` of a `mix` node and the `weight` of a lobe are such weights.
- A `layer` node has no weight: how much of its base shows depends on the view. Read the inputs of its lobes instead.
- A path finds only an input that the material sets, by a value or a connection. An input left at its default gives 0, not the default: set the value in the file.
- A path counts only for the materials that have it; on the others the AOV is 0. A warning appears only when no material of the scene has it. To get one picture of a scene with several kinds of materials, write one AOV for each kind and add them up.

**Which path to write**

- In a USD file, put the shaders in a `NodeGraph` prim and give each shader of a material its own name. For shaders directly under the `Material` prim, the graph gets a name made from the material's, which differs from one material to the next.
- All shaders of a USD material count as one graph. Keep them in one `NodeGraph` prim. With several, the graph has the name of the `NodeGraph` whose shader feeds the surface shader's first connected input, and the shaders of the others are found under that name too.
- An output of a USD `NodeGraph` is not found: name the input of a shader.
- In a `.mtlx` file given to `--material`, the path can also be an output of a node graph, such as `NG/my_mask`. Nodes outside a node graph have no graph in their path: `diffuse1/color`.

## Thread count

`--threads N`, `PRISM_THREADS=N`, C++ `RendererOptions::limits.threads` and Python's `Renderer(threads=N)` limit the CPU threads for rendering and loading. With several renderers in a process, the smallest limit applies. The image does not depend on it.

These have their own limits:

| Threads | Limit |
| --- | --- |
| Vulkan shader compilation | `PRISM_VULKAN_COMPILE_THREADS`, `PRISM_DXC_JOBS` |
| Texture writers | `PRISM_TEXTURE_WRITER_THREADS` |
| MDL SDK, Open Image Denoise | none |

`PRISM_MATERIAL_THREADS` and `PRISM_TEXTURE_THREADS` set the material and texture workers separately.
