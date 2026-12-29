# Known limitations

What PrismRT does not support.

## Platforms

We run the test suite on each platform, on the devices below.

| Platform | Devices |
| --- | --- |
| Windows x64 | CPU, Vulkan |
| Linux x86_64 | CPU, Vulkan |
| macOS on Apple silicon | CPU, Metal |

[Tested systems](get-started/install.md#tested-systems) lists what was tried. Other AMD GPUs, AMD on Linux and Intel GPUs are not tested yet; results are welcome ([self-test](../self_test.md)).

## Limitations

- Curves always render as round tubes. Ribbons (curves with authored `normals`) are not supported: they render as tubes too, with a warning. Moving curve points do not blur. See [Curves and hair](../curves.md#limits). `Points` prims do not render.
- [Volumes](../volumes.md#limits): no level sets, vector grids or instanced volumes in USD, and at most 4 GB of grids on a GPU.
- [Shadow catchers](../shadow_catcher.md#limits) show direct shadows only, and solid glass casts a full shadow.
- A scene with more than 8,000 lights renders on the CPU ([Devices](../devices.md#time-limits)).
- [glTF](../gltf.md#known-gaps): no morph targets, Draco or meshopt compression, diffuse transmission, animation or skinning.
- The packaged usdview and PrismRT Viewer do not open glTF and OBJ files.
- [OBJ](../obj.md#known-gaps): some MTL statements and vertex colours are ignored.
- [MaterialX](../materialx_compatibility.md#deliberate-non-repairs): some differences from the specifications remain.
- Linux: rarely, a Python program that uses `prismrt` can crash as it ends, after its work is done, when the system's own oneTBB package is installed. The images are complete, but the exit status reports a failure.
- Linux: usdview from a source build can stay blank on Wayland with the NVIDIA driver. Set `QT_QPA_PLATFORM=xcb` and `PYOPENGL_PLATFORM=glx`; the package does this by itself.
- There is no generated API reference. The headers, and `help()` in Python, describe each call.

## Requests

Requests are welcome as [GitHub issues](https://github.com/joaovbs96/prism-rt/issues).
