# PrismRT Viewer (preview)

A small window that shows a USD scene or a MaterialX material rendered by PrismRT. Use it to look at a file, move around it, try a few settings and save a picture.

It is a **preview**: controls and features can change in later releases.

It renders with PrismRT's Hydra delegate, in a separate process. If that process stops, the viewer stays open and says why.

## Get it

The viewer is in the PrismRT package of each system, with usdview and the command line. There is no installer: [download the package](site/get-started/install.md#download), extract it and start the viewer from its folder.

<!-- package downloads -->

## Start it

In the folder of the package, run `prism_viewer.bat` on Windows, or `./prism_viewer.sh` on Linux and macOS. You can pass a file, and on Windows also drop one on the launcher:

```sh
./prism_viewer.sh scenes/teapot.usda
```

On Windows, `bin\prismrt-viewer.exe` starts it without the launcher's short console window. It finds the package from its own folder.

On macOS, unlock a downloaded package once before the first start (`xattr -dr com.apple.quarantine prismrt-<version>`, see [Install](site/get-started/install.md#macos)). Then a double click on `PrismRT Viewer.command` in the Finder starts the viewer too, in a Terminal window. Keep that window open while you use the viewer.

[Install](site/get-started/install.md#prismrt-viewer) lists what the viewer needs on each system.

On Linux, nothing installs itself. For PrismRT Viewer in the application menu and its icon in the task bar, run this once in the folder of the package. It writes the package's desktop entry with the paths of that folder into your own applications folder:

```sh
mkdir -p ~/.local/share/applications
sed -e "s|^Exec=.*|Exec=\"$PWD/prism_viewer.sh\" %f|" -e "s|^Icon=.*|Icon=$PWD/share/icons/prismrt-viewer.png|" \
    share/applications/prismrt-viewer.desktop > ~/.local/share/applications/prismrt-viewer.desktop
```

Run it again after you move the package, and delete that file to remove the entry.

## Open files

Use **Open**, or drop a file on the window. The arrow beside **Open** has a menu:

- **Open file** (`Ctrl+O`, `Cmd+O` on macOS)
- **Reload file** (`Ctrl+R`, `Cmd+R` on macOS) reads the file from disk again, with its own settings and start camera.
- **Open sample scene** shows the sample scenes of the package. An empty window shows them too.

| File | What you see |
| --- | --- |
| `.usd`, `.usda`, `.usdc`, `.usdz` | The scene, with its cameras |
| `.mtlx` | The material on PrismRT's shader ball, with a **Material** list |
| `.mtl` | Converted to MaterialX by the PrismRT command line first |
| `.pbrt` | A pbrt-v4 scene, with the cameras of the file. Needs the usd-pbrt plugin, which the release packages include |
| `.xml` | A Mitsuba 3 scene, with the cameras of the file. Needs the usd-mitsuba plugin, which the release packages include. Any other `.xml` file gives an error |

[pbrt and Mitsuba scenes](scene_plugins.md) says what the two plugins convert. Render [glTF](gltf.md) and [OBJ](obj.md) files from the [command line](site/cli.md) or Python.

The viewer uses the `prism:*` settings that a USD file stores in its default `RenderSettings` prim (`renderSettingsPrimPath`), and its controls show them. A file's resolution is offered in the **Resolution** list; the viewer does not use its output names or `prism:device:*` settings. A command-line option takes precedence over the file. A display or view in the file (`prism:color:display`, `prism:color:view`) applies to the picture in the window and to saved images. Each file opens with its own display, view and exposure, or with PrismRT's defaults: a choice made for one file is not taken to the next. Without a view the window shows Un-tone-mapped with the built-in config, and the display's default view with a config of your own, as in PrismRT. When the OpenColorIO config does not have the view, the window says so and uses Un-tone-mapped.

The viewer never changes your files.

## Move around

| Input | Action |
| --- | --- |
| Left drag | Orbit |
| Middle drag | Pan |
| Right drag, mouse wheel | Zoom |
| Left click | Select the object under the pointer |
| `F` | Frame the scene with the free camera |
| `Home` | Return to the view the file opened with |
| `Esc` | Close a message or stop opening a file; else clear the selection and leave full screen |
| `F11` | Full screen on and off |
| `F1` | The **About** window |

`F` and `Home` do nothing while a window or menu is open over the scene.

The controls work from the keyboard too: `Tab` goes to the next one, `Return` or the space bar presses it, and the arrow keys move a slider.

The **Camera** list has the scene's cameras and a free camera. Dragging in a scene camera moves a copy of it, from its own pose. The reset button next to the list returns to the camera's own view.

## The picture's size

**Resolution**, in the Render settings menu, is the size that is rendered and that **Save image** writes. The picture is scaled to fit the window, never cropped or stretched; where its shape differs, dark borders fill the rest, in both themes. Clicks and drags on the borders do nothing.

- **Fill window**, the default, renders the window's size and shape. The camera's whole frame stays in view, and more of the scene shows at the sides or above and below.
- **Fit window** renders the shape of the camera's aperture as large as the window allows, so the borders show where its view ends. With the free camera it is the same as **Fill window**.
- **From file** is the `resolution` of the file's `RenderSettings`, where it has one.
- A usual size from 1280 x 720 to 3840 x 2160, or **Custom** with a typed width and height. A size has at most 7680 x 4320 pixels in total and 8192 a side: a typed value over it is reduced to what fits, and a larger resolution in a file is listed as not available.

A large size takes more memory and more time, and the preview while moving can be slower. When a size cannot be allocated, the viewer says so and stays at the last one. Each file opens with **Fill window**, or with the size of `--render-size`.

## The window

| Control | What it does |
| --- | --- |
| **Material** or **Camera** list | Chooses the material of a `.mtlx` file, or the camera |
| **AOV** list | Shows another output, such as normals or depth ([AOVs](#aovs)) |
| Sun button | The **Dome light** window: intensity, exposure, rotation, texture (`.exr`, `.hdr`, `.png`, `.jpg`, `.jpeg`, `.tif`, `.tiff`, `.tx`). If the scene has none, you can add one |
| **CPU** / **GPU** | Chooses the render device |
| **Save image** | Saves the picture as an 8-bit PNG at render resolution, without the selection outline. `color` keeps the alpha of a [transparent background](hydra_settings.md#transparent-background) |
| Sliders button | The **Render settings** menu |
| Terminal button, bottom right | The **Log** window, with **Copy all** |
| Info button | The **About** window: versions, links and licences |
| Full screen button, top right of the picture | Full screen |

The status bar shows the preparation stage while a file loads, then the samples and the rate, and the time when the render converges.

On Linux, `RUNE_LINUX_FRAME=1` or `0` before the launcher chooses between the viewer's own window frame, which is the default, and the desktop's title bar.

## AOVs

The **AOV** list offers every AOV that PrismRT gives to Hydra, grouped as colour, light, surface, depth and ids:

- `color` goes through the display transform and view.
- `denoised`, `diffuse`, `specular`, `emission` and `albedo` are encoded as sRGB and clipped at 1, without the view.
- `normal` and `Neye` show directions as colours.
- `Pworld` shows the position within the scene's bounds, and `Peye` within the range of the values in view, with one colour channel per axis. The background is black.
- `primvars:st` shows the texture coordinates as red and green.
- `depth` and `cameraDepth` are grey, near dark and far bright. The background is white.
- `primId`, `instanceId` and `elementId` show one colour for each id. `instanceId` is black where nothing is instanced.

## Devices

**GPU** uses Vulkan, or Metal on macOS, and falls back to the CPU when it cannot. The status bar then says why. **CPU** does not use the GPU at all. Changing the device restarts the render process. After the GPU is lost, press **GPU** to try again.

Start on the CPU with `--device cpu` or `PRISM_DEVICE=cpu`. Any other value of `PRISM_DEVICE` leaves the choice to the viewer. [Tested systems](site/get-started/install.md#tested-systems) lists the GPUs that were tried.

The first render of a scene on a GPU takes longer ([The first GPU image](gpu_startup.md)).

## Settings

The **Render settings** menu:

| Setting | Choices |
| --- | --- |
| Samples | 16, 64, 256, 1024, or the current value |
| Denoise | On or off |
| Resolution | Fill window, Fit window, From file, 1280 x 720 to 3840 x 2160, or Custom ([The picture's size](#the-pictures-size)) |
| View | The views of the display in force, from the OpenColorIO config |
| Exposure | -5 to 5 stops, or a typed number; a double click on the slider goes back to how the scene opened |
| Preview while moving | Approximate, Direct or Path traced ([preview settings](hydra_settings.md#preview-prismpreview)) |
| Preview minimum size | 0.1 to 1 of the window |
| Backdrop | On or off; style, shape and turn ([Studio backdrop](backdrop.md)) |
| Theme | Follow the system, dark or light |

**All settings**, at the bottom of the menu, lists every setting of the render delegate, in tabs, with a search box and a reset button for each. Changes apply to the running render without loading the file again. See [Render settings](hydra_settings.md).

**Reset changes** goes back to the settings and the resolution that the scene opened with. Without a scene, it goes back to PrismRT's defaults. It shows only after a change.

The viewer does not save settings: each start uses the defaults.

## Command-line options

| Option | Meaning |
| --- | --- |
| `<file>` or `--open <file>` | The file to open |
| `--device cpu` | Start on the CPU (else automatic) |
| `--spp <n>` | Samples at start |
| `--render-size WxH` | The picture's size at start, in place of the window's |
| `--theme dark\|light` | Theme |
| `--window WxH` | Window size |
| `--log-dir <folder>` | Where the log files go. Default: a folder for each run, removed at exit unless there was an error, in `%TEMP%\prismrt-viewer` on Windows and `~/.local/state/prismrt-viewer` elsewhere |
| `--help`, `--version` | |

`--help` also lists the options for development and tests.

## When something goes wrong

- **The render process stops three times in a row.** The window shows the last error lines and offers to try again. The full text is in the Log window and in `host.log`.
- **Nothing happens for two minutes.** The viewer reports it but waits: a large scene or a shader compile can take that long. **Restart** opens the file again.
- **The GPU is lost.** The render goes on on the CPU and the status bar says so.
- **The window is closed, but the program still runs.** It ends when PrismRT has stopped. While PrismRT loads a large scene or the graphics driver compiles shaders, that can take some minutes, about ten at most.

## About and licences

The info button or `F1` opens the **About** window. It shows the version of the viewer, the PrismRT build, the versions of OpenUSD, MaterialX and the other main libraries, the device in use and the system.

**Copy details** puts this information on the clipboard, with the compiler and the devices PrismRT was built for. Paste it into a problem report. It holds no file names or paths.

**Licences** shows the viewer's licence and every file in the package's `licenses` folder.

The source is in two repositories, both under the Apache 2.0 licence: [prism-rt-viewer](https://github.com/joaovbs96/prism-rt-viewer) has the window, and [hydra-viewport-ipc](https://github.com/joaovbs96/hydra-viewport-ipc) the process that renders. [PrismRT Viewer](deployment.md#prismrt-viewer) in the package guide says how to build them.

## Limits

- The viewer is a preview. The packages include it, the wheels do not.
- It renders one view of one file. It does not edit or save scenes.
- There is no timeline: you see the stage's start time.
- **Save image** offers only 8-bit PNG. For EXR, AOVs and animation, use the [command line](site/cli.md).
