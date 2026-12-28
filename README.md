![A mosaic of PrismRT renders: the PrismRT logo, the MaterialEggs countertop, a glass of water, a sports car, the OpenPBR Shader Playground, the Open Chess Set, a glass mug of beads and an iridescent dish with olives](docs/readme/readme_header.jpg)
<sub>Scenes rendered by PrismRT: MaterialEggs countertop, Glass of Water, Sportscar, OpenPBR Shader Playground, The Open Chess Set, a glass mug of beads and Iridescent Dish with Olives. Credits in [assets/ATTRIBUTION.md](assets/ATTRIBUTION.md).</sub>

<p align="center"><strong>A physically based path tracer for OpenUSD, glTF and OBJ scenes with MaterialX materials, on CPU and GPU.</strong></p>

<p align="center">
  <a href="LICENSE"><img alt="Licence: Apache 2.0" src="https://img.shields.io/badge/licence-Apache%202.0-blue"></a>
  <a href="https://pypi.org/project/prismrt/"><img alt="PyPI" src="https://img.shields.io/pypi/v/prismrt"></a>
  <a href="https://joaovbs96.github.io/prism-rt/python/"><img alt="Python 3.12 or later" src="https://img.shields.io/badge/python-3.12%2B-blue"></a>
  <a href="https://joaovbs96.github.io/prism-rt/get-started/install/"><img alt="Platforms: Windows, macOS, Linux" src="https://img.shields.io/badge/platforms-Windows%20%7C%20macOS%20%7C%20Linux-informational"></a>
  <a href="https://joaovbs96.github.io/prism-rt/devices/"><img alt="Devices: CPU, Vulkan, Metal" src="https://img.shields.io/badge/devices-CPU%20%7C%20Vulkan%20%7C%20Metal-informational"></a>
</p>

<p align="center">
  <a href="https://github.com/joaovbs96/prism-rt/releases">Download</a> ·
  <a href="https://joaovbs96.github.io/prism-rt/">Documentation</a> ·
  <a href="https://joaovbs96.github.io/prism-rt/quickstart/">Quickstart</a> ·
  <a href="https://joaovbs96.github.io/prism-rt/gallery/">Gallery</a>
</p>

## Features

