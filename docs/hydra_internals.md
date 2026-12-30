# Hydra internals

For developers who embed hdPrism in an application or change the delegate. To use it, see [Hydra render delegate](hydra.md).

hdPrism reads geometry, materials and lights from Hydra's scene index. OpenUSD's render-delegate adapter passes it the camera, the buffers and the tasks. It needs no patched OpenUSD.

## Third-party hosts

[`examples/cpp/hydra_host`](https://github.com/joaovbs96/prism-rt/tree/main/examples/cpp/hydra_host) is a small complete host to copy. `prism_hydra_host_contract_test` checks the behaviour in this section.

### Settings and alpha

- Set [render settings](hydra_settings.md) with `SetRenderSetting`. Settings made before the render index exists are kept.
- The colour AOV is premultiplied and linear, in the output space (`prism:color:aovColorSpace` names it). With `domeLightCameraVisibility` false, background pixels are exactly (0, 0, 0, 0), so the host's background shows, also through glass ([Transparent background](hydra_settings.md#transparent-background)). A glowing volume in front adds its light. A colour buffer without alpha gets ordinary glass.
- With `prism:denoise:enabled` (on by default) the colour AOV is the denoised colour; see [Denoising](denoising.md#in-a-viewport). Turn it off for the raw colour, and bind the `denoised` AOV as well for both.
- AOV buffers can have float32, float16, 8-bit normalised, or 16-bit and 32-bit integer components. The packed depth-stencil format `HdFormatFloat32UInt8` is rejected with a warning.
- Hydra does not carry the stage's `metersPerUnit`. Set `prism:materials:metersPerUnit` yourself if you use `auto` media units.

### Execute and convergence

- `Execute` captures the scene in short slices, so it returns quickly. A large scene needs several calls, and every edit needs at least one. A call with a new camera can wait up to 50 ms for its preview ([Interactive rendering](#interactive-rendering)).
- `prism:device:backgroundPreparation` controls what continues between the calls:

| Value | Between calls, once the host is quiet for 100 ms |
| --- | --- |
| `off` | Nothing |
| `publish` (default) | Prepares the captured scene and starts the render |
| `full` | Also captures the scene. Use it only if the host never edits the stage outside its calls |

- Once the render runs, the host can poll `IsConverged()`. The statistic `preparationWaitsForExecute` is true when only another `Execute` can make progress.
- Calling `Execute` again without changes is cheap and does not restart the render. If something other than `Stop` interrupted the render, such as the allocation of another render buffer, it continues.
- A render ends in a fixed order: its last pass is published, then its final denoise, then the render buffers report `IsConverged()`, then the render pass does. After a failure, or with nothing to render, the buffers get their [empty values](#converged-images) before they report converged. A render that ends while an edit is still being prepared does not report converged.
- So when the render pass is converged, the buffers hold the final image, and the next `Map()` returns it unless an earlier `Map()` is still open. Whether the host has shown it yet depends on where it reads convergence:

| The host reads | When it turns true |
| --- | --- |
| `HdxTaskController::IsConverged()` right after each `Execute`, with an AOV input task showing the image | That `Execute` showed the final image: the task reads the buffers' flags before it maps them |
| The render pass, or `percentDone` 100 | The render may have ended after the last `Execute` mapped the buffers, so the host may still show an older image: it runs one more `Execute` |
| The render buffers alone | Not enough after an edit, which clears the render pass's flag at once and the buffers' only when the edited scene is installed: ask the render pass as well |

### Skipping an `Execute`

Each `Execute` costs the host a whole Hydra frame, even when there is nothing new to show. The statistic `imageRevision` is a number that changes whenever the bytes that `Map()` returns for one of the delegate's render buffers may have changed: with a preview, finished tiles of a pass, a pass, a denoise, the removal of a stopped pass's tiles, the empty values of a failed render, a change of prim ids or a reallocation. It can also change when the bytes did not. A pass that ends behind a held preview (`prism:preview:holdSamples`) or under a denoise does not change the colour on show, so it leaves the number alone. Only the first held pass changes it, once, when depth or id AOVs are bound, because it publishes them.

A host can skip an `Execute` when all of these hold:

- The number is still the one it read before its last `Execute`. Read it before, not after: the render goes on, so a number read after an `Execute` can belong to an image that this `Execute` did not show.
- The host has changed nothing since: scene, camera, settings, outputs, size, or a `memtex:` texture it writes. A `Restart` counts as a change.
- `preparationPending` is false.
- The render pass's converged state, or `percentDone` 100, is still what it was before the last `Execute`.

Even then, call `Execute` two to four times per second while the render is not converged. It does more than show the image: it captures edits, finds changed textures in memory, and updates the converged state that Hydra's tasks report.

Also note:

- `GetRenderStats()` collects every statistic. A host that looks often reads the number from the read-only setting `prism:hydra:imageRevision`, with `GetRenderSetting`, and asks the render pass whether it is converged. It then needs `preparationPending` only once after each `Execute`, because only an `Execute` or the host's own changes can make it true.
- Close every `Map()` before the next read. While one is open, another returns the same image, whatever the number says.
- Do not tell images apart by the pointer that `Map()` returns: storage is used again, and tiles are written in place.
- The number covers all buffers of one delegate. An AOV that changes with every pass, such as a light AOV, therefore changes it also while a denoise is on show. Another delegate has its own number.

### Stop, pause and delete

- `Stop` waits for the render thread. The render stays stopped until `Restart`, which starts a new accumulation, or until an `Execute` that brings a change. An edit that is still being prepared counts as one: the preparation waits, and the next `Execute` continues it and starts the render again. `Pause` and `Resume` keep the accumulation. `Restart` also prepares a scene again whose preparation failed (`snapshotError` set): the delegate retries a failed preparation once by itself, and after that waits for a scene change, so a host that wants to try again, for example after it freed memory, calls `Restart`. The retry starts with the next `Execute`, or by itself with `prism:device:backgroundPreparation` `full`. `snapshotError` is empty while the retry runs, and `prismActivePhases` shows the preparation; `prismPhase` stays `error`, and `prismError` keeps the old failure, until the scene is prepared. The retry can fail the same way, also after an out-of-memory failure, and then `snapshotError` returns. `Restart` with no failure pending prepares nothing again.
- `IsPaused` and `IsStopped` follow the render thread: `IsPaused` is true while a pause is requested, `IsStopped` while the thread is not rendering.
- You can delete the delegate at any time, also while it prepares. Work that cannot be interrupted finishes on its own threads and is discarded.
- Several delegates can run in one process, each with its own colour working space.

### For a program with its own viewport

While the camera moves, PrismRT's previews can stay on the graphics card from the render to the viewport (`prism:hydra:gpuPresentation`, on by default). A program that keeps Hydra's own tasks (`prism:hydra:nativeTasks` false) gets them as Hgi textures from `HdRenderBuffer::GetResource`. `HdxAovInputTask` asks for them by itself, so a program with `UsdImagingGLEngine` or `HdxTaskController` changes nothing in its drawing. A program that maps the buffers works as before and gets no textures.

What to change:

| The program | Change |
| --- | --- |
| `UsdImagingGLEngine` | Nothing |
| A render index of its own, with `HdxTaskController` and Hydra's tasks | Nothing, if the render index has the Hgi among its drivers. Hydra's own tasks need it there too |
| It draws the picture itself | Give the render index its Hgi as a driver, and ask for the textures before it maps, as `Show` does below |

The program finds hdPrism through `PXR_PLUGINPATH_NAME`, as [Hydra render delegate](hydra.md) describes. Materials need three more folders. The launchers of a package set them; a program of your own sets them before it starts:

| Variable | Folder | In a package |
| --- | --- | --- |
| `PXR_PLUGINPATH_NAME` | hdPrism's `resources` | `lib/usd/plugins/prism/resources` |
| `PRISM_MATERIALX_LIBRARY_PATH` | The MaterialX libraries | `materialx/libraries` |
| `PRISM_MATERIALX_MDL` | Their MDL modules | `materialx/libraries/mdl` |
| `MDL_SDK_ROOT` | The MDL SDK | `mdl` |

Without them every material is magenta, and PrismRT prints one error that names what is missing. The render still converges, and `renderError` stays empty.

| | Through host memory | On the graphics card |
| --- | --- | --- |
| Who shows the picture | Any program that calls `Map()`, and Hydra's tasks | `HdxAovInputTask`, or a program that calls `GetResource(false)` itself |
| Which way a preview takes | Card, host memory, upload to the viewport | A copy inside the card |
| Graphics API | Any, or none | The card that renders: HgiGL with the Vulkan device on Windows and Linux, HgiMetal with the Metal device on macOS |
| How PrismRT gets the Hgi | Not needed | From the drivers of the render index (`HdRenderIndex::New`); `UsdImagingGLEngine` passes its own |
| Outputs | All, in every format | The picture comes from the `color` output (four 32-bit floats), the depth from `depth` (one 32-bit float), if it is bound. Previews stay on the card only while every bound output is one of these or `primId`, `instanceId` or `elementId` as 32-bit integers. Another output, such as `normal`, takes them through host memory |
| Which pictures | All | Filtered previews (`prism:preview:mode`). The first two pictures of a viewport, all passes and the finished picture always go through host memory |
| What OpenGL needs | Nothing | OpenGL 4.5 with `GL_EXT_memory_object` and `GL_EXT_semaphore`, and their `_fd` forms on Linux or `_win32` forms on Windows. Without them the reason is `the viewport's OpenGL cannot import memory` |
| Thread and context | Any thread for `Map()` | The thread that draws. The `Execute` of the render task runs on this thread too. OpenGL: with its context current, and always the same context, which needs no window |

**Order of the calls.** Resolve both buffers, then call `GetResource` of the colour, then of the depth, on the thread that draws, at every draw. Both textures are valid until the next `GetResource` of the colour. An empty answer of the colour means that this picture is in host memory: map both buffers then. The depth gives a texture only right after the colour gave one.

**What the textures hold.** The values that `Map()` gives: the colour premultiplied and linear, in the space of `prism:color:outputSpace` (the working space by default), without the viewport's background, as `HgiFormatFloat32Vec4`; the depth from 0 to 1 as `HgiFormatFloat32`, a depth texture. `Map()` can also give a depth below 0, for a surface in front of the near plane; the texture holds 0 there with OpenGL, and the value itself with Metal. The first row is the bottom one. Both have the size of the render buffers and one mip level. `HgiTexture::GetRawResource()` is the OpenGL name of a texture, or with HgiMetal its `MTLTexture`. With HgiMetal the copies are committed to the queue of the Hgi (`HgiMetal::GetQueue()`) and `GetResource` does not wait for them: read the textures through the Hgi or in a command buffer committed to that queue afterwards. Work on another queue can see an older picture.

**What the program may do with them.** They are copies for the program: it can read them and draw over them, as Hydra's tasks do. It may not

- keep a handle over the next `GetResource` of the colour, or destroy it,
- use a handle in another OpenGL context, or on another Metal device,
- destroy its Hgi before the render index, or give the delegate another one later. Hydra's own tasks have the same rule. At the end, with an OpenGL context current: the task controller, the render index, the delegate, the program's own textures, the Hgi.

**Reading the pixels as well.** `Map()` works at any time. The ids and the depth cost no copy from the card, because their values come to host memory with each preview. The colour does: each read waits for the card. A program that reads most previews is better served by host memory, so they go that way until it stops (`presentationFallbackReason` is then `the host reads the previews`).

A pick or a selection between two draws needs nothing special: the ids and the depth that it maps are those of the picture on show. Hydra's own selection highlight still uploads the ids to the viewport at each draw, whichever way the picture takes. While something is selected, OpenUSD also keeps a small OpenGL object of that highlight at each draw, so the memory grows slowly. PrismRT's own tasks (`prism:hydra:nativeTasks`) do not.

**A program with `UsdImagingGLEngine`** draws as with any renderer. The engine makes an Hgi and gives it to the render index:

```cpp
UsdImagingGLEngine::Parameters parameters;
parameters.rendererPluginId = TfToken("HdPrismRendererPlugin");
m_engine = std::make_unique<UsdImagingGLEngine>(parameters);
```

**A program with a render index of its own**, for example with `HdxTaskController`, gives it the Hgi that its tasks draw with. Without the driver the previews go through host memory:

```cpp
// The driver has to live as long as the render index, and the Hgi longer.
m_hgi = Hgi::CreatePlatformDefaultHgi(); // HgiGL, on macOS HgiMetal
m_driver = {HgiTokens->renderDriver, VtValue(m_hgi.get())};
m_delegate = HdRendererPluginRegistry::GetInstance().CreateRenderDelegate(TfToken("HdPrismRendererPlugin"));
m_index.reset(HdRenderIndex::New(m_delegate.Get(), {&m_driver}));
```

Its members for that are these, beside its scene and the `HdEngine` that executes the tasks. They are destroyed in the opposite order, so the Hgi goes last:

```cpp
#include <pxr/imaging/hd/driver.h>
#include <pxr/imaging/hd/pluginRenderDelegateUniqueHandle.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/rendererPluginRegistry.h>
#include <pxr/imaging/hdx/taskController.h>
#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/tokens.h>

HgiUniquePtr m_hgi;
HdDriver m_driver;
HdPluginRenderDelegateUniqueHandle m_delegate;
std::unique_ptr<HdRenderIndex> m_index;
std::unique_ptr<HdxTaskController> m_controller;
TfToken m_output = HdAovTokens->color;
HgiTextureHandle m_uploadedColour, m_uploadedDepth; // the program destroys them with m_hgi
```

The scene comes in as with any delegate. For a USD stage that is OpenUSD's `UsdImagingSceneIndex` (or the older `UsdImagingCreateSceneIndices`): `HdRenderIndex::InsertSceneIndex` takes it, `SetStage` and `SetTime` give it the stage, and `ApplyPendingUpdates` brings edits before each draw.

**A program that draws itself** runs only the render task, which `HdxTaskController::GetRenderingTasks()` gives when the controller is made with `gpuEnabled` false, and asks the buffers. Its render index has the driver as above. `Upload` maps a buffer, copies the pixels into a texture of the program and unmaps it; `Present` draws the two textures. Both stand for what such a program has already. `HdxTaskController::IsConverged` says when the render is finished; execute and show once more then, because it may have ended after the buffers were read. A controller made with `gpuEnabled` true has more tasks and says so only if all of them run, so a program that runs only its render task asks that one (`HdxRenderTask::IsConverged`):

```cpp
// After each Execute, on the thread that draws, with OpenGL in its context.
void Show()
{
    HdRenderBuffer* const colour = m_controller->GetRenderOutput(m_output);
    HdRenderBuffer* const depth = m_controller->GetRenderOutput(HdAovTokens->depth);
    colour->Resolve();
    if (depth) depth->Resolve();
    const VtValue colourTexture = colour->GetResource(/*multiSampled=*/false);
    const VtValue depthTexture = depth ? depth->GetResource(false) : VtValue();
    if (colourTexture.IsHolding<HgiTextureHandle>()) {
        // A preview on the graphics card. The textures are this program's to read, and to draw over,
        // until the next GetResource.
        Present(colourTexture.UncheckedGet<HgiTextureHandle>(), depthTexture.GetWithDefault<HgiTextureHandle>());
        return;
    }
    // Everything else, as without prism:hydra:gpuPresentation.
    Upload(colour, HgiFormatFloat32Vec4, HgiTextureUsageBitsColorTarget, &m_uploadedColour);
    if (depth) Upload(depth, HgiFormatFloat32, HgiTextureUsageBitsDepthTarget, &m_uploadedDepth);
    Present(m_uploadedColour, m_uploadedDepth);
}
```

**Which way was taken.** `GetRenderStats()` of the delegate or of `UsdImagingGLEngine` says it. `presentationPath` is `gpu` or `host` for the last preview, and `presentationFallbackReason` says why it was not the card. `presentationTextures` counts the answers with a texture, so a preview that is drawn twice counts twice. `presentationNoTextures` is a dictionary of the empty answers for each reason; `no preview on the card` stands for passes and finished pictures too. `presentationCardReads` counts what was read back from the card after all (see [Statistics](#statistics)).

**Turning it off.** Set `prism:hydra:gpuPresentation` to false, or `PRISM_HYDRA_GPU_PRESENTATION=0`. It works at the next draw, in both directions.

**Where it is not possible** (the CPU device, another Hgi, the viewport on another graphics card, a thread without the OpenGL context), `GetResource` gives nothing and `Map()` the same pictures as before. With OpenGL, a missing or other context is no failure: textures come again when the first context is current. If the graphics driver copies a picture wrongly, or three in a row too late, the previews go through host memory for the rest of the session, with one warning.

**Depth on macOS.** The depth texture of a preview has exactly the values that `Map()` gives. Everything that goes through host memory, such as the finished picture, is uploaded by OpenUSD, whose HgiMetal copies a depth between two pixel formats. On the one Mac tested (Apple silicon) the values arrive unchanged, but Metal's API validation (`MTL_DEBUG_LAYER=1`) refuses the copy and ends the program, with any renderer that gives Hydra's own tasks its depth from host memory. PrismRT's own tasks (`prism:hydra:nativeTasks`) are not affected.

`prism_hydra_stock_presentation_test` runs the three programs, and these examples are parts of it.

### Textures

- The delegate keeps no source texture open, so files can be replaced while it runs.
- A changed file is read again when the host re-syncs the material, or when it calls `HdResourceRegistry::ReloadResource(HdResourceTypeTokens->texture, path)`. Call it between frames, from the thread that drives `Execute`.
- `path` is the absolute path, the resolved path or an asset path that the resolver accepts. A relative path such as `./a.png` does not work.
- Only the materials and lights that read the file are prepared again.
- Textures inside USDZ packages cannot be reloaded this way. Textures from `memtex:` can, and each `Execute` also finds changes to them by itself.

### Scene filters

The delegate needs a few scene index filters: implicit shapes as meshes, computed primvars as values, light links as categories, `RenderSettings` prims with only `prism:*` settings, and the studio backdrop. hdPrism registers them as Hydra scene index plugins of the renderer `PrismRT`, the display name of its renderer plugin, as other render delegates do:

| Plugin | Filter |
| --- | --- |
| `PrismImplicitSurfaceSceneIndexPlugin` | Cubes, cones, cylinders, capsules and planes as meshes with their own normals |
| `PrismComputedPrimvarSceneIndexPlugin` | Primvars of ext computations as values |
| `PrismLightLinkingSceneIndexPlugin` | Light and shadow link collections as categories |
| `PrismRenderSettingsSceneIndexPlugin` | The `active` flag of `RenderSettings` prims, and only their `prism:*` settings |
| `PrismBackdropSceneIndexPlugin` | The prims of the studio backdrop (`prism:geometry:backdrop`) |

They run in this order, after the plugins a host applies for all renderers. A host that applies its renderer's scene index plugins (`HdSceneIndexPluginRegistry::AppendSceneIndicesForRenderer`, as `UsdImagingGLEngine` and `HdRenderIndex::New` do) gets them that way, and scene index debuggers list them by these names. A host that does not, for example one whose delegate comes from `HdRendererPlugin::CreateRenderDelegate()` and so has no renderer name, gets the missing ones from the delegate. Either way each filter applies once. The statistics `sceneFiltersFromHost` and `sceneFiltersOwn` say which.

### Colour-space adapters

Hydra's light data sources carry no colour-space metadata, and a Material prim translated from a `.mtlx` file does not carry its document's colour space. Two UsdImaging API schema adapters publish them on the prims: one for UsdLux lights (`colorSpace` metadata and `UsdColorSpaceAPI`), registered for every prim because `LightAPI` has an adapter already, and one for `MaterialXConfigAPI`. They are in their own library, hdPrismImaging, which links only OpenUSD. UsdImaging loads it in every session that images a stage, whatever the renderer, so a session that renders with Storm or another delegate does not load hdPrism or PrismRT's renderer libraries. Both libraries are listed in the same `plugInfo.json`.

### Tasks

A host that creates the renderer from a scene index (`HdRendererPlugin::CreateRenderer`, as `UsdImagingGLEngine` does) gets PrismRT's own AOV input, pick and selection tasks in place of the task controller's `HdxAovInputTask`, `HdxPickFromRenderBufferTask` and `HdxColorizeSelectionTask`, when `prism:hydra:nativeTasks` is true as the tasks are created (false by default; the usdview launchers set it). False then leaves the stock tasks untouched, and turning it on later needs the renderer created again; see [Hydra settings](hydra_settings.md#hydra-prismhydra). With it true, the render index holds one task per swapped task that runs either side as the setting changes, so a cast of it to the stock task's class fails either way. A host that builds its own render index never has its tasks swapped.

The render index holds an rprim for each mesh, sphere and curves prim and an instancer for each instancer of the scene, without their data: PrismRT renders from the scene index, and these prims are there for Hydra's own tools. The stock pick task resolves the `primId` AOV with `HdRenderIndex::GetRprimPathFromPrimId`, and the stock selection tracker encodes the selection with the rprims' ids, so the `primId` AOV a host maps (`Map()`) holds the render index's prim ids. `instanceId` holds Hydra's instance index (the nested index into each prototype's instances, as the stock pick task decodes it) and `elementId` the authored face (-1 on spheres and curves). On the scene-index path the transport filter gives the render index these prims with only their selection, instancing, prim origin and purpose data; their other edits never reach it. PrismRT's own tasks read the renderer's own prim ids, which number its published path table.

Volumes have an rprim too. They have no surface, so no pixel of the id AOVs names one: a pick over a volume finds what is behind it.

## CLI and Hydra parity

PrismRT has two USD loaders: the CLI's (`src/usd/usd_stage_mesh.h`) and the delegate's (`src/hydra/scene_bridge.cpp`). Both use the same [material service](hydra_materials.md). A scene feature must be added to both, with a parity fixture in `cmake/PrismRenderTests.cmake`:

```cmake
prism_add_parity_fixture(NAME my_feature SCENE tests/hydra/fixtures/my_feature.usda
    [CAMERA /World/Camera] [WIDTH 64] [HEIGHT 64] [SPP 16]
    [TOLERANCE 0.01] [MEAN_TOLERANCE 0.01]
    [ARGS <options of both>] [CLI_ARGS ...] [HYDRA_ARGS ...]
    [PRODUCTS <product files>...] [LAYERS <file>:<layer>...]
    [EXACT_LAYERS <file>:<layer>...] [RELABEL_LAYERS <file>:<layer>...]
    [CLI_DEVICE cpu|vulkan|metal])
```

The fixture renders with both loaders on the CPU and compares the images by normalised RMSE and mean luminance.

| Argument | Meaning |
| --- | --- |
| `TOLERANCE`, `MEAN_TOLERANCE` | Limits of the two measures. Explain a value above 1% next to the call |
| `PRODUCTS` | Compares these files of the stage's render products |
| `LAYERS` | Compares more EXR layers within the tolerances |
| `EXACT_LAYERS` | Compares layers exactly |
| `RELABEL_LAYERS` | Compares id layers up to a renumbering |
| `CLI_DEVICE` | Renders the CLI's side on a GPU. End the fixture `NAME` in `_vulkan` or `_metal` |

Most fixtures agree to rounding. Some, such as `lights`, differ by noise because the loaders order the lights differently. The images are in `build/parity/<name>/{cli,hydra}`.

### Comparing the loaders on a large scene

Small rounding differences send some paths elsewhere, so a large scene is not identical even with the same seed. To tell noise from a loader difference:

1. Render both with `--device cpu --adaptive-threshold 0` and the same seed, size and samples.
2. Render each with a second seed. The difference between the loaders should stay below the difference between seeds.
3. Repeat with more samples. Noise falls with the square root of the count; a loader difference does not.
4. To find a real difference, use `--max-depth 2` and deactivate parts of the scene.

## Interactive rendering

- After a camera move, the delegate shows a low-resolution preview, then starts the full render after `prism:preview:refinementDelayMs`. Preview samples are not part of the final image. A single edit of material values keeps the image on display and refines at once; material values edited faster than the refinement delay (a slider drag) preview and wait like camera moves.
- An `Execute` that changes only the camera waits for the preview of that camera, so that the host draws it at once and not one frame later. It waits at most 50 ms, and only while previews take between 25 and 50 ms: shorter ones are on show soon enough without a wait, which would only cost pictures per second. The time is smoothed over the last previews, so that a view near a bound does not change its behaviour from frame to frame. It does not wait with previews off, during an edit (edits of lights alone, which wait for the camera to rest, do not count), after a change of size or outputs, or while paused. When the preview came in time, the colour, depth and id AOVs mapped after the call all show that camera. `PRISM_HYDRA_WAIT_FOR_PREVIEW=0` turns the wait off. The statistics `previewWaits`, `previewWaitTimeouts` and `previewWaitMilliseconds` count the waits and those that reached the limit, and give the last one's duration.
- Edits of lights alone wait while the camera moves. The first scene does not wait for the camera to rest: its capture and its build finish under such edits, and the next build applies them.
- During a pass, the colour AOV shows the pass's finished 32x32 tiles, in the viewport and to a host that reads it with `Map()`: each `Map()` gets the last completed pass with the tiles finished so far (one image the delegate keeps, into which only the newly finished tiles are copied, at most every 100 ms; `PRISM_HYDRA_INCREMENTAL_PRESENTATION=0` copies the whole image each time). The colour AOV is published before the other AOVs (`PRISM_HYDRA_COLOR_FIRST=0` keeps the binding order). Once a denoise of the accumulation is published, the colour shows the denoises instead ([Denoising](denoising.md#in-a-viewport)). Other AOVs, and a colour AOV in another format than `HdFormatFloat32Vec4` (the default), change only at the end of a pass. Converged images are the same either way.
- If only geometric AOVs are bound, the delegate renders one pass through the pixel centres, without jitter, and no colour AOV.
- Edits are applied to a second copy of the scene, which replaces the first when it is ready. Transform, visibility and material edits do not rebuild the geometry. A volume is placed when the scene is built, so an edit of it, of a prim above it, of its fields or of its material builds the scene again. [Adding and removing prims](#adding-and-removing-prims) below says which structural edits are applied the same way.

### Adding and removing prims

- **Incremental.** Adding or removing a subtree whose prims are all untyped, `scope`, `xform`, `instancer`, `geomSubset`, `mesh` or `sphere` updates the scene in place: the new meshes convert at once, and the delegate does not prepare the scene again.
- **Rebuilds the scene.** A subtree with any other prim type, such as a `Material` and its shaders, a light, a camera or curves, is not applied in place. The delegate then builds the whole scene again (the traversal, the top-level acceleration structure, the light table and the upload). The build reuses what it can: materials come from the material caches, and the acceleration structures of meshes whose data did not change are shared, so it costs far less than a first load, but it is not an edit.
- **Not part of the scene.** Removing only cameras, render settings, render buffers or tasks, as a host does when it switches AOVs, neither updates nor rebuilds the scene. Neither does adding them below prims that exist; added together with a new scope or `Xform` above them, they rebuild it.
- **Re-creating a prim.** Removing a mesh and adding it again with the same data converts it again once the removal has reached the scene; for a small mesh that is cheap. A full build converts the meshes of re-created prims again, but reuses their acceleration structures while another copy of the scene still holds them.
- **Statistics.** `structuralLeafUpdates` counts the structural edits applied in place and `structuralFallbacks` the ones that fell back to a full build. If `structuralFallbacks` grows with a host's edit, that edit made the delegate build the scene again. `lastRebuildReason` does not tell this: it is the reason of the latest scene change, also of one applied in place, or of the latest full build.
- **Workarounds.** To hide a prim for a while, change its visibility or move it instead of removing and re-creating it. When a subtree must be re-created, keep its material outside that subtree, so that the subtree holds only the prim types above.

### CPU preview while the GPU prepares

If a GPU is still preparing after one second, the CPU renders a preview. When the GPU is ready, it continues the accumulation from the CPU's sample count. Renders with `prism:materials:textureStreamingPrepass`, such as those of `prism_hydra_render`, wait for the GPU instead, so that they are repeatable.

| Variable | Default | Meaning |
| --- | --- | --- |
| `PRISM_GPU_PREPARATION_PREVIEW_DELAY_MS` | 1000 | Wait before the preview starts |
| `PRISM_GPU_PREPARATION_PREVIEW_THREADS` | An eighth of the threads, at least 2 | CPU threads of the preview |

## Statistics

`GetRenderStats()` returns these keys, among others. They are for display and diagnosis; only the names below are meant for hosts. When a call returns `percentDone` 100, its sample and denoise counts are those of the finished render.

| Key | Meaning |
| --- | --- |
| `percentDone` | Progress; 100 only when converged |
| `passScratchBytes` | Bytes of render storage held between runs for `prism:hydra:keepPassScratch`; 0 when nothing is held. Turning the setting off frees the storage at the start of the next render. See [Memory held between renders](#memory-held-between-renders) |
| `colorPassScratchBytes` | Bytes of the colour pass storage of the latest run (colours, coverage and light AOVs, without the random states), whether it is kept or not. A diagnostic: hosts read `passScratchBytes` |
| `activePixelFraction` | Share of pixels that are still sampled |
| `elapsedSeconds` | Render time since the last restart |
| `samplesPerSecond` | Pixel samples per second over the last passes |
| `estimatedSecondsRemaining` | -1 while unknown, 0 when converged |
| `timeLimitReached` | The time limit stopped the render |
| `activeRenderSettings` | The active `RenderSettings` prim |
| `denoiser`, `denoises`, `denoiseMilliseconds` | The denoiser, how often it ran and its last time |
| `denoisedSamples` | The passes the shown denoise read: those of the denoised colour and the `denoised` AOV. 0 before the first denoise of the render |
| `nativeTaskRuns`, `hostTaskRuns` | How often PrismRT's own tasks and the host's stock tasks ran in their place (`prism:hydra:nativeTasks`) |
| `presentationPath`, `presentationFallbackReason` | Where the last preview lay for the viewport (`gpu` or `host`), and with `prism:hydra:gpuPresentation` on why it was not the GPU |
| `presentationCardPreviews`, `presentationCardCopies` | Previews that stayed on the GPU, and those copied into a viewport's textures there |
| `presentationTextures`, `presentationTextureDraws`, `presentationNoTextures` | For a host with its own tasks: how often `GetResource` gave a preview as a texture, the draws on the GPU for that, and the empty answers for each reason ([For a program with its own viewport](#for-a-program-with-its-own-viewport)) |
| `presentationCardReads` | Reads of previews on the GPU that waited for a copy to host memory: the colour, when the host maps it or when a move ends and the first tiles lie over its last preview, and the ids and the depth on a device that gives them no other way |
| `sceneFiltersFromHost`, `sceneFiltersOwn` | How many of the delegate's [scene filters](#scene-filters) the host applied as scene index plugins, and how many the delegate added |
| `prismVersion`, `prismVersionNumber` | The PrismRT version, as the string `prism::Version()` returns (`1.1.0`) and as the integer major * 10000 + minor * 100 + patch (`10100`), present from the renderer's construction, before any scene is prepared. A host that gates on a feature compares the integer; a missing key means PrismRT 1.0.x |
| `prismDevice` | The device, with the reason after a fallback |
| `prismPhase` | `idle`, `device`, `loading`, `materials`, `textures`, `kernel`, `upload`, `rendering` or `error` |
| `prismPhaseDetail`, `prismPhaseSeconds`, `prismActivePhases` | Details of the phase, its time, and every active phase |
| `prism<Kind>Done`, `prism<Kind>Total` for `Meshes`, `Materials`, `Textures` and `Upload` | Progress of each kind of work |
| `prismGpuPreview` | The CPU renders while the GPU prepares |
| `prismError` | The current failures as one line: `scene conversion failed: <reason>` until a conversion succeeds, then `render failed: <reason>` until a render publishes an image or finishes; `prismPhase` is `error` while it is set |
| `prismGpuShaderFailures`, `prismGpuShaderFailure` | How many GPU shaders or pipelines failed to compile or be created, and the first line of the latest failure. Above 0, part of the scene renders on the CPU or renders wrong on the GPU; `prismDevice` names a fallback to the CPU |
| `renderError` | Why the render of the current scene and camera failed. Empty while it has not, and as soon as the host sets another camera or edits the scene |
| `snapshotError` | Why the current version of the scene could not be prepared; empty while it can be |
| `imageRevision` | Changes whenever what `Map()` returns for one of the delegate's render buffers may have changed (see [Skipping an `Execute`](#skipping-an-execute)) |
| `displayedFrameCurrent` | True when the image on show is of the current scene and camera. A failed render makes it false, because the buffers are then empty (see below) |
| `displayedScenePredatesEdits` | The image on show is of a scene older than the host's edits: true from an edit until the first image of the edited scene, and after a render that failed before one |
| `requestedCameraRevision`, `displayedCameraRevision` | The camera the host set last, and the camera of the image on show (0: none yet); each camera change adds one |
| `structuralLeafUpdates`, `structuralFallbacks` | Prim additions and removals applied in place, and the ones that fell back to a full build (see [Adding and removing prims](#adding-and-removing-prims)) |
| `lastRebuildReason` | The reason of the latest scene change, also of one applied in place, or of the latest full build. `structuralFallbacks` tells whether an addition or removal built the scene again |
| `materialResolutionCounts` | How often each material was prepared |

### Memory held between renders

With `prism:hydra:keepPassScratch` on, which is the default in interactive hosts, a renderer keeps the storage of its passes between camera moves and edits, so a new render starts sooner. `passScratchBytes` is what it holds, in bytes, and is 0 when nothing is held. Turning the setting off frees the storage at the start of the next render, so on a finished view the statistic keeps its value until then.

The storage is per pixel of the render, one copy per renderer:

| Storage | Bytes per pixel |
| --- | --- |
| Pass colours | 12 |
| Pass coverage | 4 |
| Random states | 4 |
| Light AOVs and denoiser guides | 60, only when the render needs them (a light AOV, or a denoised colour) |

That is 20 bytes per pixel, and 80 with denoising: 1920 x 1080 holds about 40 MB, or about 165 MB with denoising. A host that keeps several renderers, or renders stills it does not move the camera for, sets `prism:hydra:keepPassScratch` to false to hold none.

### Converged images

`IsConverged()` is true when the render has finished and the image on show is of the current scene and camera (`displayedFrameCurrent`), or when no such image can come: the render failed, there is no scene or no pixel to render, or the host's edits could not be prepared. A host that waits for convergence after it sets a camera or edits the scene therefore never gets an earlier image as the converged one, and never waits for ever.

`displayedFrameCurrent` is true exactly when all four hold:

- `displayedScenePredatesEdits` is false: the image is not of a scene older than the host's edits;
- `displayedCameraRevision` equals `requestedCameraRevision`: the image is of the camera the host set last;
- `displayedCameraRevision` is not 0: an image has been shown;
- `renderError` is empty: the render has not failed, which would leave the buffers empty.

It turns false when the host edits the scene or sets another camera, and true again when the first image of the new scene and camera is published (a preview counts; `completedSamples` and `percentDone` say how far it has refined). A failed render, even one that has already shown images, makes it false until a later render shows one. A host therefore waits for `IsConverged()`, not for this statistic, and then reads `renderError`.

It can also turn false without an edit by the host: some time after the last edit of a material, the delegate prepares the edited materials again in their optimised form (`prism:materials:refoldDelay`), and the statistic is false until the first image with them. It covers the scene and the camera only: after a change of a setting that prepares nothing again, such as the exposure, or of the bound AOVs, it stays true while the earlier image is on show. It also stays true when the host allocates a bound buffer again, although that buffer is then empty. `IsConverged()` turns false in each of these cases, at the latest with the next `Execute`.

A converged render does not always hold an image of the current scene. Before a host saves or uses a converged image, it should read `renderError` and `snapshotError`:

- `renderError` set: the render failed. The delegate also warns `PrismRT: the render failed: <reason>`. Every bound AOV holds its empty value, the value a render of an empty scene gives: colour and `denoised` 0 (transparent), `depth` 1, `cameraDepth` infinity, the id AOVs -1, the others 0.
- `snapshotError` set: the last edits could not be prepared, and the image shows the last version of the scene that could. The delegate does not try again until the scene changes or the host calls `Restart`.

With no scene, or an output of zero size, the AOVs also hold their empty values once the render converges. The `denoised` AOV of a converged render is always the final denoise of that render; while it refines, it holds the preview, the latest denoise or the empty value, never an image of an earlier render.

PrismRT's usdview plugin (`prismUsdview`, in `tools/usdview_plugins/`) builds its heads-up display from these keys. It also passes usdview's selected instances to the delegate and adds the **Prism** menu.

## Diagnostic variables

| Variable | Effect |
| --- | --- |
| `PRISM_LOAD_PROFILE=1` | Prints a timeline of the loading phases to standard error, with wall and CPU time |
| `PRISM_FRAME_TIMELINE=<file>` | Writes when each stage of each picture ran (below) |
| `PRISM_PROFILE_BUFFERS=1` | Measures the time spent writing buffers |
| `PRISM_MDL_VERBOSE=1` | Prints the MDL compiler's messages |
| `PRISM_VERBOSE_LIGHTS=1` | Prints the light table and the spheres light paths are aimed at |
| `PRISM_CAUSTIC_AIM=off` or `cones` | Light paths of the caustic pass leave the lights as their light does, not aimed at smooth surfaces, or are aimed without regard to what stands before them; the same image with other noise |
| `PRISM_CAUSTIC_DEBUG=pt` or `lt` | Renders caustics with only camera paths or only light paths |
| `PRISM_MATERIAL_THREADS` | Material compile threads; default half the hardware threads, at most 8 |
| `PRISM_MATERIAL_CONVERSION=hdmtlx` or `check` | Converts material networks with USD's hdMtlx, or with both converters to compare them |

Aimed light paths and camera paths each compute the weight of a path that both can find. For a small lamp far from the origin, single precision rounds the two ends differently: with a lamp of radius 0.01 at 1000 units the two weights add up to 1 within 0.5 % in the mean. Keep such scenes near the origin.

`tools/bench/benchmark_loading.py` measures loading in `testusdview`.

### The frame timeline

`PRISM_FRAME_TIMELINE=<file>` records an interactive session, from each camera change to the copy of its picture that the host shows. The file is a CSV table with one row per stage: `event`, `start` and `duration` in nanoseconds, `value`, `picture`, `view`, `error`, `thread` and `card`.

- `start` is on the clock of Python's `time.perf_counter_ns()`, so a host's script can add its own times. Rows with `card` 1 give the graphics card's own time of a stage; `error` says how far their `start` may be off.
- `picture` counts the previews, passes and denoised images; `view` is the camera revision they show.
- The stages are `camera`, `stop`, `preview`, `pass`, `trace`, `readback`, `filter`, `denoise`, `film`, `publish`, `tiles`, `execute`, `wait`, `upload` and `served`; `src/core/frame_timeline.h` describes them and their values. `upload` is the time between a host's `Map()` and `Unmap()`, or the upload in PrismRT's own tasks.
- The records stay in memory and are written when a render is complete, when the delegate is deleted and at exit. A row `lost` counts the records that found no memory.

`prism_hydra_view_timeline` is a small host that moves a camera at a fixed rate and adds its own rows `input`, `draw` and `shown`, in an OpenGL window with `--present`; without it the host maps each picture. The last line of its output gives the schedule: the time of the first input, the seconds of movement and rest, the inputs per movement, the repeats and the size.

## Tests

| Test | Checks |
| --- | --- |
| `prism_parity_*` | The two loaders against each other |
| `prism_hydra_validate_script`, `prism_hydra_validate_exports_script` | `tests/hydra/validate.py` and `validate_exports.py`: repeatability and parity |

`tests/hydra/usdview_smoke.py` and `usdview_motion.py` check picking, selection, AOVs and navigation in usdview. Run them with `testusdview --testScript`.
