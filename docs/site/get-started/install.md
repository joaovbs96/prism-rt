# Install

Download a package for usdview and the command line, or install the Python wheel.

| You want | Get |
| --- | --- |
| usdview and the command line | A package from [Releases](https://github.com/joaovbs96/prism-rt/releases) |
| `import prismrt` in your own Python | `pip install prismrt` |
| The C++ SDK, or your own changes | [A build from source](../../building.md) |

The packages install nothing and need no environment variables. They contain the dependency versions listed in [Supported versions](../supported-versions.md). Each package is named `prismrt-<version>-<os>-<arch>`, and it extracts to the folder `prismrt-<version>`. `prismrt-<version>-SHA256SUMS.txt` on the release page lists the checksum of every file (`sha256sum -c` on Linux, `shasum -a 256 -c` on macOS).

## Download

{{ downloads }}

## Requirements

| | Windows | Linux | macOS |
| --- | --- | --- | --- |
| System | Windows 10 or 11, x86_64 | x86_64, glibc 2.28 or later | macOS 14 or later, Apple silicon |
| Disk space | 3 GB | 2 GB (1 GB without usdview) | 2 GB |
| GPU (optional) | Vulkan 1.3 with `VK_KHR_ray_query` | Vulkan 1.3 with `VK_KHR_ray_query` | Apple silicon (tested on an M5) |

PrismRT uses the CPU if there is no suitable GPU. Vulkan has been tested only on NVIDIA GPUs. [Render devices](../../devices.md) has more about GPUs and drivers.

## Windows

1. Download `prismrt-<version>-windows-x86_64.zip`.
2. Extract it to a short folder, such as the root of a drive.
3. In the `prismrt-<version>` folder, run `prism_render.bat`. It writes `cornell_box.png`.

To look at your own scenes, run `usdview.bat`, or `prism_viewer.bat` for PrismRT Viewer, a small viewer for USD, glTF, OBJ and MaterialX files. PrismRT Viewer is a preview, and needs a graphics driver with OpenGL 4.5, also to render on the CPU.

Windows can warn about the programs, because they are not signed. Select **More info**, then **Run anyway**.

### Keep the path short

Windows limits paths to 260 characters. Extract the package to a folder of at most 139 characters, or 160 if you use only the command line. If the path is too long, PrismRT stops and tells you.

To remove the limit, run this in PowerShell as an administrator and restart:

```powershell
Set-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Control\FileSystem LongPathsEnabled 1
```

Explorer cannot extract long paths even with this setting. Use `tar -xf` or 7-Zip.

## Linux

| Package | Contents |
| --- | --- |
| `prismrt-<version>-linux-x86_64.tar.gz` | usdview, the command line, and a Python of its own with `prismrt` and `pxr` |
| `prismrt-<version>-linux-x86_64-cli.tar.gz` | The command line, and the `prismrt` Python module for a Python 3.12 or later that you have. No usdview and no Python of its own |

```sh
tar -xzf prismrt-<version>-linux-x86_64.tar.gz
cd prismrt-<version>
./prism_render.sh       # writes cornell_box.png
```

The command-line package installs nothing into your Python, and needs no `pip`. Its `prism_python.sh` runs a Python 3.12 or later of your system with NumPy (`python3`, or the one `PRISM_PYTHON` names) with `PYTHONPATH` set to the package's `prismrt` module:

```sh
tar -xzf prismrt-<version>-linux-x86_64-cli.tar.gz
cd prismrt-<version>
./prism_render.sh       # writes cornell_box.png
./prism_python.sh -c "import prismrt; print(prismrt.__version__)"
```

The GPU device needs the Vulkan driver of your GPU.

### System libraries for usdview

usdview needs an X11 or XWayland session and the usual desktop libraries. If it stops with `Could not load the Qt platform plugin "xcb"`, install them.

Debian and Ubuntu:

```sh
sudo apt install libgl1 libegl1 libx11-xcb1 libxcb-cursor0 libxcb-icccm4 libxcb-image0 \
    libxcb-keysyms1 libxcb-randr0 libxcb-render-util0 libxcb-shape0 libxcb-xfixes0 \
    libxcb-xkb1 libxkbcommon-x11-0 libfontconfig1 libdbus-1-3 libsm6 libxt6 libopengl0 libglib2.0-0
```

RHEL, AlmaLinux and Rocky Linux (`xcb-util-cursor` is in EPEL on version 8):

```sh
sudo dnf install mesa-libGL mesa-libEGL libSM libXt libglvnd-opengl libX11-xcb xcb-util-wm xcb-util-image \
    xcb-util-keysyms xcb-util-renderutil xcb-util-cursor libxkbcommon-x11 fontconfig dbus-libs
```

To find a missing library, run `ldd python/lib/python3.12/site-packages/PySide6/Qt/plugins/platforms/libqxcb.so`.

## macOS

```sh
tar -xzf prismrt-<version>-macos-arm64.tar.gz
xattr -dr com.apple.quarantine prismrt-<version>
cd prismrt-<version>
./prism_render.sh       # writes cornell_box.png
```

The `xattr` command is necessary because the programs are not notarized.

Metal works without more software: the package compiles its shaders with SPIRV-Cross. Apple's [Metal shader converter](https://developer.apple.com/metal/shader-converter/) is used only by PrismRT built from source with its headers. See [Metal shader paths](../../metal_shader_paths.md).

## Python wheel

```
pip install prismrt
```

The wheels need Python 3.12 or later, on Windows x86_64, Linux x86_64 (glibc 2.28 or later) or macOS 14 or later on Apple silicon. Continue with the [Python package](../../python.md).

Each release also has the four wheels of each platform in one zip, `prismrt-<version>-python-<os>-<arch>.zip`. To install them instead of the ones on PyPI, extract the zip and run `pip install prismrt --find-links prismrt-<version>`. pip still downloads NumPy unless it is installed.

## Launchers

The launchers are in the package's folder. They end in `.bat` on Windows and in `.sh` on Linux and macOS.

| Launcher | Use |
| --- | --- |
| `usdview` | Opens a scene in usdview with PrismRT, or the Cornell box without arguments. On Windows you can drop a USD file on it |
| `prism_render` | Runs the [command line](../cli.md) |
| `prism_python` (`python.sh` on macOS) | Runs Python with `prismrt`, and `pxr` in the packages with usdview |
| `list_devices` | Lists the render devices |

### Variables

| Variable | Effect |
| --- | --- |
| `PRISM_DEVICE` | `auto`, `cpu`, `vulkan` or `metal` |
| `PRISM_CACHE_DIR` | [Cache](../../caches.md) folder |
| `PRISM_USDVIEW_COLOR_CORRECTION`, `PRISM_USDVIEW_OCIO_DISPLAY`, `PRISM_USDVIEW_OCIO_VIEW`, `PRISM_USDVIEW_DEFAULT_DOME_LIGHT` | Colour and default light of usdview at start. See [usdview](../../hydra.md#launcher-variables) |
| `PRISM_HYDRA_SETTINGS` | `all` or `basic`: the settings the Hydra delegate lists to hosts. The usdview launchers set `basic`. See [usdview](../../hydra.md#launcher-variables) |
| `PRISM_PYTHON` | The Python that `prism_python.sh` of the Linux command-line package runs |
| `PRISM_METAL_IR_CONVERTER` | Path of Apple's `libmetalirconverter.dylib`, for source builds with the converter path |
| `OCIO` | OpenColorIO config, default `ocio://studio-config-latest` |

The launchers keep the variables in this table. They clear all other `PRISM_*` variables, and `PXR_*`, `PYTHON*` and `QT_*`, so the other `PRISM_*` variables on these pages have no effect through a launcher. Use the matching [command-line option](../cli.md) instead, or, in `prism_python`, set the variable in `os.environ` before you create the `Renderer`.

## Remove PrismRT

Delete the package's folder and the [cache folder](../../caches.md#location). If you used PrismRT Viewer, also delete its log folder, `%TEMP%\prismrt-viewer`. For the wheel, use `pip uninstall prismrt`.

## Problems

See the [FAQ](../faq.md) and [known limitations](../roadmap.md).
