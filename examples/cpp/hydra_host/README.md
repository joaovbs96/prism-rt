# A small Hydra host

Loads a USD stage, renders it with PrismRT through Hydra until the picture is finished, and writes a PNG file. It opens no window. Copy [main.cpp](main.cpp) as a start for your own host.

The program is built with OpenUSD only. It finds PrismRT's render delegate when it runs.

## Build

You need a C++20 compiler, CMake 3.20, OpenGL's development files and an installed OpenUSD with its imaging libraries. A PrismRT package has no OpenUSD headers, so use an OpenUSD of the same version as the package: [`tools/deps.json`](../../../tools/deps.json) names it, and [Building](../../../docs/building.md) shows how to build it. From the repository root:

```
cmake -S examples/cpp/hydra_host -B build-hydra-host -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=<OpenUSD>
cmake --build build-hydra-host --config Release
```

If CMake does not find one of OpenUSD's own dependencies, such as oneTBB or MaterialX, add its folder to `CMAKE_PREFIX_PATH`, with a semicolon between the folders and quotes around the list.

## Run

These commands are for Linux. `<prefix>` is the full path of the extracted [release package](../../../docs/site/get-started/install.md):

```sh
. <prefix>/env_setup.sh
export LD_LIBRARY_PATH=<prefix>/usd/lib:<prefix>/lib
build-hydra-host/hydra_host assets/scenes/CornellBox.usda /World/Camera cornell.png
```

The first line tells OpenUSD where the delegate is (`PXR_PLUGINPATH_NAME`). The second makes the program use the package's OpenUSD, so that the program and the delegate share one copy.

| Argument | Default | Meaning |
| --- | --- | --- |
| `scene` | Required | USD file |
| `camera` | Required | Camera prim path |
| `output` | `hydra_host.png` | Output file |
| `samples` | 64 | Samples per pixel |

It writes a picture of 640 × 360 pixels and prints the device that rendered it. `PRISM_DEVICE` chooses the device: `cpu`, `vulkan`, `metal` or `auto`.

## Points to note

- `Render` returns before the picture is finished. Call it again until `IsConverged` is true.
- A failed render also ends as converged. The statistics `snapshotError` and `renderError` have the reason.
- The colour buffer is linear and premultiplied, with the bottom row first. The example applies a plain sRGB curve, so the colours differ from those of the command line's default view.
- The colour is denoised by default. To turn that off, set `prism:denoise:enabled` to false in the same way as the samples.
- `SetEnablePresentation(false)` and `gpuEnabled = false` are for a program without a window. A viewer leaves both out.

## See also

- [Hydra internals](../../../docs/hydra_internals.md): how the delegate behaves in a host
- [Render settings](../../../docs/hydra_settings.md)
