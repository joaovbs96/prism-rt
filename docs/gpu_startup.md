# The first GPU image

The first render of a scene on a GPU takes longer than the next ones. This page says why, what you see meanwhile, and how to shorten the wait in your own application.

## What happens at start-up

1. PrismRT loads the scene and compiles its materials.
2. It loads textures, and builds the acceleration structures.
3. It compiles shaders for this set of materials and features, and the GPU driver builds them.
4. The GPU renders.

Steps 1 to 3 overlap where they can. PrismRT [caches](caches.md) what it compiled, so a later run with the same materials is much faster. The first run after you install PrismRT, change the GPU driver or clear the cache pays again. Scenes with volumes, and some with smooth glass, wait longest: the GPU driver builds much larger shaders for them.

## What you see

| Where | While the GPU prepares |
| --- | --- |
| usdview and interactive Hydra hosts | The CPU renders a preview. The heads-up display shows `Device` and `Status` |
| C++ and Python progressive sessions (`start()`) | The CPU renders first, then the GPU takes over |
| Command line, `render()`, `prism_hydra_render` | Nothing is shown; the process waits and then renders |
| PrismRT Viewer | The status shows the preparation stage, then the samples |

The CPU preview is skipped for scenes with more geometry than `prism:device:gpuPreparationPreviewMaxMiB` (8192 MiB). `prism:device:gpuPreparationPreview` set to false turns it off.

**Vulkan.** An interactive render of a scene whose main shader (the kernel) is not cached yet does not wait for it. It starts with *callables*, small shaders compiled one per material, while the kernel compiles in the background. The kernel takes over at the next pass after it is ready, and the image keeps accumulating. If the kernel is ready before the callables, as it can be in a scene with volumes, the render starts with the kernel. Such an image mixes samples of the two layouts, which differ only by rounding. A later edit that needs another kernel, such as adding the first light, does not stop the render either.

Offline renders (the command line, `render()`, `prism_hydra_render`) wait for the kernel, so the same command always gives the same image. Turning off `prism:device:gpuPreparationPreview` also makes interactive renders wait.

**Metal** compiles its shaders before the GPU renders; the CPU preview covers the wait in usdview.

## Start the GPU early in your application

In C++ and Python, ask for the device before you load the scene. The GPU then compiles shaders while the materials load. Images do not change.

```python
import prismrt as prism

r = prism.Renderer()
r.prepare_device("auto")          # returns at once
scene = r.create_scene()
prism.usd.load(scene, "scene.usda")
scene.commit()
session = r.create_session(scene, device="auto", camera="/World/Camera")
prism.io.write("out.png", session.render(), r)
```

```cpp
renderer.prepareDevice(prism::DevicePreference::Auto);   // returns at once
// load and commit the scene
auto session = renderer.createSession(scene, options);   // options.device = Auto
```

- A device in the call wins over `PRISM_DEVICE`, also `"auto"`. Leave the argument out to use the variable.
- Pass the same device to `prepare_device` and `create_session`. The next session takes the prepared device, once. Another device replaces it.
- Errors and CPU fallbacks are reported by `create_session`.
- The optional `settings` argument (and keywords in Python) says which `RenderSettings` the session will use, so the right shaders are chosen.
- The CPU needs no preparation.

The command line does this itself, and so do `preview_material` and `render_backdrop`. Hydra hosts have nothing to call. To compile everything before the first frame of a session, call `Session::prepare()` (Python `prepare()`).

## Shaders built ahead of time

The packages and wheels for Windows and Linux carry the Vulkan shaders that common scenes use, and that hold no material code, already compiled. PrismRT takes them from the file beside its library. The GPU driver still builds each of them for your GPU the first time, which the file does not shorten. A shader that is not in the file compiles as before. The environment variable `PRISM_SHADER_PACK=0` turns the file off, but the launchers of the packages clear it. A source build makes the file with `PRISM_SHADER_PACK=ON` ([Build PrismRT](building.md#shader-pack)).

## If the wait is a problem

| Try | Why |
| --- | --- |
| Keep the cache: do not clear `PRISM_CACHE_DIR` between runs | A cached shader needs no compile |
| Render a small test once after installing | Fills part of the cache |
| `--device cpu` for a single quick look | The CPU compiles no GPU shaders |
| `PRISM_VULKAN_BACKGROUND_KERNEL=0` | For diagnosis: every render waits for its kernel |

Set `PRISM_GPU_VERBOSE=1` to print the GPU's setup steps.
