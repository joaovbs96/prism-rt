# PrismRT Viewer (preview)

A small window that shows a USD scene or a MaterialX material rendered by PrismRT. Use it to look at a file, move around it, try a few settings and save a picture.

It is a **preview**: controls and features can change in later releases.

It renders with PrismRT's Hydra delegate, in a separate process. If that process stops, the viewer stays open and says why.

## Get it

PrismRT Viewer is a download of its own, with everything it needs: a setup program for Windows, a disk image for macOS and an archive for Linux.

<!-- viewer downloads -->

It renders on the GPU if it can, else on the CPU ([Requirements](site/get-started/install.md#requirements)). The first picture of a scene takes longer, because its materials and shaders are prepared.

### Windows

1. Double-click `prismrt-viewer-<version>-windows-x86_64-setup.exe` and follow its pages. It installs for your user account and needs no administrator.
2. Start **PrismRT Viewer** from the Start menu.

Windows can say that it protected your PC, because the setup program is not signed: select **More info**, then **Run anyway**. Windows 11's Smart App Control has no such button. Where it is on, it blocks the setup program and the viewer. Its setting is in the Windows Security app ([Microsoft's answers](https://support.microsoft.com/en-us/windows/security/threat-malware-protection/smart-app-control-frequently-asked-questions)).

The setup program asks two things:

- **Open with** adds the viewer to the programs that Windows offers for `.usda`, `.usdc`, `.usd`, `.usdz` and `.mtlx` files. A type that already opens with another program keeps it.
- A **desktop shortcut**, which is off at first.

The viewer needs Windows 11 (Windows 10 should work) on an Intel or AMD processor, and a graphics driver with OpenGL 4.5, also to render on the CPU.

**Without installing:** the zip has the same files. Right-click it and choose **Extract All**: the viewer cannot start from inside the zip. Open the new folder, then the folder `prismrt-viewer-<version>` in it, and double-click **PrismRT Viewer**. For the desktop, make a shortcut to the program and leave the program in its folder.

### Linux

```sh
tar -xzf prismrt-viewer-<version>-linux-x86_64.tar.gz
cd prismrt-viewer-<version>
./prism_viewer.sh
```

For PrismRT Viewer in your application menu, press **Add to the application menu** on the start page or in the About window (`F1`), or run `./add_to_menu.sh` once in this folder. It writes two files into your own `~/.local/share`, the menu entry and the types of USD and MaterialX files, and needs no administrator. After you move the folder, the same button repairs the entry.

A double click on a USD, MaterialX or `.mtl` file then opens the viewer, unless another program is set for these files. You can change it in your file manager.

The viewer needs x86_64 with glibc 2.28 or later, an X11 or Wayland session, `libxkbcommon`, and a graphics driver with Vulkan and with OpenGL 4.5 and EGL, also to render on the CPU. The **Open** button needs a desktop portal (`xdg-desktop-portal`), which most desktops have. Without one, name the file: `./prism_viewer.sh scene.usda`.

### macOS

1. Double-click `prismrt-viewer-<version>-macos-arm64.dmg`. A window opens.
2. Drag **PrismRT Viewer** onto **Applications** in this window.
3. Eject the disk image, and start **PrismRT Viewer** from Applications.

macOS will block the viewer the first time you open it, because it is not notarized. To allow it, close the message, but do not click **Move to Trash** in it. Then open **System Settings > Privacy & Security**, scroll down to **Security** and click **Open Anyway**. The button is there for about an hour ([Apple's instructions](https://support.apple.com/guide/mac-help/open-a-mac-app-from-an-unknown-developer-mh40616/mac)). macOS asks once more: click **Open** or **Open Anyway**, and enter your password if it asks for it. In a terminal, this line does the same for a viewer in Applications:

```sh
xattr -dr com.apple.quarantine "/Applications/PrismRT Viewer.app"
```

macOS can ask whether the viewer may read your Desktop, Documents or Downloads folder. A scene there needs it for its textures and other files.

The viewer needs macOS 14 or later on Apple silicon.

## Open files

Use **Open**, or drop a file on the window. On Windows, you can also right-click a file and choose **Open with**, or drop it on the program in its folder. On macOS, you can also use **Open With** in the Finder or drop a USD or MaterialX file on the app in the Dock, also while the viewer runs. On Windows and macOS, a program that already opens these files stays their default. On Linux, the viewer can become it when you [add it to the application menu](#linux). The arrow beside **Open** has a menu:

- **Open file** (`Ctrl+O`, `Cmd+O` on macOS)
- **Reload file** (`Ctrl+R`, `Cmd+R` on macOS) reads the file from disk again, with its own settings and start camera.
- **Open sample scene** shows the scenes and materials that come with the viewer. An empty window shows them too.

| File | What you see |
| --- | --- |
| `.usd`, `.usda`, `.usdc`, `.usdz` | The scene, with its cameras |
| `.mtlx` | The material on PrismRT's shader ball, with a **Material** list |
| `.mtl` | Converted to MaterialX by the PrismRT command line first |
| `.pbrt` | A pbrt-v4 scene, with the cameras of the file. Uses the usd-pbrt plugin, which comes with the viewer |
| `.xml` | A Mitsuba 3 scene, with the cameras of the file. Uses the usd-mitsuba plugin, which comes with the viewer. Any other `.xml` file gives an error |

[pbrt and Mitsuba scenes](scene_plugins.md) says what the two plugins convert. Render [glTF](gltf.md) and [OBJ](obj.md) files from the [command line](site/cli.md) or Python.

The viewer uses the `prism:*` settings that a USD file stores in its default `RenderSettings` prim (`renderSettingsPrimPath`), and its controls show them. A file's resolution is offered in the **Resolution** list; the viewer does not use its output names or `prism:device:*` settings. A command-line option takes precedence over the file. A display or view in the file (`prism:color:display`, `prism:color:view`) applies to the picture in the window and to saved images. Each file opens with its own display, view and exposure, or with PrismRT's defaults: a choice made for one file is not taken to the next. Without a view the window shows Un-tone-mapped with the built-in config, and the display's default view with a config of your own, as in PrismRT. When the OpenColorIO config does not have the view, the window says so and uses Un-tone-mapped.

The viewer never changes your files.

## Move around

| Input | Action |
| --- | --- |
| Left drag | Orbit |
| Middle drag, `Shift` + left drag | Pan |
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
| **Save image** | Saves the picture as PNG, JPEG or OpenEXR ([Save a picture](#save-a-picture)) |
| Sliders button | The **Render settings** menu |
| Terminal button, bottom right | The **Log** window, with **Copy all** |
| Info button | The **About** window: versions, links and licences |
| Full screen button, top right of the picture | Full screen |

The status bar shows the preparation stage while a file loads, then the samples and the rate, and the time when the render converges.

On Linux, `RUNE_LINUX_FRAME=1` or `0` before `./prism_viewer.sh` chooses between the viewer's own window frame, which is the default, and the desktop's title bar.

## Save a picture

**Save image** writes the AOV that is shown, at render resolution and without the selection outline. The ending of the file name chooses the type:

| Ending | What the file holds |
| --- | --- |
| `.png` | The picture as shown, 8 bits per channel. `color` keeps the alpha of a [transparent background](hydra_settings.md#transparent-background) |
| `.jpg`, `.jpeg` | The same, over black |
| `.exr` | The renderer's values as 32-bit floats: linear in the output colour space, with the exposure and without the view |

The status bar then shows `Saved to` with the name of the file.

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
| Preview while moving | Filtered or Path traced ([preview settings](hydra_settings.md#preview-prismpreview)) |
| Preview minimum size | 0.1 to 1 of the window |
| Backdrop | On or off; style, shape and turn ([Studio backdrop](backdrop.md)) |
| Theme | Follow the system, dark or light |

**All settings**, at the bottom of the menu, lists every setting of the render delegate, in tabs, with a search box and a reset button for each. Changes apply to the running render without loading the file again. See [Render settings](hydra_settings.md).

**Reset changes** goes back to the settings and the resolution that the scene opened with. Without a scene, it goes back to PrismRT's defaults. It shows only after a change.

The viewer does not save settings: each start uses the defaults.

## Command-line options

In a terminal, in the folder of the viewer. The Windows setup program installs to `%LOCALAPPDATA%\Programs\PrismRT Viewer`, unless you choose another folder. On macOS, the folder is Applications:

| System | Command |
| --- | --- |
| Windows (PowerShell) | `& ".\PrismRT Viewer.exe" scene.usda --device cpu` |
| Linux | `./prism_viewer.sh scene.usda --device cpu` |
| macOS | `"PrismRT Viewer.app/Contents/MacOS/prismrt-viewer" scene.usda --device cpu` |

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

- **"The viewer's other files are not here."** The program was started from inside the zip, or moved out of its folder. Extract the whole zip again, or run the setup program again.
- **Windows cannot extract the zip, or a scene does not open.** The path of the folder is too long. Use a folder whose path has fewer than 160 characters.
- **The render process stops three times in a row.** The window shows the last error lines and offers to try again. The full text is in the Log window and in `host.log`.
- **Nothing happens for two minutes.** The viewer reports it but waits: a large scene or a shader compile can take that long. **Restart** opens the file again.
- **The GPU is lost.** The render goes on on the CPU and the status bar says so.
- **The window is closed, but the program still runs.** It ends when PrismRT has stopped. While PrismRT loads a large scene or the graphics driver compiles shaders, that can take some minutes, about ten at most.

## Update or remove it

For a new version, download it. Windows and macOS can refuse the first start again.

- **Windows:** close the viewer and run the new setup program. It removes the installed version first and keeps your choices. If it stops before the end, run it again: the viewer can be missing until then. If you use the zip, delete the old folder.
- **macOS:** drag the new app onto Applications and choose **Replace**.
- **Linux:** extract the new archive, run `./add_to_menu.sh` in the new folder, and delete the old one.

To remove the viewer on Windows, open **Settings > Apps** and uninstall **PrismRT Viewer**. This removes only the files that were installed. If you use the zip, delete the folder. On macOS, move the app to the Trash. On Linux, press **Remove from the application menu** in the About window, or run `./add_to_menu.sh --remove` in the folder, then delete it. The [cache](caches.md#location) and the folder with the logs of failed runs stay on the disk: `%TEMP%\prismrt-viewer` on Windows, and `~/.local/state/prismrt-viewer` elsewhere (on Linux in `$XDG_STATE_HOME`, if it is set). You can delete both at any time.

## About and licences

The info button or `F1` opens the **About** window. It shows the version of the viewer, the PrismRT build, the versions of OpenUSD, MaterialX and the other main libraries, the device in use, how the frames reach the window and the system. The frames are shared on the graphics card where the renderer and the window use the same one. Otherwise they go through memory, which is slower but shows the same picture.

**Copy details** puts this information on the clipboard, with the compiler and the devices PrismRT was built for. Paste it into a problem report. It holds no file names or paths.

**Licences** shows the viewer's licence and those of everything that comes with it.

The source is in two repositories, both under the Apache 2.0 licence: [prism-rt-viewer](https://github.com/joaovbs96/prism-rt-viewer) has the window, and [hydra-viewport-ipc](https://github.com/joaovbs96/hydra-viewport-ipc) the process that renders. [PrismRT Viewer](deployment.md#prismrt-viewer) in the package guide says how to build them and make the packages.

## Limits

- It renders one view of one file. It does not edit or save scenes.
- There is no timeline: you see the stage's start time.
- **Save image** writes one AOV of one picture. For files with several AOVs and for animation, use the [command line](site/cli.md).
