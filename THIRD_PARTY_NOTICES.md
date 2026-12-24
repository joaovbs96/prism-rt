# Third-party notices

PrismRT is licensed under the Apache License 2.0 ([LICENSE](LICENSE), [NOTICE](NOTICE)). It builds on the third-party components below, each under its own licence. The versions are those of [`tools/deps.json`](tools/deps.json), the project's single list of dependency versions.

"Built from source" components are downloaded and compiled by the build scripts (`tools/build_deps_local.ps1` on Windows; `tools/build_image_deps_linux.sh`, `tools/build_image_deps_macos.sh`, `tools/build_mdl_sdk.sh`, `tools/build_tbb_embree_oidn_linux.sh`, `tools/build_usd_linux.sh` and the other `tools/build_*.sh` scripts on Linux and macOS; `tools/ci/`); "submodule" components are git submodules in `external/`; "in the tree" means code in this repository derived from another project. The packages (`tools/package_windows.ps1`, `tools/package_macos.py`, `tools/package_linux.py`) and the Python wheel (`tools/build_wheel.py`) copy each component's own licence file into their `licenses` folder; the packaging scripts fail if a licence is missing.

## Linked or compiled in

| Component | Version | Licence | How PrismRT uses it |
| --- | --- | --- | --- |
| [Intel Embree](https://github.com/RenderKit/embree) | 4.4.0 | Apache-2.0 | CPU ray tracing; shared library shipped |
| [oneTBB](https://github.com/uxlfoundation/oneTBB) | 2022.2.0 | Apache-2.0 | Parallelism; shared library shipped |
| [OpenImageIO](https://github.com/AcademySoftwareFoundation/OpenImageIO) | 3.1.14 | Apache-2.0 (some files BSD-3-Clause) | Image input and output; built from source; shared library shipped |
| [OpenColorIO](https://github.com/AcademySoftwareFoundation/OpenColorIO) | 2.6.0 | BSD-3-Clause | Colour management; built from source; shared library shipped |
| [OpenEXR](https://github.com/AcademySoftwareFoundation/openexr) and [Imath](https://github.com/AcademySoftwareFoundation/Imath) | 3.5.2, 3.2.3 | BSD-3-Clause | EXR output and the GPU texture files; built from source; shared libraries shipped |
| [zstd](https://github.com/facebook/zstd) | 1.5.7 | BSD-3-Clause (dual-licensed with GPL-2.0; used under BSD) | GPU texture file compression; built from source; shared library shipped |
| [KTX-Software (libktx)](https://github.com/KhronosGroup/KTX-Software) | 4.4.2 | Apache-2.0, with the licences of what it bundles (Basis Universal: Apache-2.0; zstd: BSD-3-Clause) | KTX2 textures in glTF; built from source without ETC unpacking; shared library shipped |
| [OpenUSD](https://github.com/PixarAnimationStudios/OpenUSD) | 26.11.1 | Tomorrow Open Source Technology License 1.0 (Apache-2.0 based), with its NOTICE | Scene loading, Hydra; built from source, unmodified; shared libraries shipped, and in the wheels also hdx's default dome texture |
| [MaterialX](https://github.com/AcademySoftwareFoundation/MaterialX) | 1.39.6 | Apache-2.0 | Materials; built from source; shared libraries and the standard libraries shipped |
| [OpenSubdiv](https://github.com/PixarAnimationStudios/OpenSubdiv) | 3.6.1 | Modified Apache 2.0 ([tools/licenses/OpenSubdiv-LICENSE.txt](tools/licenses/OpenSubdiv-LICENSE.txt)) | Subdivision surfaces; built from source; linked statically on Windows and macOS, shared library shipped on Linux |
| &nbsp;&nbsp;with [GCC's OpenMP runtime (libgomp)](https://gcc.gnu.org/onlinedocs/libgomp/) | the build system's | GPL-3.0 with the GCC Runtime Library Exception 3.1 | Linux only: OpenSubdiv's threads; shared library shipped, unmodified but for its file name and run path |
| [NVIDIA MDL SDK](https://github.com/NVIDIA/MDL-SDK) | 2026.0.2 | BSD-3-Clause | Material compilation (native and HLSL backends); built from source without CUDA; shared libraries shipped |
| &nbsp;&nbsp;with [Boost](https://www.boost.org) headers | 1.91.0 | BSL-1.0 | Compiled into the MDL SDK's libraries |
| [Intel Open Image Denoise](https://github.com/RenderKit/oidn) | 2.5.1 | Apache-2.0 | Denoising on the CPU and Metal; built from source; shared libraries shipped |
| [vk_oidn](https://github.com/nvpro-samples/vk_oidn) | 0.2.0 | Apache-2.0, with its NOTICE; the Open Image Denoise network weights it packs are Apache-2.0 | Denoising on Vulkan; linked statically |
| [OpenVDB](https://github.com/AcademySoftwareFoundation/openvdb) | 14.0.0 | Apache-2.0 | Reads `.vdb` volumes; built from source; shared library shipped |
| &nbsp;&nbsp;with NanoVDB | part of OpenVDB | Apache-2.0 | Volume grids on the CPU and the GPU (headers); compiled into `prism` and the GPU kernels |
| &nbsp;&nbsp;with [Blosc](https://github.com/Blosc/c-blosc) | bundled by OpenVDB | BSD-3-Clause, with LZ4 (BSD-2-Clause) and FastLZ (MIT) | Compressed `.vdb` files; compiled into OpenVDB |
| &nbsp;&nbsp;with [Imath](https://github.com/AcademySoftwareFoundation/Imath)'s `half` | bundled by OpenVDB | BSD-3-Clause | 16-bit floats; compiled into OpenVDB |
| [tinygltf](https://github.com/syoyo/tinygltf) | submodule | MIT | glTF loading; compiled into `prism` |
| &nbsp;&nbsp;with [nlohmann/json](https://github.com/nlohmann/json) | bundled by tinygltf | MIT | JSON parsing |
| &nbsp;&nbsp;with [stb_image, stb_image_write](https://github.com/nothings/stb) | bundled by tinygltf | MIT or public domain (Unlicense) | glTF image decoding |
| [tinyobjloader](https://github.com/tinyobjloader/tinyobjloader) | submodule | MIT | OBJ/MTL loading; compiled into `prism` |
| [Vulkan headers](https://github.com/KhronosGroup/Vulkan-Headers) | Vulkan SDK 1.4.321.0 | Apache-2.0 or MIT | Vulkan device (headers only) |
| [Vulkan loader](https://github.com/KhronosGroup/Vulkan-Loader) | Vulkan SDK 1.4.321.0 | Apache-2.0 ([tools/licenses/Vulkan-Loader-LICENSE.txt](tools/licenses/Vulkan-Loader-LICENSE.txt)) | `vulkan-1.dll`; shipped in the Windows package |
| [DirectX Shader Compiler (DXC)](https://github.com/microsoft/DirectXShaderCompiler) | Vulkan SDK 1.4.321.0 | University of Illinois/NCSA Open Source License, with LLVM's third-party notices ([tools/licenses/DXC-LICENSE.txt](tools/licenses/DXC-LICENSE.txt)) | Compiles the GPU kernels at run time; shipped in the packages |
| [SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross) | Vulkan SDK 1.4.321.0 | Apache-2.0 ([tools/licenses/SPIRV-Cross-LICENSE.txt](tools/licenses/SPIRV-Cross-LICENSE.txt)) | macOS only: translates the Metal kernel from SPIR-V to MSL; linked statically into `prism` |
| [nanobind](https://github.com/wjakob/nanobind) | 3.1.0 | BSD-3-Clause | Python bindings (`prismrt`); compiled into the extension module |
| &nbsp;&nbsp;with [robin-map](https://github.com/Tessil/robin-map) | bundled by nanobind | MIT | Hash maps of the bindings |
| [usd-pbrt](https://github.com/joaovbs96/usd-pbrt) and [usd-mitsuba](https://github.com/joaovbs96/usd-mitsuba) | 1.0.0 | Apache-2.0, with their NOTICE files | OpenUSD file-format plugins (usdPbrt, usdMitsuba) that open pbrt-v4 and Mitsuba 3 scenes; shipped in the wheel and the packages, loaded by USD as plug-ins |
| &nbsp;&nbsp;with [usd-scene-import-core](https://github.com/joaovbs96/usd-scene-import-core) | bundled by the plugins | Apache-2.0 | Shared scene-import code; compiled into the plugins |
| &nbsp;&nbsp;with [pugixml](https://pugixml.org/) | 1.16, bundled by the core | MIT | XML parsing of Mitsuba scenes; compiled into usdMitsuba |
| &nbsp;&nbsp;with [tinyobjloader](https://github.com/tinyobjloader/tinyobjloader) | 2.0.1, bundled by the core | MIT | OBJ meshes of pbrt and Mitsuba scenes; compiled into the plugins |
| &nbsp;&nbsp;&nbsp;&nbsp;with [fast_float](https://github.com/fastfloat/fast_float) | 8.0.2, embedded in tinyobjloader | MIT, Apache-2.0 or BSL-1.0 | Number parsing of OBJ files |
| &nbsp;&nbsp;with [tinyply](https://github.com/ddiakopoulos/tinyply) | 3.0, bundled by the core | Public domain (BSD-2-Clause where that is not recognised; notice in `tinyply.h`) | PLY meshes; compiled into the plugins |
| &nbsp;&nbsp;with [stb_image, stb_image_write](https://github.com/nothings/stb) | bundled by the core | MIT or public domain (Unlicense) | Radiance HDR images and PNG alpha; compiled into the plugins |
| &nbsp;&nbsp;with [tinyexr](https://github.com/syoyo/tinyexr) | 1.0.13, bundled by the core | BSD-3-Clause, with the OpenEXR code it includes (Copyright (c) 2002-2004 Industrial Light & Magic, a division of Lucas Digital Ltd. LLC; BSD-3-Clause, notice in `tinyexr.h`) | OpenEXR images; compiled into the plugins |
| &nbsp;&nbsp;with [miniz](https://github.com/richgel999/miniz) | 11.0.2, shipped with tinyexr | MIT | Compiled into the plugins only when they are built without zlib (the release builds use zlib); its licence ships either way |
| [USD-Fileformat-plugins](https://github.com/joaovbs96/USD-Fileformat-plugins), a fork of [Adobe's](https://github.com/adobe/USD-Fileformat-plugins) | 2026.12, commit in `tools/deps.json` | Apache-2.0 | OpenUSD file-format plugins (usdGltf, usdObj) that open glTF and OBJ files; shipped in the wheel and the packages, loaded by USD as plug-ins |
| &nbsp;&nbsp;with [tinygltf](https://github.com/syoyo/tinygltf) | 2.8.21 | MIT | glTF parsing; compiled into usdGltf |
| &nbsp;&nbsp;&nbsp;&nbsp;with [stb_image, stb_image_write](https://github.com/nothings/stb) | bundled by tinygltf | MIT or public domain (Unlicense) | Images inside glTF files; compiled into usdGltf |
| &nbsp;&nbsp;with [nlohmann/json](https://github.com/nlohmann/json) | 3.11.3 | MIT | JSON parsing; compiled into usdGltf |
| &nbsp;&nbsp;with [fmt](https://github.com/fmtlib/fmt) | 10.1.1 | MIT | Text formatting; compiled into usdObj |
| &nbsp;&nbsp;with [fast_float](https://github.com/fastfloat/fast_float) | 1.1.2 | MIT or Apache-2.0 | Number parsing; compiled into usdObj |
| PrismRT Viewer and its Hydra host | commits in `tools/deps.json` | Apache-2.0, with their NOTICE files | The viewer (preview) of the packages; separate programs |
| &nbsp;&nbsp;with [Rune](https://github.com/anomalyco/rune), Rust crates, the Rust standard library, the fonts Inter and IBM Plex Mono and [Tabler Icons](https://github.com/tabler/tabler-icons) | pinned by the viewer's `Cargo.lock`; icons 3.61.0 | MIT, Apache-2.0, BSD, 0BSD, ISC, Zlib, Unlicense, Unicode-3.0; fonts OFL-1.1 | Compiled into the viewer; every component and its licence text is in the package's `licenses/PrismRT-Viewer-third-party-notices.txt` |
| Metal shader converter (Apple) | - | Headers: Apache-2.0. Library: Apple's licence for the Metal shader converter | Not in the release packages or wheels, which contain none of its code. Only source builds with `PRISM_METAL_SHADER_CONVERTER=ON` compile against its headers and load the user's installed library at run time; never redistributed |

### Libraries built with OpenImageIO and OpenColorIO

Built from source with them (`tools/deps.json` `image_deps`) and shipped as shared libraries in the packages, with each package's licence files in `licenses/image-libraries/`: expat (MIT), fmt (MIT), libdeflate (MIT), libjpeg-turbo (IJG, BSD-3-Clause and zlib), libpng (libpng licence), libwebp (BSD-3-Clause), minizip-ng (zlib), OpenJPH (BSD-2-Clause), pystring (BSD-3-Clause), robin-map (MIT), libtiff (libtiff licence), yaml-cpp (MIT), zlib (zlib). Some are linked statically into OpenColorIO (minizip-ng, pystring).

libjpeg-turbo: this software is based in part on the work of the Independent JPEG Group.

## Code in the tree derived from other projects

| Files | Derived from | Licence |
| --- | --- | --- |
| `src/core/rng.h` (the TEA hash and LCG random numbers) | NVIDIA's OptiX SDK samples | BSD-3-Clause, notice in the file and in `tools/licenses/NVIDIA-OptiX-samples-LICENSE.txt` (packages carry it in `licenses/`) |
| `shaders/integrator/types.h` (the TEA hash and LCG, the same code as `src/core/rng.h`) | NVIDIA's OptiX SDK samples | BSD-3-Clause, notice in `src/core/rng.h` |
| `shaders/integrator/types.h` (the Sobol direction numbers) | Joe and Kuo, direction numbers new-joe-kuo-6.21201 | BSD-style licence, notice in the file and below |
| `shaders/integrator/types.h` (nested uniform scrambling) | Burley, "Practical Hash-based Owen Scrambling", JCGT 2020 | Code listing of the paper |
| `shaders/integrator/types.h` (the `hashUint` integer hash, lowbias32) | Chris Wellons, hash-prospector | Public domain |
| `shaders/integrator/round_cubic.h` (the round cubic curve intersector) | Reshetov and Hart, "Modeling Hair Strands with Roving Capsules", SIGGRAPH 2024, https://doi.org/10.1145/3641519.3657450, and its [demonstration](https://github.com/areshetov/shadertoy_demo_of_rocaps) | CC0 1.0 |
| `include/prism/math/matrix4d.h` (vectors and 4x4 matrix) | OpenUSD, `pxr/base/gf` (`GfMatrix4d`, `GfVec3d`, `GfVec4d`) | Tomorrow Open Source Technology License 1.0, as listed for OpenUSD above |
| `src/camera/camera_projection.h`, `.cpp` (the camera projection and framing) | OpenUSD, `pxr/base/gf/frustum.cpp`, `pxr/imaging/cameraUtil` (`conformWindow.cpp`, `framing.cpp`) | Tomorrow Open Source Technology License 1.0, as listed for OpenUSD above |
| `src/texture/native_sampler.cpp` (the texture lookup and its filters) | OpenImageIO 3.1, `src/libtexture/texturesys.cpp` | Apache-2.0, notice in the file |
| `shaders/gpu/accessors.hlsl` (the reference texture filter, `PRISM_FEATURE_REFERENCE_TEXTURES`) | OpenImageIO 3.1, `src/libtexture/texturesys.cpp` | Apache-2.0, notice in the file |
| `src/material/materialx/repairs/layer_split_helpers.h` (the MDL of the layer-split helper nodes) | MaterialX's MDL library, `libraries/mdl/materialx/pbrlib_1_9.mdl` | Apache-2.0, notice in the file |
| `src/obj/obj_scene.h` (the OBJ face loop) | [embree-tinyobj-example](https://github.com/yumcyaWiz/embree-tinyobj-example), `include/scene.h` | MIT, notice in the file and in `tools/licenses/embree-tinyobj-example-LICENSE.txt` (packages carry it in `licenses/`) |

The licence of the Sobol direction numbers:

```
Copyright (c) 2008, Frances Y. Kuo and Stephen Joe
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

    * Redistributions of source code must retain the above copyright
      notice, this list of conditions and the following disclaimer.

    * Redistributions in binary form must reproduce the above copyright
      notice, this list of conditions and the following disclaimer in the
      documentation and/or other materials provided with the distribution.

    * Neither the names of the copyright holders nor the names of the
      University of New South Wales and the University of Waikato
      and its contributors may be used to endorse or promote products derived
      from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS ``AS IS'' AND ANY
EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDERS BE LIABLE FOR ANY
DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

## Shipped in the packages with usdview

The packages with usdview (Windows, macOS and Linux) also bundle a private Python for usdview:

| Component | Licence |
| --- | --- |
| [Python](https://www.python.org/) 3.12 | Python Software Foundation License, with the licences of the software it incorporates (`Doc/license.rst` of its source) |
| [PySide6](https://pypi.org/project/PySide6/) and Qt 6 (the version in `tools/deps.json`) | LGPL-3.0; Qt is dynamically linked, its libraries are replaceable files in `python\Lib\site-packages\PySide6` (Windows) and `python/lib/python3.12/site-packages/PySide6` (macOS, Linux). The packages carry the LGPL-3.0 and GPL-3.0 texts, the third-party code in Qt with its licences (`tools/licenses/Qt-third-party-notices.txt`, from the attribution files of the Qt sources; `tools/qt_third_party_notices.py` regenerates it) and where the source of that Qt and PySide6 release is (`tools/licenses/PySide6-Qt-NOTICE.txt`) |
| [ICU](https://icu.unicode.org/) 73 (Linux) | Unicode License Agreement for Data Files and Software (Unicode-DFS-2016), with the third-party licences in ICU's `LICENSE` (`tools/licenses/ICU-LICENSE.txt`); the PySide6 Linux wheel ships it beside Qt |
| [PyOpenGL](https://pypi.org/project/PyOpenGL/) | BSD-3-Clause and the BSD-style licences of the code it includes (`tools/licenses/PyOpenGL-LICENSE.txt`) |
| [NumPy](https://numpy.org/) | BSD-3-Clause; its wheel bundles OpenBLAS (BSD-3-Clause) and, on Linux, libgfortran (GPL-3.0 with the GCC runtime library exception) and libquadmath (LGPL-2.1-or-later), listed in its `LICENSE.txt` |
| [PyOpenColorIO](https://pypi.org/project/opencolorio/) | BSD-3-Clause (Windows, macOS; Linux when included) |
| Microsoft Visual C++ runtime | Redistributable under the Visual Studio licence terms (Windows) |
| libffi, bzip2, xz (liblzma) | MIT, bzip2 licence, public domain or 0BSD (Linux: the system's libraries the Python's ctypes, bz2 and lzma modules link) |
| OpenSSL, libffi, bzip2, xz (liblzma), SQLite, zlib, expat, mpdecimal, libuuid | Apache-2.0, MIT, bzip2 licence, 0BSD, public domain, zlib licence, MIT, BSD-2-Clause, BSD-3-Clause (Windows and macOS: inside the private Python; libuuid on macOS only) |

## Assets

The scenes, materials and images bundled in the tree that come from other projects (the Standard Shader Ball, CC BY 4.0, and a MaterialX example material, Apache-2.0) are listed with their sources in [assets/ATTRIBUTION.md](assets/ATTRIBUTION.md) and [resources/shaderball/ATTRIBUTION.md](resources/shaderball/ATTRIBUTION.md).

The project site (not part of the packages) uses four icons from [Tabler Icons](https://tabler.io/icons) (`brand-windows`, `brand-apple`, `brand-linux`, `chevron-down`), MIT, Copyright (c) 2020-2026 Pawel Kuna. The icons and the licence text are in `overrides/.icons/tabler/`.

## Tools used only to build

Not distributed: CMake, Visual Studio, Git, ISPC (to build Open Image Denoise), clang 12 (to build the MDL SDK's bitcode libraries), Python with the packages in `tools/deps.json` (the tests and usdview) and MkDocs with Material for MkDocs (the project site, `tools/site/requirements.txt`).
