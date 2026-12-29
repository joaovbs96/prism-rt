![@HEADER_ALT@](@HEADER_IMAGE@)

# PrismRT

**A physically based path tracer for OpenUSD, glTF and OBJ scenes with MaterialX materials, on CPU and GPU.**

`prismrt` is the Python package of PrismRT. Build a scene from NumPy arrays or load a USD, glTF or OBJ file, render it on the CPU, Vulkan or Metal, and get the images back as NumPy arrays. Materials are MaterialX OpenPBR, Standard Surface, glTF PBR and UsdPreviewSurface, plus custom networks of MaterialX BSDF nodes, all compiled through NVIDIA MDL. pbrt-v4 and Mitsuba 3 scenes open through two optional OpenUSD file-format plugins that ship in the wheel.

New in 1.1: curves and hair, OpenVDB volumes such as clouds, smoke and fire, and shadow catchers. The wheel now also installs the `prismrt` command. See [What's new](https://joaovbs96.github.io/prism-rt/whats-new/).

## Install

```
pip install prismrt
```

The wheels need no other software than NumPy, and no environment variables.

| | |
| --- | --- |
| Python | CPython 3.12 or later (one wheel per platform, stable ABI) |
| Platforms | Windows x64, Linux x86_64 (manylinux, glibc 2.28 or later), macOS 14 or later on Apple silicon |
| Devices | CPU everywhere; Vulkan 1.3 with ray queries on Windows and Linux; Metal on Apple silicon |

PrismRT uses the CPU when there is no suitable GPU. On macOS the wheels compile their Metal shaders with SPIRV-Cross, so Apple's shader converter is not needed.

### Companion packages

The libraries are larger than PyPI's 100 MiB file limit, so `prismrt` is split into four wheels. `pip install prismrt` installs all four, pinned to one version:

| Package | Contains |
| --- | --- |
| `prismrt` | The Python package, the extension modules and the renderer library |
| `prismrt-core` | OpenUSD, MaterialX, Embree, oneTBB, OpenImageIO, OpenColorIO and the shader compiler |
| `prismrt-mdl` | The NVIDIA MDL SDK |
| `prismrt-denoiser` | Open Image Denoise and the Vulkan denoiser's weights |

Install `prismrt` only. The other three are not meant to be installed alone.

## Example

A scene from arrays, rendered and written as a PNG, with no files needed:

```python
import numpy as np
import prismrt as prism

r = prism.Renderer()
scene = r.create_scene()

points = np.array([[-3, -3, 0], [3, -3, 0], [3, 3, 0], [-3, 3, 0]], np.float32)
indices = np.array([[0, 1, 2], [0, 2, 3]], np.int32)

scene.add_material(diffuse=(0.5, 0.5, 0.5), name="grey")
scene.add_material(diffuse=(0.8, 0.2, 0.1), name="red")
scene.add_mesh(points, indices=indices, name="floor_mesh")
scene.add_instance("floor_mesh", materials=["grey"], name="floor")
scene.add_spheres(np.array([[0, 0, 0.5]], np.float32), np.array([0.5], np.float32), name="ball_shape")
scene.add_instance("ball_shape", materials=["red"], name="ball")
scene.add_light("sphere", intensity=10, transform=prism.translate(1, -1, 3), name="lamp")
scene.add_environment(color=(0.25, 0.5, 0.75))
scene.add_camera(prism.Camera.look_at((0, -4, 2.5), (0, 0, 0.4), up=(0, 0, 1), vertical_fov=40), name="main")
scene.commit()

result = prism.render(scene, "main", width=640, height=360, samples=64)
prism.io.write("first.png", result)
```

To preview a MaterialX material on a shader ball, pass your own `.mtlx` file:

```python
result = prism.preview_material("marble.mtlx")
prism.io.write("marble.png", result)
```

To render a scene file without writing Python, use the `prismrt` command:

```
prismrt --scene scene.usda --camera /World/Camera --output out.png
```

## Documentation

- [Documentation](https://joaovbs96.github.io/prism-rt/)
- [Install](https://joaovbs96.github.io/prism-rt/get-started/install/) and [Quickstart](https://joaovbs96.github.io/prism-rt/quickstart/)
- [Python package](https://joaovbs96.github.io/prism-rt/python/) and [Python examples](https://joaovbs96.github.io/prism-rt/python-examples/)
- [Gallery](https://joaovbs96.github.io/prism-rt/gallery/)

## Links

- [Source code](https://github.com/joaovbs96/prism-rt)
- [Issue tracker](https://github.com/joaovbs96/prism-rt/issues)
- [Changelog](https://joaovbs96.github.io/prism-rt/changelog/)

## Licences

PrismRT is released under the [Apache License 2.0](https://github.com/joaovbs96/prism-rt/blob/main/LICENSE). The wheels bundle third-party libraries that keep their own licences. Their licence texts are installed with the packages, in the `licenses` folder of each package (for example `prismrt/licenses/` in `site-packages`).

## AI usage

PrismRT's code and documentation are written with the help of AI coding assistants; the author reviews, edits and tests every change.

Some of the sample scenes and materials are the project's own and were made the same way; [assets/ATTRIBUTION.md](https://github.com/joaovbs96/prism-rt/blob/main/assets/ATTRIBUTION.md) marks each of them. Every other scene, model, material and texture is the work of its credited authors; the project's changes to them, such as format conversions, are listed there too.
