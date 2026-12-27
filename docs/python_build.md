# Building the Python package

How to build the `prismrt` module with PrismRT, use it from the build tree and make its wheels. To use the package, see [Python package](python.md).

## Build

Requirements, besides those of [Build PrismRT](building.md):

- CPython 3.12 or newer with its development files, including the stable ABI library (CMake's `Development.SABIModule`), and NumPy.
- nanobind 3.1.0, installed in its own folder. On Windows:

```powershell
py -3.12 -m pip install --no-deps --target <deps>\nanobind-3.1.0 nanobind==3.1.0
```

On macOS and Linux:

```sh
python3.12 -m pip install --no-deps --target <deps>/nanobind-3.1.0 nanobind==3.1.0
```

Pass `-Dnanobind_DIR=<deps>/nanobind-3.1.0/nanobind/cmake`, or set `PRISM_NANOBIND_ROOT`, which `cmake/PrismLocalDependencies.cmake` reads. Otherwise CMake asks `python -m nanobind --cmake_dir`.

`PRISM_BUILD_PYTHON` is on by default when CMake finds nanobind and a suitable Python. The build writes the package to `<build>/python/prismrt/`:

| File | Contents |
| --- | --- |
| `_prism` (`.pyd`, `.abi3.so`) | The core, the glTF and OBJ loaders and image writing |
| `_prism_usd` | `prismrt.usd` |
| `*.py`, `*.pyi`, `py.typed` | The package and its type stubs |
| `_build_config.py` | The library directories and defaults of this build |

The modules use the stable ABI, so one build works in every CPython from 3.12 on.

## Use from the build tree

Windows:

```powershell
. .\prism_env.ps1
$env:PYTHONPATH = "$PWD\build\python;$env:PYTHONPATH"
python -c "import prismrt; print(prismrt.__version__)"
```

macOS and Linux (`build-mac` or `build-linux`):

```sh
. ./prism_env.sh
export PYTHONPATH="$PWD/build-mac/python:$PYTHONPATH"
python3 -c "import prismrt; print(prismrt.__version__)"
```

The environment script puts `pxr` on `PYTHONPATH` and sets the `OCIO` and `PRISM_*` variables. On Windows, `prismrt` finds its DLLs through `_build_config.py`. `PRISM_DLL_PATH` adds directories.

## Wheel

Configure the build with `-DPRISM_EMBED_BUILD_PATHS=OFF`, which keeps local paths out of the binaries. `tools/build_wheel.py` refuses other builds; `--allow-build-paths` accepts them for local tests.

Run the script with the build's Python:

```
python tools/build_wheel.py --build-dir <build> [--config RelWithDebInfo] [--out <dir>] [--no-usd] [--split]
```

| Option | Meaning |
| --- | --- |
| `--out` | The output folder; default `<build>/python_wheel/dist/` |
| `--no-usd` | Leave out USD and `prismrt.usd` |
| `--split` | Write four wheels instead of one |

The wheel holds every library it needs, the MaterialX libraries, the OpenUSD libraries that `prismrt.usd` needs (without the `pxr` Python modules) with USD's default dome texture, and the licences. It needs no build tree, `PATH` entry or `PRISM_*` variable. A USD build without GPU imaging has no default dome texture: the script then downloads it from OpenUSD's repository and checks its checksum. `--build-dir <dir> --fetch-default-dome` does only this download, before the build, so the wheel needs no network later. The script fails when a library cannot be found. Running the script twice on the same build gives byte-identical wheels.

The version comes from `project(... VERSION)` and `PRISM_VERSION_SUFFIX` in `CMakeLists.txt`.

### Split wheels

The single wheel is larger than PyPI's 100 MiB file limit. `--split`, or the CMake target `prismrt_wheel` with `-DPRISM_PYTHON_WHEEL_SPLIT=ON`, writes the same files as four wheels under the limit:

| Wheel | Contents |
| --- | --- |
| `prismrt` | The package, the extension modules, `prism`, `prism_usd`, the material preview scene and, from a build with `-DPRISM_SHADER_PACK=ON`, the compiled Vulkan shaders |
| `prismrt-core` | The other libraries, DXC, OpenUSD and the MaterialX libraries |
| `prismrt-mdl` | The MDL SDK |
| `prismrt-denoiser` | Open Image Denoise and the Vulkan denoiser's weights |

The wheels' project description (the page on PyPI) is `python/README.pypi.md` for `prismrt`, with the header image linked at the tag of the version, and a short note for each companion; `build_wheel.py` sets the project URLs.

`prismrt` requires the other three at its own version. Install from a folder with:

```
pip install prismrt-<version>-<tag>.whl --find-links <dist>
```

If a companion is missing or has another version, `import prismrt` raises `ImportError` with the `pip install` command that fixes it.

### Linux

The script also needs `readelf` and `strip` (binutils) and `patchelf` (`pip install patchelf`).

- The wheel is tagged `linux_x86_64`. It installs on systems with a glibc and libstdc++ at least as new as the build machine's. For wheels that run on older systems, use [manylinux](#manylinux).
- This wheel needs a Python with a shared `libpython`, as distribution Pythons have. The manylinux wheels do not need one.
- It does not contain the Vulkan loader. Without `libvulkan.so.1`, renders use the CPU.

### manylinux

`tools/build_wheels_manylinux.sh` builds the split wheels for `manylinux_2_28_x86_64` (glibc 2.28 or newer) in a container:

```
tools/build_wheels_manylinux.sh [--engine podman|docker] [--jobs N] [--logs DIR] [--package] \
    --pbrt-source <usd-pbrt> --mitsuba-source <usd-mitsuba> --core-source <usd-scene-import-core> <out dir>
```

The three sources are checkouts of the [scene plugin](scene_plugins.md) repositories.

- It needs podman or docker, network access and about 10 GB of disk.
- It builds the committed `HEAD`. Uncommitted changes are left out with a warning.
- The scene plugin checkouts must be clean and at the commits that `scene_plugins` in `tools/deps.json` pins.
- The wheels go to `<out dir>/wheelhouse/` after the tests pass.
- Each stage is a cached image layer. Run the script again to resume after a failure. Logs are in `<logs>/<stage>.log`.
- `--bundle` takes the dependencies from the [dependency bundle](dependency_bundle.md) that `tools/deps.lock.json` names. The stage `deps-bundle` then replaces `image` to `dxc` and `openvdb`. `--bundle-assets <dir>` takes an unreleased one from its archives.
- `podman rmi` (or `docker rmi`) on the `prismrt-manylinux:<stage>` images frees the space.

The stages of `tools/ci/manylinux/Containerfile`, in order:

| Stage | Does | Script |
| --- | --- | --- |
| `image` | Builds the image libraries: OpenImageIO, OpenColorIO, libktx and their dependencies | `tools/build_image_deps_linux.sh` |
| `cpu` | Builds oneTBB, Embree and OIDN | `tools/build_tbb_embree_oidn_linux.sh` |
| `osd-materialx` | Builds OpenSubdiv and MaterialX | `tools/build_osd_materialx_linux.sh --no-render` |
| `usd` | Builds OpenUSD without GL, usdview or Python bindings | `tools/build_usd_linux.sh --no-gpu --no-python` |
| `mdl` | Builds the MDL SDK | `tools/fetch_clang_linux.sh`, `tools/build_mdl_sdk.sh` |
| `dxc` | Builds DXC; the Vulkan SDK's needs a newer glibc | `tools/build_dxc_linux.sh` |
| `python` | Installs nanobind, NumPy and the Vulkan and OpenGL headers | |
| `openvdb` | Builds OpenVDB, from the `cpu` stage: a new OpenVDB rebuilds no other dependency | `tools/build_openvdb.sh` |
| `plugins` | Builds the pbrt-v4 and Mitsuba 3 scene plugins | `tools/build_scene_plugins.py` |
| `prism` | Builds PrismRT and the wheels | |
| `wheels` | Checks the wheels with `auditwheel` and `abi3audit` | `tools/ci/manylinux/repair_wheels.py` |
| `test` | Installs the wheels in a clean image and tests them with every CPython from 3.12 on | `tools/ci/manylinux/test_wheels.sh` |

With `--package`, the stages after `plugins` (with `--bundle`, after `python`) build and test the [package with usdview](deployment.md#manylinux-container) instead. The package can have [PrismRT Viewer](deployment.md#manylinux-container), with two more options.

Only x86_64 is supported.

### macOS

The wheel is tagged with the build's `CMAKE_OSX_DEPLOYMENT_TARGET` (14.0 by default). Its libraries use relative paths and are signed ad hoc.

Apple's Metal shader converter is not in the wheel. The released wheels are built without the converter's headers and render on Metal with SPIRV-Cross. A wheel built with the headers can also use the converter when each machine installs [Apple's package](https://developer.apple.com/metal/shader-converter/), as described in [Metal shader paths](metal_shader_paths.md).

## Tests

The tests are in `tests/python`. They need pytest 9.1.1 and NumPy in the build's Python.

```
ctest --test-dir <build> -C RelWithDebInfo -L python -LE gpu --output-on-failure
```

| Test | Checks |
| --- | --- |
| `prism_python_api` | The API: arrays, parameters, dictionaries, exceptions, logging |
| `prism_python_camera_errors` | Far clip repair and the strict default |
| `prism_python_render`, `prism_python_render_vulkan` | Python images against the command line's |
| `prism_python_progress` | Callbacks, cancellation, progressive sessions |
| `prism_python_exit` | Exit with running sessions |
| `prism_python_usd` | USD files and stages; skipped without `pxr` |
| `prism_python_non_ascii_folder` | Scenes, images and caches in a folder with characters outside ASCII |
| `prism_python_preview` | The material preview against `PrismRT --material` |
| `prism_python_wheel_install`, `prism_python_wheel_install_split` | The wheels, installed in a clean environment |

To test wheels that are already built:

```
python tests/python/wheel_install_test.py --wheel-dir <out dir>/wheelhouse
```

Add `--build-dir <build>` and `--compare <prism_compare_images>` to compare their images with the build's.
