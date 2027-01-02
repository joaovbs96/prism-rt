# Dependency options

The options that PrismRT's scripts use to build each dependency, and which ones you must keep if you build your own. [Build PrismRT](building.md) has the steps.

- **Required** (R): without the option, the build fails, the result is wrong, or one process loads two copies of a library.
- **Optional** (O): a choice for size, speed or build time.

The sources are not patched. [`external/prism-rt-deps/pins.json`](https://github.com/joaovbs96/prism-rt-deps/blob/main/pins.json) lists the versions and checksums of the libraries, [`tools/deps.json`](../tools/deps.json) PrismRT's own pins; see [Updating the dependency bundle](dependency_bundle.md).

## All dependencies

| Choice | | Reason |
| --- | --- | --- |
| Shared libraries | R | OpenUSD, the MDL SDK and PrismRT must load one copy of each library |
| One oneTBB for all libraries | R | Two oneTBB libraries in one process do not work |
| Libraries of the system are ignored (`CMAKE_IGNORE_PREFIX_PATH`, or explicit package folders) | R | Otherwise a system library replaces the pinned one |
| macOS: arm64, deployment target 14.0 | R | Same target as PrismRT |
| macOS: install names with `@rpath`. Linux: run path `$ORIGIN` | R | The libraries can be moved |
| `CMAKE_POLICY_VERSION_MINIMUM=3.5`, for some projects | R | Current CMake rejects their minimum version |
| Release on Linux and macOS, RelWithDebInfo on Windows | O | Debug information on Windows |
| Tests, tools, examples, documentation and Python bindings off | O | Size and build time |
| `-ffile-prefix-map` or `/d1trimfile`, and `/PDBALTPATH` | O | No build paths in the binaries |

## Image libraries

| Library | Options | |
| --- | --- | --- |
| All | `CMAKE_FIND_PACKAGE_PREFER_CONFIG=ON`, except libpng, minizip-ng and, on Linux, OpenColorIO | R |
| zlib, libdeflate, Imath, expat, yaml-cpp, robin-map | Upstream defaults, with tests and tools off | O |
| zstd | Only the API is exported on Linux and macOS | R |
| OpenJPH | Programs, TIFF and tests off | O |
| OpenEXR | `OPENEXR_FORCE_INTERNAL_DEFLATE`, `_IMATH` and `_OPENJPH` off | R |
| libjpeg-turbo | TurboJPEG off. SIMD on if NASM is found, and always on arm64 | O |
| libpng | `CMAKE_FIND_PACKAGE_PREFER_CONFIG=OFF` | R |
| libwebp | Tools off | O |
| libtiff | JPEG, zlib, libdeflate and Pixar log on. JBIG, LERC, lzma, zstd and WebP off | O |
| libktx | Upload, tools and bindings off. `KTX_FEATURE_ETC_UNPACK=OFF`, because that code has no open-source licence | O for local builds, R for builds you redistribute |
| libktx's own zstd | Symbols hidden | R |
| fmt | Install on: OpenImageIO's headers need it | R |
| pystring | One source file, built as a static library | R |
| minizip-ng | Static, position independent, `MZ_ZLIB_FLAVOR=zlib` | R |
| minizip-ng | `MZ_COMPAT`, bzip2, lzma, zstd, AES and OpenSSL off | O |
| OpenColorIO | `OCIO_INSTALL_EXT_PACKAGES=NONE`, `pystring_ROOT`. On macOS, also `-lz` | R |
| OpenImageIO | `BUILD_MISSING_DEPS`, `BUILD_MISSING_FMT`, `BUILD_MISSING_ROBINMAP` and `OIIO_INTERNALIZE_FMT` off | R |
| OpenImageIO | `REQUIRED_DEPS=fmt;JPEG;PNG;Robinmap;TIFF;OpenEXR;OpenColorIO;WebP`. GIF, JPEG 2000, JPEG XL, RAW, HEIF, DICOM, OpenVDB, Ptex, FFmpeg, fonts, OpenCV, Qt and TBB off | O |

## OpenSubdiv

| Option | |
| --- | --- |
| `BUILD_SHARED_LIBS=ON` | R |
| `NO_TBB`, `NO_CUDA`, `NO_OPENCL`, `NO_DX`, `NO_CLEW`, `NO_PTEX`, `NO_GLFW`, `NO_TUTORIALS`, `NO_EXAMPLES`, `NO_REGRESSION`, `NO_TESTS`, `NO_DOC` | O |

## MaterialX

| Option | | Reason |
| --- | --- | --- |
| `MATERIALX_BUILD_SHARED_LIBS=ON` | R | PrismRT passes MaterialX documents between OpenUSD and its own loader |
| `MATERIALX_BUILD_GEN_MDL=ON` | R | Material compilation |
| The other generators and `MATERIALX_BUILD_RENDER` on | O | |
| `MATERIALX_BUILD_PYTHON=OFF`, viewer, graph editor and tests off | O | |

PrismRT also needs the installed `libraries` and `libraries/mdl` folders.

## OpenUSD

| Option | | Reason |
| --- | --- | --- |
| `PXR_ENABLE_PYTHON_SUPPORT=ON`, with PySide6 and PyOpenGL in that Python | R | usdview. The manylinux wheel build leaves it off |
| `PXR_ENABLE_MATERIALX_SUPPORT=ON`, `MaterialX_DIR` | R | Materials |
| `PXR_BUILD_OPENCOLORIO_PLUGIN=ON`, `OCIO_LOCATION` | R | Colour correction in usdview. Must be PrismRT's OpenColorIO |
| `PXR_FIND_TBB_IN_CONFIG=ON`, `TBB_DIR` | R | The install must not contain `include/tbb` |
| `OpenSubdiv_DIR`, `OPENSUBDIV_INCLUDE_DIR` | R | |
| `PXR_PYTHON_INSTALL_DIR=lib/python` | R | Layout that `prism_env` and the packages expect |
| `PXR_PY_UNDEFINED_DYNAMIC_LOOKUP=ON`, `PXR_PYTHON_SHEBANG` (macOS) | R | The modules load in any Python of that version |
| `PXR_BUILD_IMAGING`, `_USD_IMAGING`, `_USDVIEW`, `_GPU_SUPPORT`, `_USD_TOOLS` on | R | Hydra and usdview. The manylinux wheel build leaves usdview, GL and Python off |
| Tests, examples, tutorials and documentation off | O | |

The other plugins (OpenImageIO, Embree, Alembic, Draco, OSL, Ptex, OpenVDB) keep their default, off.

## oneTBB and Embree

Windows uses the binary releases of both.

| Library | Options | |
| --- | --- | --- |
| oneTBB | `TBB_TEST`, `TBB_EXAMPLES` and `TBB_STRICT` off | O |
| Embree | `EMBREE_TASKING_SYSTEM=TBB` with PrismRT's oneTBB, `EMBREE_INSTALL_DEPENDENCIES=OFF` | R |
| Embree | `EMBREE_ISPC_SUPPORT` and `EMBREE_TUTORIALS` off | O |

## Open Image Denoise

| Option | | Reason |
| --- | --- | --- |
| `TBB_ROOT`: PrismRT's oneTBB | R | Intel's release for Windows uses a newer one |
| `OIDN_INSTALL_DEPENDENCIES=OFF` | R | Otherwise it installs a second oneTBB |
| `OIDN_DEVICE_METAL=ON` (macOS) | R | Denoising on Metal. Needs Xcode |
| SYCL, CUDA and HIP devices off | O | |
| `OIDN_FILTER_RTLIGHTMAP=OFF`, `OIDN_APPS=OFF` | O | |

The build needs ISPC. The scripts download the version that `tools/deps.json` pins, on every platform.

## vk_oidn

`tools/ci/fetch_vk_oidn.ps1` downloads the prebuilt static library for Windows, and packs the albedo and normal networks of Open Image Denoise for it. Those networks must come from the same release as the CPU denoiser.

## OpenVDB

| Option | | Reason |
| --- | --- | --- |
| `OPENVDB_CORE_SHARED=ON`, `OPENVDB_CORE_STATIC=OFF` | R | One copy of each library |
| `TBB_ROOT`: PrismRT's oneTBB | R | |
| `USE_ZLIB` and `USE_ZSTD` on, with the zlib and Zstd of the image libraries | R | Compressed `.vdb` files |
| `OPENVDB_BUILD_NANOVDB=ON` | R | PrismRT uses the headers |
| `USE_EXR`, `NANOVDB_USE_CUDA`, `NANOVDB_BUILD_TOOLS`, the programs, AX and the Python module off | O | |

OpenVDB contains the parts of Blosc that it needs.

## MDL SDK

| Option | | Reason |
| --- | --- | --- |
| `MDL_ENABLE_GPU_BAKER=OFF` | R | [Loads without an NVIDIA driver](windows_vulkan.md#why-the-mdl-sdk-is-built-from-source) |
| `clang_PATH`: clang 12.0.x | R | Compiles the SDK's LLVM 12 bitcode |
| Boost headers of `tools/deps.json` | R | |
| `MDL_BUILD_OPENIMAGEIO_PLUGIN=ON`, with PrismRT's OpenImageIO | R | Textures |
| MaterialX, the Arnold plugin, examples, documentation, tests and Python bindings off | O | |

## Others

- **DXC** comes from the Vulkan SDK. The manylinux container builds it (`tools/build_dxc_linux.sh`), because the SDK's binary needs a newer glibc.
- **nanobind** installs with `pip install --no-deps --target <folder>`.
- **tinygltf** and **tinyobjloader** are git submodules in `external/`. PrismRT must use these copies (R).
