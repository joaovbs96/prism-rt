# Concepts

The C++ and Python APIs have the same three objects:

| Object | Holds | Create it with |
| --- | --- | --- |
| `Renderer` | Options, colour management, the material compiler and the caches | `prism::Renderer()`, `prismrt.Renderer()` |
| `Scene` | Meshes, spheres, curves, volumes, instances, materials, lights, environments and cameras | `renderer.createScene()`, `renderer.create_scene()` |
| `Session` | A device, render settings, an image size and AOVs | `renderer.createSession(scene, options)`, `renderer.create_session(scene, ...)` |

They are cheap handles. A session keeps its scene alive, and a scene its renderer.

## From scene to image

```text
 files (USD, glTF, OBJ)  ─┐
                          ├─>  Scene  ── commit() ──>  Session  ── render() ──>  images
 arrays, descriptions    ─┘
```

1. **Fill the scene.** Load files or add objects. This only records edits.
2. **Commit.** `commit()` compiles materials, converts meshes and builds the acceleration structure. Later commits only process what changed.
3. **Render.** A session renders the last committed state of its scene.
4. **Read the images.** The colour and the other AOVs are linear floating-point images.

## Two ways to render

| Call | Use it for |
| --- | --- |
| `render()` | Scripts and batch jobs. It returns when the image is done |
| `start()` | Viewers. It renders in the background while you read images, pick and edit. A new commit restarts the image |

<figure markdown="span">
  ![The Cornell box at 1, 8, 64 and 2048 samples per pixel, from grainy to clean](../../images/guides/python_convergence_strip.jpg){ loading=lazy }
  <figcaption markdown="span">An image fills in as samples accumulate: 1, 8, 64 and 2048 samples per pixel of `assets/scenes/CornellBox.usda`, on the CPU, adaptive sampling off. `start()` lets a viewer show each stage; `render()` returns the last.</figcaption>
</figure>

## Objects in a scene

- Meshes, sphere sets, curves and volumes are *prototypes*. An *instance* places a prototype with a transform and materials. Many instances can share one prototype.
- Objects are identified by handles, such as `MeshId`. Python also accepts their names.
- Transforms are 4x4 matrices in USD's layout: row vectors, with the translation in the last row. Cameras look along their local -Z axis.
- Edit a scene from one thread at a time. Sessions can render meanwhile.
- Errors are exceptions: `prism::Error` in C++ (failures PrismRT does not classify can be other `std::exception` types), subclasses of `prismrt.Error` in Python.

## Devices

A session renders on the [device](../../devices.md) you name: `cpu`, `vulkan` or `metal`. The default, `auto`, uses the GPU if it can.

## Caches

The first render of a scene prepares textures and compiles materials. PrismRT keeps the results on disk, so later renders start faster. See [Caches](../../caches.md).

## Next

- [C++ starter](cpp-starter.md): a complete program.
- [Python package](../../python.md): from `pip install` to AOVs and edits.
