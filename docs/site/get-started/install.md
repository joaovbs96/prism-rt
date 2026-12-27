# Install

Download a package with usdview, PrismRT Viewer and the command line, or install the Python wheel.

| You want | Get |
| --- | --- |
| usdview, [PrismRT Viewer](../../viewer.md) (preview) and the command line | A package from [Releases](https://github.com/joaovbs96/prism-rt/releases) |
| `import prismrt` in your own Python, or the `prismrt` command | `pip install prismrt` |
| The C++ SDK | A package ([use it from a release package](../../sdk.md#use-it-from-a-release-package)) |
| Your own changes | [A build from source](../../building.md) |

The packages install nothing and need no environment variables. They contain the dependency versions listed in [Supported versions](../supported-versions.md). Each package is named `prismrt-<version>-<os>-<arch>`, and it extracts to the folder `prismrt-<version>`. `prismrt-<version>-SHA256SUMS.txt` on the release page lists the checksum of every file (`sha256sum -c` on Linux, `shasum -a 256 -c` on macOS).

## Download

The files of every version are on the [Releases page](https://github.com/joaovbs96/prism-rt/releases). A package is a download of about 250 to 400 MB.

<!-- downloads -->

## Requirements

| | Windows | Linux | macOS |
| --- | --- | --- | --- |
| System | Windows 11 (Windows 10 should work), x86_64 | x86_64, glibc 2.28 or later | macOS 14 or later, Apple silicon |
| Disk space | 1 GB | 1 GB | 1 GB |
| GPU (optional) | Vulkan 1.3 with `VK_KHR_ray_query` | Vulkan 1.3 with `VK_KHR_ray_query` | Apple silicon |

PrismRT uses the CPU if there is no suitable GPU. [Render devices](../../devices.md) has more about GPUs and drivers.

### Tested systems

| | Tested |
| --- | --- |
| Windows | Windows 11 |
| macOS | macOS 27 on an Apple M5 |
| Linux | KDE Plasma: PrismRT Viewer on X11 and Wayland, usdview on X11 or XWayland |
| Command line and wheels on Linux | Also glibc 2.28 |
| Wheels | Python 3.12 to 3.15 |
| Vulkan | NVIDIA RTX cards; a Radeon RX 9070 XT on Windows |

Other AMD GPUs, AMD on Linux and Intel GPUs are not tested yet. Results are welcome: the [self-test](../../self_test.md) writes a report.

## Windows

1. Download `prismrt-<version>-windows-x86_64.zip`.
2. Extract it to a short folder, such as the root of a drive. The folder name can have any characters from Windows 10 version 1903 on.
3. In the `prismrt-<version>` folder, run `prism_render.bat`. It writes `cornell_box.png`.

To look at your own scenes, run `usdview.bat` or `prism_viewer.bat` ([PrismRT Viewer](#prismrt-viewer)).

Windows can warn about the programs, because they are not signed. Select **More info**, then **Run anyway**. Windows 11's Smart App Control has no such button: where it is on, it blocks every program that is neither signed nor well known. Its setting is in the Windows Security app ([Microsoft's answers](https://support.microsoft.com/en-us/windows/security/threat-malware-protection/smart-app-control-frequently-asked-questions)).

### Keep the path short

Windows limits paths to 260 characters. Extract the package to a folder of at most 139 characters, or 160 if you use only the command line. If the path is too long, PrismRT stops and tells you.

To remove the limit, run this in PowerShell as an administrator and restart:

```powershell
Set-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Control\FileSystem LongPathsEnabled 1
```

Explorer cannot extract long paths even with this setting. Use `tar -xf` or 7-Zip.

## Linux

The package has usdview, [PrismRT Viewer](#prismrt-viewer), the command line, and a Python of its own with `prismrt` and `pxr`:

```sh
tar -xzf prismrt-<version>-linux-x86_64.tar.gz
cd prismrt-<version>
./prism_render.sh
```

The last command renders a sample scene to `cornell_box.png`.

For the command line without usdview, or `prismrt` in a Python that you have, install the [Python wheel](#python-wheel): it also installs the `prismrt` command.

The GPU device needs the Vulkan driver of your GPU.

### System libraries for usdview

usdview needs an X11 or XWayland session and the usual desktop libraries. In a Wayland session its launcher starts it on XWayland, unless `QT_QPA_PLATFORM` is set. If it stops with `Could not load the Qt platform plugin "xcb"`, install them.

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
./prism_render.sh
```

The `xattr` command is necessary because the programs are not notarized. The last command renders a sample scene to `cornell_box.png`.

To look at your own scenes, run `./usdview.sh` or `./prism_viewer.sh` ([PrismRT Viewer](#prismrt-viewer)). A double click on `PrismRT Viewer.command` in the Finder starts the viewer too; on a `.sh` file it opens an editor.

Metal works without more software: the package compiles its shaders with SPIRV-Cross. Apple's [Metal shader converter](https://developer.apple.com/metal/shader-converter/) is used only by PrismRT built from source with its headers. See [Metal shader paths](../../metal_shader_paths.md).

## Python wheel

```
pip install prismrt
```

The wheels need Python 3.12 or later, on Windows x86_64, Linux x86_64 (glibc 2.28 or later) or macOS 14 or later on Apple silicon. Continue with the [Python package](../../python.md).

Each release also has the four wheels of each platform in one zip, `prismrt-<version>-python-<os>-<arch>.zip`. To install them instead of the ones on PyPI, extract the zip and run `pip install prismrt --find-links prismrt-<version>`. pip still downloads NumPy unless it is installed.

## PrismRT Viewer

The packages have a small viewer for USD scenes and MaterialX materials, `prism_viewer`. It is a preview, and [its page](../../viewer.md) describes it. It needs, also to render on the CPU:

- Windows: a graphics driver with OpenGL 4.5.
- Linux: an X11 or Wayland session, `libxkbcommon`, and a graphics driver with Vulkan and with OpenGL 4.5 and EGL. The **Open** button needs a desktop portal (`xdg-desktop-portal`). Without one, name the file after the launcher.
- macOS: nothing more.

## Launchers

The launchers are in the package's folder. They end in `.bat` on Windows and in `.sh` on Linux and macOS, where they also start through a link, such as one in a folder on your `PATH`. On macOS, `PrismRT Viewer.command` starts `prism_viewer.sh` with a double click.

| Launcher | Use |
| --- | --- |
| `usdview` | Opens a scene in usdview with PrismRT, or the Cornell box without arguments. On Windows you can drop a USD file on it |
| `prism_viewer` | Opens a scene in [PrismRT Viewer](#prismrt-viewer) |
| `prism_render` | Runs the [command line](../cli.md) |
| `prism_python` (`python.sh` on macOS) | Runs Python with `prismrt` and `pxr` |
| `list_devices` | Lists the render devices |

### Variables

| Variable | Effect |
| --- | --- |
| `PRISM_DEVICE` | `auto`, `cpu`, `vulkan` or `metal`. PrismRT Viewer knows only `cpu` and chooses by itself otherwise |
| `PRISM_CACHE_DIR` | [Cache](../../caches.md) folder |
| `PRISM_USDVIEW_COLOR_CORRECTION`, `PRISM_USDVIEW_OCIO_DISPLAY`, `PRISM_USDVIEW_OCIO_VIEW`, `PRISM_USDVIEW_DEFAULT_DOME_LIGHT` | Colour and default light of usdview at start. See [usdview](../../hydra.md#launcher-variables) |
| `PRISM_HYDRA_SETTINGS` | `all` or `basic`: the settings the Hydra delegate lists to hosts. The usdview launchers set `basic`. See [usdview](../../hydra.md#launcher-variables) |
| `PRISM_METAL_IR_CONVERTER` | Path of Apple's `libmetalirconverter.dylib`, for source builds with the converter path |
| `OCIO` | OpenColorIO config, default `ocio://studio-config-latest` |

The other `PRISM_*` variables on these pages work through a launcher too, except the [few that name a part of the installation](../../environment.md#in-the-packages). The launchers clear those, and `PXR_*`, `PYTHON*` and `QT_*`, because a package uses its own parts. Only `QT_QPA_PLATFORM` is kept, by the Linux `usdview.sh`.

## Remove PrismRT

Delete the package's folder and the [cache folder](../../caches.md#location). If you used PrismRT Viewer, also delete its log folder: `%TEMP%\prismrt-viewer` on Windows, `~/.local/state/prismrt-viewer` on Linux and macOS (on Linux in `$XDG_STATE_HOME`, if it is set). For the wheel, use `pip uninstall prismrt`.

## Problems

See the [FAQ](../faq.md) and [known limitations](../roadmap.md).
