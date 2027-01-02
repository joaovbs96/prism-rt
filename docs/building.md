# Build PrismRT

How to build PrismRT from source on Windows, Linux and macOS. Most users can [install a package or the Python wheel](site/get-started/install.md) instead.

PrismRT needs its dependencies first. The short way is to [download them as a bundle](#the-prebuilt-bundle): clone the repository (step 1) and run the commands there. Without the bundle, you build them yourself, which takes longer than PrismRT itself. With your own dependencies in place, the build on Windows is:

```powershell
cmake --preset prism-hydra
cmake --build --preset prism-hydra
. .\prism_env.ps1
build\RelWithDebInfo\PrismRT.exe --list-devices
```

On Linux (on macOS, use the preset `prism-hydra-mac` and the folder `build-mac`):

```sh
cmake --preset prism-hydra-linux
cmake --build --preset prism-hydra-linux
. ./prism_env.sh
build-linux/PrismRT --list-devices
```

## Requirements

| Platform | Tools |
| --- | --- |
| Windows x64 | Visual Studio 2022, PowerShell 7, git |
| Linux x86_64 | GCC 14 or newer, or Clang with C++20; Ninja |
| macOS 14, Apple silicon | Command Line Tools, Ninja. Xcode for Open Image Denoise |
| All | CMake 3.24, Python 3.12 |

The GPU devices also need:

| Device | Needs |
| --- | --- |
| Vulkan | The Vulkan SDK, which contains DXC |
| Metal | DXC and SPIRV-Cross. Optionally, the headers of Apple's [Metal shader converter](https://developer.apple.com/metal/shader-converter/) for its shader path |

CMake looks for DXC in `PRISM_DXC`, `PRISM_DXC_EXECUTABLE`, the Vulkan SDK and then `PATH`. On macOS, DXC comes with the [Vulkan SDK for macOS](https://vulkan.lunarg.com/sdk/home#mac) (`<Vulkan SDK>/macOS/bin/dxc`): set `VULKAN_SDK`, or point `PRISM_DXC` at the `dxc` executable.

## Dependencies

The build scripts take the versions from [`tools/deps.json`](../tools/deps.json). Those of the libraries are the ones of the [prebuilt bundle](dependency_bundle.md), and a test compares the two lists. The sources are not patched. [Supported versions](site/supported-versions.md) lists the versions of the packages and the policy for other versions.

| Dependency | Required | Windows | Linux | macOS |
| --- | --- | --- | --- | --- |
| oneTBB, Embree | yes | `tools/ci/fetch_prebuilt.ps1` | `tools/build_tbb_embree_oidn_linux.sh` | `tools/build_onetbb_macos.sh`, `tools/build_embree_macos.sh` |
| Image libraries: OpenImageIO, OpenColorIO, libktx and the libraries they read | yes (libktx optional) | `tools/build_image_deps_windows.ps1` | `tools/build_image_deps_linux.sh` | `tools/build_image_deps_macos.sh` |
| OpenUSD, MaterialX, OpenSubdiv | yes | `tools/build_deps_local.ps1` | `tools/ci/build_usd_stack_linux.sh` | `tools/ci/build_usd_stack_macos.sh` |
| NVIDIA MDL SDK | yes | `tools/ci/build_mdl_sdk.ps1` | `tools/build_mdl_sdk.sh` | `tools/build_mdl_sdk.sh` |
| Open Image Denoise | no | `tools/ci/build_oidn.ps1` | with oneTBB and Embree | `tools/ci/build_oidn_macos.sh` |
| vk_oidn, the Vulkan denoiser | no | `tools/ci/fetch_vk_oidn.ps1` | none | none |
| OpenVDB with the NanoVDB headers, for volumes | no | `tools/build_openvdb_windows.ps1` | `tools/build_openvdb.sh` | `tools/build_openvdb.sh` |
| SPIRV-Cross | on macOS, for the Metal device | none | none | `tools/build_spirv_cross_macos.sh` |
| nanobind, for Python | no | `pip` | `pip` | `pip` |

[Dependency options](dependencies.md) lists how each one is built. [Vulkan on Windows](windows_vulkan.md#why-the-mdl-sdk-is-built-from-source) explains why the MDL SDK comes from source.

## 1. Clone

```
git clone --recursive https://github.com/joaovbs96/prism-rt.git
```

Optional: `python tools/fetch_samples.py` fetches the [sample scenes](https://github.com/joaovbs96/prism-rt-samples) into `external/samples`, and the build then installs and tests them. Without them, it installs only the copies of CornellBox, InOneWeekend and QuadTest in `assets/scenes` and of the car paint in `assets/materials`.

## 2. Build the dependencies

### The prebuilt bundle

The prebuilt bundle has every library of the table above except vk_oidn and nanobind. With it, skip the rest of this step and step 3. The script checks the files and prints their folder as its last line. Put that folder in place of `<bundle>`.

On Linux (on macOS, use the preset `bundle-macos` and the folder `build-mac`):

```sh
python3 tools/fetch_deps.py --profile full
export PRISM_DEPS_PREFIX=<bundle>
cmake --preset bundle-linux
cmake --build --preset bundle-linux
. ./prism_env.sh
build-linux/PrismRT --list-devices
```

On Windows, `Python3_ROOT_DIR` selects the bundle's own Python:

```powershell
python tools\fetch_deps.py --profile full
$env:PRISM_DEPS_PREFIX = "<bundle>"
cmake --preset bundle-windows "-DPython3_ROOT_DIR=<bundle>\python"
cmake --build --preset bundle-windows
. .\prism_env.ps1
build\RelWithDebInfo\PrismRT.exe --list-devices
```

The Vulkan device is built only if CMake finds the Vulkan SDK ([Requirements](#requirements)). See also [Updating the dependency bundle](dependency_bundle.md).

### Your own build of the dependencies

Run the commands for your system in this order. `<deps>` is the folder for the results. `<work>` is a temporary folder: OpenUSD needs about 20 GB there.

### Windows

```powershell
.\tools\ci\fetch_prebuilt.ps1 -Prefix <deps> -Components tbb,embree
.\tools\build_image_deps_windows.ps1 -WorkDir <work> -Root <deps>
.\tools\build_deps_local.ps1 -TbbRoot <deps>\<oneTBB> -WorkDir <work>\usd -OcioRoot <deps>\<image libraries>
.\tools\ci\build_mdl_sdk.ps1 -Prefix <deps>\mdl-sdk -WorkDir <work>\mdl -ImageDepsPrefix <deps>\<image libraries>
# Optional, the denoisers:
.\tools\ci\build_oidn.ps1 -TbbRoot <deps>\<oneTBB> -WorkDir <work> -Prefix <deps>\oidn
.\tools\ci\fetch_vk_oidn.ps1 -WorkDir <work> -Prefix <deps>\vk_oidn
# Optional, for volumes:
.\tools\build_openvdb_windows.ps1 -WorkDir <work>\openvdb -Root <deps> -TbbRoot <deps>\<oneTBB> -ImageDepsPrefix <deps>\<image libraries>
```

Use short folder names, such as a `deps` folder at the top of a drive.

### Linux

```sh
tools/build_tbb_embree_oidn_linux.sh <work> <deps>
tools/build_image_deps_linux.sh <work> <deps>
tools/ci/build_usd_stack_linux.sh --prefix <deps> --tbb <oneTBB> --ocio <image libraries> \
    --source <work>/usd --python <python3.12>
tools/fetch_clang_linux.sh <work> <deps>    # clang 12.0.1 for the MDL SDK
tools/build_mdl_sdk.sh <work> <deps> <image libraries> <clang 12.0.x>
# Optional, for volumes:
tools/build_openvdb.sh <work> <deps> <oneTBB> <image libraries>
```

The manylinux container of the wheels builds the same stack with separate scripts (see [Building the Python package](python_build.md)); `tools/ci/build_usd_stack_linux.sh` is the one for a local build.

### macOS

```sh
tools/build_onetbb_macos.sh <work> <deps>
tools/build_embree_macos.sh <work> <deps> <oneTBB>
tools/build_image_deps_macos.sh <work> <deps>
tools/ci/build_usd_stack_macos.sh --source-dir <work>/usd --prefix <deps> --tbb-root <oneTBB> \
    --ocio-root <image libraries> --python <python3.12>
tools/ci/build_clang_macos.sh <work> <deps>
tools/build_mdl_sdk.sh <work> <deps> <image libraries> <clang 12.0.x>
tools/build_spirv_cross_macos.sh <work> <deps>
```

`build_clang_macos.sh` builds clang 12.0.1 natively, for the MDL SDK. `build_spirv_cross_macos.sh` builds SPIRV-Cross for the Metal device into `<deps>/spirv-cross-<version>`. Optional, for the denoiser and for volumes:

```sh
tools/ci/build_oidn_macos.sh --work-dir <work> --prefix <deps>/oidn --tbb-root <oneTBB>
tools/build_openvdb.sh <work> <deps> <oneTBB> <image libraries>
```

`tools/ci/build_usd_stack_macos.sh --prefix <deps>` installs OpenSubdiv, MaterialX and OpenUSD into `<deps>/osd`, `<deps>/mtlx` and `<deps>/usd` (the Linux script does the same).

The Metal device, on by default, needs SPIRV-Cross, or the headers of Apple's converter: without either, configure stops. Pass `-DPRISM_SPIRV_CROSS_ROOT=<deps>/spirv-cross-<version>` or set the environment variable of the same name (step 3); CMake also takes the Vulkan SDK's copy when `VULKAN_SDK` is set. To build without the Metal device, pass `-DPRISM_ENABLE_METAL=OFF`. The release packages and wheels are built with SPIRV-Cross only. The converter path needs `PRISM_METAL_SHADER_CONVERTER=ON` and the converter's headers at build time (`PRISM_METAL_SHADER_CONVERTER_DIR`) and its library on each Mac at run time. See [Metal shader paths](metal_shader_paths.md).

### nanobind

For the [Python package](python_build.md):

```
pip install --no-deps --target <deps>/nanobind-3.1.0 nanobind==3.1.0
```

3.1.0 is the version in `tools/deps.json`.

## 3. Tell CMake where they are

Copy `cmake/PrismLocalDependencies.cmake.example` to `cmake/PrismLocalDependencies.cmake`. Edit the folders in it, or set these environment variables:

| Variable | Folder |
| --- | --- |
| `PRISM_OPENUSD_ROOT`, `PRISM_MATERIALX_ROOT`, `PRISM_OPENSUBDIV_ROOT` | OpenUSD, MaterialX, OpenSubdiv |
| `PRISM_TBB_ROOT`, `PRISM_EMBREE_ROOT`, `PRISM_MDL_SDK_ROOT` | oneTBB, Embree, the MDL SDK |
| `PRISM_IMAGE_DEPS_PREFIX` | The image libraries |
| `PRISM_OIDN_ROOT`, `PRISM_VK_OIDN_ROOT` | The denoisers |
| `PRISM_OPENVDB_ROOT` | OpenVDB |
| `PRISM_SPIRV_CROSS_ROOT` | SPIRV-Cross, for the Metal device on macOS |
| `PRISM_NANOBIND_ROOT` | nanobind |
| `PRISM_USD_PBRT_ROOT`, `PRISM_USD_MITSUBA_ROOT` | The [scene plugins](scene_plugins.md) |
| `PRISM_USD_FILEFORMATS_ROOT` | The [glTF and OBJ plugins](deployment.md#gltf-and-obj-plugins), to test PrismRT with them |
| `PRISM_VIEWER_ROOT` | [PrismRT Viewer](deployment.md#prismrt-viewer), to make its package |

On Windows, also copy `prism_local_env.ps1.example` to `prism_local_env.ps1`. It sets the folders that programs need at run time. Git ignores both copies.

You can also pass the CMake variables directly: `pxr_DIR`, `MaterialX_DIR`, `OpenSubdiv_DIR`, `TBB_DIR`, `embree_DIR`, `MDL_SDK_DIR`, `OpenImageDenoise_DIR`, `nanobind_DIR` and `CMAKE_PREFIX_PATH`. Then also set `PRISM_MATERIALX_LIBRARY_PATH` and `PRISM_MATERIALX_MDL` to MaterialX's `libraries` and `libraries/mdl`.

## 4. Configure and build

| Preset | Platform | Build folder |
| --- | --- | --- |
| `prism-hydra` | Windows | `build` |
| `prism-hydra-linux` | Linux | `build-linux` |
| `prism-hydra-mac` | macOS | `build-mac` |
| `prism-standalone` | Windows, without the Hydra delegate | |
| `bundle-windows`, `bundle-linux`, `bundle-macos` | The Hydra delegate with the [prebuilt bundle](#the-prebuilt-bundle) | as the presets above |

The `bundle-*` presets build with [volumes](volumes.md), the `prism-*` presets without. To add them there, build OpenVDB in step 2 and add `-DPRISM_ENABLE_OPENVDB=ON` when you configure.

Run `prism_env.ps1` or `prism_env.sh` in each new terminal before you start a program from the build folder. For a build folder with another name, set `PRISM_BUILD_DIR` to it first (absolute, or relative to the script). In an installed copy, both scripts ignore the variable.

CMake uses the first Python 3.12 it finds, and needs its development files (headers and library). To choose one, such as the Python that OpenUSD was built with, pass `-DPython3_ROOT_DIR=<Python prefix>`.

| CMake option | Effect |
| --- | --- |
| `PRISM_BUILD_HYDRA` | Build the Hydra delegate. Off by default; the `prism-hydra*` presets set it |
| `PRISM_BUILD_PYTHON` | Build the Python package. On by default when CMake finds nanobind and Python |
| `PRISM_ENABLE_VULKAN` | Build the Vulkan device. On by default when CMake finds the Vulkan SDK and DXC. `ON` fails if either is missing |
| `PRISM_ENABLE_METAL` | Build the Metal device. On by default on macOS |
| `PRISM_METAL_SHADER_CONVERTER` | Build the [converter path](metal_shader_paths.md) of the Metal device. Off by default |
| `PRISM_METAL_SHADER_CONVERTER_DIR` | Folder of Apple's converter, with `include` and `lib`. Required with `PRISM_METAL_SHADER_CONVERTER` |
| `PRISM_METAL_SPIRV_CROSS` | Build the SPIRV-Cross path of the Metal device |
| `PRISM_SPIRV_CROSS_ROOT` | Folder of SPIRV-Cross. Without it, CMake uses the Vulkan SDK's copy |
| `PRISM_ENABLE_OPENVDB` | Read OpenVDB volumes (UsdVol, `Scene.add_volume`; needs OpenVDB with its NanoVDB headers). Off by default: volumes then render nothing and warn |
| `PRISM_ENABLE_OIDN`, `PRISM_ENABLE_VK_OIDN`, `PRISM_ENABLE_KTX` | Optional libraries, on when found |
| `PRISM_CPU_AVX2` | Windows (MSVC) only: compile PrismRT for AVX2 (`/arch:AVX2`). Off by default. Other compilers ignore it |
| `PRISM_STRICT_DEPENDENCY_VERSIONS` | Fail if a version differs from `tools/deps.json`. On by default on Windows |
| `PRISM_CHECK_SHADERS` | Compile every GPU shader variant with DXC during the build (below). On by default |
| `PRISM_SHADER_PACK` | Compile the common Vulkan shaders into `prism_shaders.pack` (below). Off by default |
| `PRISM_SHADER_PACK_JOBS` | DXC processes the shader pack runs at once; `0`, the default, is half the hardware threads, at most 8 |

### GPU shader check

The GPU devices compile their shaders with DXC at run time. So that a shader error fails the build and not a render, the build compiles every built-in shader variant with the configured DXC: the kernels for each set of kernel features, with and without light AOVs, the callable and raygen variants, the per-material callables and the denoiser, for Vulkan (SPIR-V) and for both Metal paths (DXIL and SPIR-V). The check (`prism_shader_check`, target `prism_shader_check_run`) runs again only when a shader or the core library changed, and then compiles only the variants whose source changed. It checks DXC's front end (`-fcgl`); `prism_shader_check --full` compiles with the devices' own options, which takes much longer. The steps after DXC on macOS (Apple's converter, SPIRV-Cross, Metal's compiler) and each scene's material code are not part of it.

The sources of the variants that failed are in `<build folder>/shader_check/<config>`. `prism_shader_check --list` lists the variants, `--only <text>` compiles some of them and `--dump` writes their sources.

### Shader pack

The packages and wheels of Windows and Linux carry a shader pack; other builds leave it out by default, because every change to a shader compiles it again. With `PRISM_SHADER_PACK=ON` the build compiles the Vulkan shaders that hold no material code and that common scenes use into `prism_shaders.pack`, beside the core library. The Vulkan device then takes these shaders from the file and does not run DXC for them; the GPU driver still builds them once. The list is the table in `src/device/vulkan/packed_shaders.cpp`; `prism_shader_pack --list` prints it. A shader that is not in the file, or whose source or DXC options changed, is compiled at run time as before. Shaders that differ only in how they reorder rays are compressed together, which keeps the file small. A file that another version of DXC wrote, or that has another format, is not used.

The environment variable `PRISM_SHADER_PACK` names another file, and `PRISM_SHADER_PACK=0` turns the pack off. A `PRISM_DXC` other than the build's DXC, or than the DXC of the wheel (`PRISM_DXC_DEFAULT`), also turns it off. The launchers of the packages clear both variables and always use the package's DXC and shaders.

### Several Python versions

1. Build OpenUSD with `tools/build_deps_local.ps1 -PythonRoot <python>`.
2. Copy `cmake/PrismLocalDependencies.cmake` and `prism_local_env.ps1` to new names (Windows).
3. Configure a second build folder with `-DPRISM_LOCAL_DEPENDENCIES=cmake/<name>.cmake`.
4. Run `. .\prism_env.ps1 -LocalEnv <name>.ps1 -BuildDir <build folder>`, or set `PRISM_LOCAL_ENV` and `PRISM_BUILD_DIR`.

## 5. Test

```
ctest --test-dir <build folder> -C RelWithDebInfo -j 1
```

`<build folder>` is the preset's folder from step 4: `build` on Windows, `build-linux` on Linux, `build-mac` on macOS. Use `-j 1`: some tests share temporary files. `-LE gpu` runs only the CPU tests. For the exact tests CI runs, use `tools/run_ci_tests.py` with a build configured by a `ci-*` preset. See [Contribute and test](site/development.md#tests).

If CMake reports an old compiler after a Visual Studio update, delete `build\CMakeCache.txt` and `build\CMakeFiles`.

## Minimum versions

Configure fails below the hard minimum, and warns below the tested minimum. With `-DPRISM_STRICT_DEPENDENCY_VERSIONS=OFF`, the default on Linux and macOS, OpenEXR 3.1 and classic TBB 2020.3 are accepted below their hard minimums, with a warning (`relaxed` in `tools/deps.json`). These are minimums: the scripts build, and the packages use, the versions pinned in `tools/deps.json` ([supported versions](site/supported-versions.md)), such as MaterialX 1.39.6, the MDL SDK 2026.0.2, nanobind 3.1.0 and the Vulkan SDK 1.4.321.0.

| Dependency | Hard | Tested | Reason for the hard minimum |
| --- | --- | --- | --- |
| CMake | 3.24 | 3.24 | Weak library linking |
| OpenUSD | 26.08 | 26.08 | Hydra renderer plugin API |
| MaterialX | 1.39.3 | 1.39.5 | First MDL 1.10 generator |
| NVIDIA MDL SDK | 2026.0.0 | 2026.0.0 | BSDF data structures |
| OpenSubdiv | 3.5.1 | 3.5.1 | CMake package |
| oneTBB | 2021.3 | 2021.9 | Task API that OpenUSD uses. Classic TBB 2020.3 is accepted with `PRISM_STRICT_DEPENDENCY_VERSIONS=OFF` |
| Embree | 4.0 | 4.0 | Embree 4 ray queries |
| Open Image Denoise | none | 2.3.0 | |
| OpenImageIO | 2.5 | 2.5 | Texture system API |
| OpenEXR | 3.2 | 3.5.2 | Core API read of tiled texture files. 3.1 has no `exr_get_tile_counts`; the code computes the counts there, and 3.1 is accepted with `PRISM_STRICT_DEPENDENCY_VERSIONS=OFF` |
| OpenColorIO | 2.2 | 2.5 | Built-in configs. Before 2.5 there are no ACES 2.0 views |
| nanobind | 2.4.0 | 2.4.0 | `nb::isinstance` |
| Vulkan SDK | none | 1.3.261 | |

[Older dependency stacks](deployment.md#older-dependency-stacks-best-effort) has notes on builds with old versions.

## Source layers

A source file includes only files of its own layer or of a lower one. `prism_layering_test` runs `tools/check_layers.py` to check this.

| Layer, lowest first | Folders |
| --- | --- |
| Public SDK | `include/prism/` |
| Core utilities | `src/core/` |
| Shared integrator | `shaders/integrator/`, `shaders/shared/` |
| Foundations | `src/color/`, `texture/`, `cache/`, `mesh/`, `camera/`, `motion/`, `lights/`, `bake/`, `output/` |
| Material program interface | `src/material/program/` |
| Material producers | `src/material/materialx/`, `mdl/` |
| Material pipeline | `src/material/` |
| Scene | `src/scene/` |
| Devices | `src/device/`, `shaders/gpu/` |
| Session and renderer | `src/session/`, `src/renderer/`, `src/selftest/` |
| Loaders | `src/usd/`, `src/gltf/`, `src/obj/`, `src/io/` |
| Front ends | `src/cli/`, `src/hydra/`, `python/src/` |

More rules:

- The material producers do not include each other. The loaders do not include each other either; all of them may include `src/io/`.
- The devices use the material program interface, not the MDL SDK. The CPU device is an exception: it uses `mdl_material.h`.
- The front ends use the session, not a device.
- The public headers include only `prism/` and standard headers.

`tools/layering_allowlist.txt` lists the known violations. `python tools/check_layers.py --write-allowlist` rewrites it from the current violations.

## Updating OpenImageIO

The CPU device uses its own copy of OpenImageIO's texture filter (`PRISM_TEXTURE_SAMPLER=native`; `oiio` selects the original). The two must give identical results. After an update, run `prism_native_sampler_test`, the `prism_texture_sampler_*` tests and `tools/bench/texture_sampler_bench.py`.
