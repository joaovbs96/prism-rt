# Known limitations

What PrismRT does not support, and what is planned.

## Platforms

We run the test suite on each platform, on the devices below.

| Platform | Devices |
| --- | --- |
| Windows x64 | CPU, Vulkan |
| Linux x86_64 | CPU, Vulkan |
| macOS on Apple silicon | CPU, Metal |

[Tested systems](get-started/install.md#tested-systems) lists what was tried. Other AMD GPUs, AMD on Linux and Intel GPUs are not tested yet; results are welcome ([self-test](../self_test.md)).

## Limitations

- Curves render as round tubes, with MaterialX hair BSDFs. Points do not render.
- A scene with more than 8,000 lights renders on the CPU ([Devices](../devices.md#time-limits)).
- [glTF](../gltf.md#known-gaps): no morph targets, Draco or meshopt compression, diffuse transmission, animation or skinning.
- The packaged usdview and PrismRT Viewer do not open glTF and OBJ files.
- [OBJ](../obj.md#known-gaps): some MTL statements and vertex colours are ignored.
- [MaterialX](../materialx_compatibility.md#deliberate-non-repairs): some differences from the specifications remain.
- There is no generated API reference. The headers, and `help()` in Python, describe each call.

## Planned

In no fixed order:

- ribbons.

Requests are welcome as [GitHub issues](https://github.com/joaovbs96/prism-rt/issues).