- **Front ends**: the hdPrism render delegate for usdview and other Hydra hosts built on a matching OpenUSD (26.11.1 in the packages), a command-line renderer, a C++ SDK, the `prismrt` Python package and the [PrismRT Viewer](https://joaovbs96.github.io/prism-rt/viewer/) (preview).
- **Devices**: one path tracer on the CPU, Vulkan and Metal.
- **Parity**: the command line, C++ and Python render identical images; Hydra and the GPUs match them within the sampling noise ([Parity](https://joaovbs96.github.io/prism-rt/parity/)).
- **Scenes**: USD in every front end; glTF 2.0 and OBJ from the command line, C++ and Python; pbrt-v4 and Mitsuba 3 through optional [OpenUSD plugins](https://joaovbs96.github.io/prism-rt/scene_plugins/).
- **Materials**: MaterialX OpenPBR, Standard Surface, glTF PBR and UsdPreviewSurface, plus custom networks of MaterialX BSDF nodes, all [compiled through NVIDIA MDL](https://joaovbs96.github.io/prism-rt/materials/support/).
- **Lights**: UsdLux sphere, rect, disk, cylinder, distant and dome lights, IES profiles, emissive meshes, light and shadow linking.
- **Geometry**: subdivision, displacement, instancing, UsdSkel skinning, [curves and hair](https://joaovbs96.github.io/prism-rt/curves/), [motion blur](https://joaovbs96.github.io/prism-rt/motion_blur/) and a [studio backdrop](https://joaovbs96.github.io/prism-rt/backdrop/) for any scene.
- **Volumes**: OpenVDB [clouds, fog, smoke and fire](https://joaovbs96.github.io/prism-rt/volumes/) on every device.
- **Light transport**: subsurface scattering, absorbing and nested dielectrics, caustics, dispersion, adaptive sampling.
- **Output**: [denoising](https://joaovbs96.github.io/prism-rt/denoising/), AOVs, multi-part EXR, OpenColorIO [colour management](https://joaovbs96.github.io/prism-rt/color_management/).

Points do not render yet. See the [known limitations](https://joaovbs96.github.io/prism-rt/roadmap/).

## Try it with Python

```sh
pip install prismrt
```

```python
import prismrt as prism

result = prism.preview_material("standard_surface_marble_solid.mtlx", samples=64)
prism.io.write("marble.png", result)
```

This renders a MaterialX material on a shader ball. The wheel does not include [this file](assets/materials/standard_surface_marble_solid.mtlx): download it, or use any `.mtlx` file. The wheels need Python 3.12 or later. See the [Python package](https://joaovbs96.github.io/prism-rt/python/) and the [examples](https://joaovbs96.github.io/prism-rt/python-examples/).

## Try it in PrismRT Viewer

[PrismRT Viewer](https://joaovbs96.github.io/prism-rt/viewer/#get-it) is a small window for USD scenes and MaterialX materials, as a preview. It is a download of its own: a setup program for Windows, a disk image for macOS and an archive for Linux.

## Try it in usdview

Download the PrismRT package from [Releases](https://github.com/joaovbs96/prism-rt/releases) and extract it to a folder with a short path, such as the root of a drive on Windows. It needs no installation. The package is named `prismrt-<version>-<os>-<arch>` and extracts to the folder `prismrt-<version>`. On macOS, first run `xattr -dr com.apple.quarantine prismrt-<version>`.

In the `prismrt-<version>` folder:

```sh
./usdview.sh scene.usda
./prism_render.sh --scene scene.usda --camera /World/Camera --output out.png
```

The first command opens a scene in usdview, and the second renders it from the command line. On Windows, use `usdview.bat` and `prism_render.bat`. Without arguments, both use a sample scene. The first render is slower, because PrismRT compiles the materials and [caches](https://joaovbs96.github.io/prism-rt/caches/) the result.

See [Install](https://joaovbs96.github.io/prism-rt/get-started/install/), the [Hydra render delegate](https://joaovbs96.github.io/prism-rt/hydra/) and the [command line](https://joaovbs96.github.io/prism-rt/cli/).

## Platforms and devices

| Platform | GPU device |
| --- | --- |
| Windows 11 (Windows 10 should work), x64 | `vulkan`: Vulkan 1.3 with `VK_KHR_ray_query` |
| Linux x86_64, glibc 2.28 or later | `vulkan`: Vulkan 1.3 with `VK_KHR_ray_query` |
| macOS 14 or later, Apple silicon | `metal`: Apple silicon; ray tracing in hardware from M3 |

The `cpu` device runs on all three. PrismRT uses the GPU if it can, else the CPU. [Tested systems](https://joaovbs96.github.io/prism-rt/get-started/install/#tested-systems) lists what was tried. Vulkan is also tested on a Radeon RX 9070 XT on Windows. Other AMD GPUs, AMD on Linux and Intel GPUs are not tested yet; results are welcome ([self-test](https://joaovbs96.github.io/prism-rt/self_test/)). See [Render devices](https://joaovbs96.github.io/prism-rt/devices/).

## More documentation

[FAQ](https://joaovbs96.github.io/prism-rt/faq/) · [C++ SDK](https://joaovbs96.github.io/prism-rt/sdk/) · [Build from source](https://joaovbs96.github.io/prism-rt/building/) · [Changelog](https://joaovbs96.github.io/prism-rt/changelog/)

## Help and contributions

- Questions, bugs and requests: [GitHub issues](https://github.com/joaovbs96/prism-rt/issues). Look at the FAQ first.
- Code and documentation: [CONTRIBUTING.md](CONTRIBUTING.md).
- Security problems: report them privately, as [SECURITY.md](SECURITY.md) describes.
- Citation: [CITATION.cff](CITATION.cff).

## Licence and credits

- The code is licensed under the Apache License, Version 2.0: see [LICENSE](LICENSE) and [NOTICE](NOTICE).
- The project's own renders, images and materials are licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
- Third-party assets keep their own licences. [assets/ATTRIBUTION.md](assets/ATTRIBUTION.md) lists the bundled assets and the scenes of the header image, which are not included; [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) lists the third-party libraries.
- The material preview uses the USD Working Group's [Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), unchanged, under CC BY 4.0 ([attribution](resources/shaderball/ATTRIBUTION.md)).

## AI usage

PrismRT's code and documentation are written with the help of AI coding assistants; the author reviews, edits and tests every change.

Some of the sample scenes and materials are the project's own and were made the same way; [assets/ATTRIBUTION.md](assets/ATTRIBUTION.md) marks each of them. Every other scene, model, material and texture is the work of its credited authors; the project's changes to them, such as format conversions, are listed there too.
