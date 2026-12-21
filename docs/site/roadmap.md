# Known limitations

What PrismRT does not support, and what is planned.

## Platforms

We run the test suite on each platform, on the devices below.

| Platform | Devices |
| --- | --- |
| Windows x64 | CPU, Vulkan |
| Linux x86_64 | CPU, Vulkan |
| macOS on Apple silicon | CPU, Metal |

Vulkan has been tested only on NVIDIA GPUs. AMD and Intel GPUs with `VK_KHR_ray_query` are expected to work, but are not tested.

## Limitations

- Curves render on the CPU and Vulkan devices, as round tubes, with MaterialX hair BSDFs; the Metal device skips them. Points and OpenVDB volumes do not render.
- A scene with more images than the Vulkan device can bind fails on Vulkan, and the automatic fallback to the CPU does not always work. Use `--device cpu`.
- The packaged usdview cannot open glTF and OBJ files: the packages include no OpenUSD file format plugin for them.
- [glTF](../gltf.md#known-gaps): no animation, skinning, morph targets, Draco or meshopt compression, or diffuse transmission.
- [OBJ](../obj.md#known-gaps): some MTL statements and vertex colours are ignored.
- [MaterialX](../materialx_compatibility.md#deliberate-non-repairs): some differences from the specifications remain.
- There is no generated API reference. The headers, and `help()` in Python, describe each call.

## Planned

In no fixed order:

- curves on the Metal device, and ribbons; volumes;
- a reliable fallback to the CPU for very large scenes on Vulkan;
- macOS and Linux packages and wheels built in CI, as the Windows package is.

Requests are welcome as [GitHub issues](https://github.com/joaovbs96/prism-rt/issues).
