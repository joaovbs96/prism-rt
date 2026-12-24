PrismRT package (Windows x86_64)
================================

PrismRT is a physically-based path tracer. This package contains everything
needed to view and render scenes with the PrismRT renderer. Nothing is
installed and no environment variables are needed.

Quick start
-----------
1. Extract the whole zip to a short folder, such as the root of a drive: the
   zip holds this folder, prismrt-<version>, so that gives C:\prismrt-<version>
   (spaces are fine; very long paths are not, see Known limits).
2. Double-click usdview.bat. It opens the bundled Cornell box in usdview
   rendered by PrismRT. To open your own scene, drag a USD (.usd, .usda, .usdc,
   .usdz), glTF (.gltf, .glb) or OBJ file onto usdview.bat, or run:
     usdview.bat path\to\scene.usd
   Other usdview options can follow the scene (usdview.bat --help).
3. The first render of a scene compiles its materials and (on the GPU) the
   ray-tracing kernel, which can take several seconds. Later runs reuse the
   cache.

Other launchers
---------------
  prism_render.bat   Command-line renderer (PrismRT.exe). With no arguments it
                     renders the Cornell box to cornell_box.png in the current
                     folder. Otherwise it passes its arguments through, e.g.
                       prism_render.bat --scene my.usd --camera /Camera --spp 256 --output out.png
                     Run prism_render.bat --help for all options.
                     More sample scenes are in bin\assets\scenes.
  prism_python.bat   The package's Python with PrismRT's Python module (import
                     prismrt) and OpenUSD's (import pxr); arguments go to Python, e.g.
                       prism_python.bat -c "import prismrt; print(prismrt.__version__)"
  prism_viewer.bat   PrismRT Viewer (preview): a small window that shows USD, glTF and
                     OBJ scenes and MaterialX materials (.mtlx) rendered by
                     PrismRT. Open a file with its Open button, drag one onto the
                     window or this launcher, or start one of the sample scenes.
                     Drag a file with & in its path onto the window: Windows
                     cuts such a path when it starts a .bat file.
                     bin\prismrt-viewer.exe can also be started directly.
                     It writes its log files, viewer.log and host.log, to a
                     folder for each run in %TEMP%\prismrt-viewer, and removes
                     that folder when it closes, unless there was an error.
  list_devices.bat   Lists the render devices PrismRT can use.

Requirements
------------
  - Windows 11, 64-bit. Windows 10 should work. Tested systems:
    https://joaovbs96.github.io/prism-rt/get-started/install/#tested-systems
  - Optional GPU rendering: a Vulkan 1.3 GPU with hardware ray tracing
    (VK_KHR_ray_query), such as NVIDIA RTX, AMD Radeon RX 6000 or newer or
    Intel Arc, with an up-to-date driver. Tested with NVIDIA RTX cards; AMD
    and Intel GPUs are not tested yet. Without a suitable GPU, PrismRT
    renders on the CPU.
  - PrismRT Viewer needs a graphics driver with OpenGL 4.5, also when PrismRT
    renders on the CPU.
  - The Microsoft Visual C++ runtime DLLs are bundled.
  - About 3 GB of free disk space once extracted.

Choosing the device
-------------------
The device is picked automatically (Vulkan GPU if available, otherwise CPU).
To force one, set PRISM_DEVICE before starting a launcher:
    set PRISM_DEVICE=cpu
    usdview.bat
Valid values: auto, cpu, vulkan. (PRISM_DEVICE sets PrismRT's PRISM_DEVICE
for the launchers; prism_render.bat also takes --device.)

Colour
------
PrismRT renders in linear Rec.709 by default (prism_render.bat --working-space
acescg renders in ACEScg). usdview shows the image through OpenColorIO
(Display > Color Management > openColorIO) with the Un-tone-mapped view on the
sRGB display, and the PNG/JPEG images of prism_render.bat use the same view
(with the built-in config; --view "ACES 2.0 - SDR 100 nits (Rec.709)" selects ACES
2.0 SDR). usdview shows ACES 2.0 views wrongly: OpenUSD 26.11.1's colour
correction cannot apply them. The
OpenColorIO config is the one the OCIO environment variable names,
ocio://studio-config-latest when it is unset (with your own config, usdview
starts on that config's default view, or on another one if OpenUSD cannot
display it). Set
PRISM_USDVIEW_COLOR_CORRECTION=sRGB (or disabled, or saved: usdview's last
mode) to start usdview in another mode, and PRISM_USDVIEW_OCIO_VIEW (and
PRISM_USDVIEW_OCIO_DISPLAY) for another view; PRISM_USDVIEW_OCIO_VIEW=default
keeps the config's default view.
usdview also starts with "Enable Default Dome Light" on, so a scene without lights
is not black (it adds to the scene's own lights, as with every renderer). Set
PRISM_USDVIEW_DEFAULT_DOME_LIGHT=off to start with it off, or saved to keep
usdview's last setting.
usdview's Hydra Settings > More... dialog has no scroll bar, so the launcher
sets PRISM_HYDRA_SETTINGS=basic: the dialog lists PrismRT's everyday settings,
and Prism > Render Settings... lists all of them. Set PRISM_HYDRA_SETTINGS=all
before the launcher to list every setting in the dialog.

Cache
-----
Compiled shaders and materials are cached in %LOCALAPPDATA%\PrismRT\cache.
Set PRISM_CACHE_DIR to use another folder. The cache
can be deleted at any time.

Known limits
------------
  - Scenes with very large material sets produce a GPU kernel too big for the
    shader compiler; PrismRT then renders them on the CPU, which is slower.
    Scenes with more images than the Vulkan device can bind (very large
    production scenes) should be rendered with PRISM_DEVICE=cpu.
  - The first render of a new scene can pause while shaders compile.
  - Paths: the package must be extracted to a folder of at most about 139
    characters for usdview (160 for the command line); a deeply nested
    folder makes materials fail to load.
  - Windows may warn about the unsigned programs and .bat files the first
    time they run (SmartScreen); choose More info > Run anyway.
  - Please report issues on GitHub:
    https://github.com/joaovbs96/prism-rt/issues

Third-party software
--------------------
This package redistributes the following components under their own licenses.
Their license files are in the licenses folder, with THIRD_PARTY_NOTICES.md,
which lists every component.
  - OpenUSD (Pixar), Tomorrow Open Source Technology License 1.0 (Apache 2.0
    based), with its NOTICE
  - MaterialX (Academy Software Foundation), Apache 2.0
  - OpenSubdiv (Pixar), Modified Apache 2.0 (linked statically)
  - NVIDIA MDL SDK, BSD 3-clause, with the Boost headers (Boost Software
    License 1.0) and the third-party notices in MDL-SDK-LICENSE_THIRDPARTY.md
  - The pbrt-v4 and Mitsuba 3 scene plugins (usd-pbrt, usd-mitsuba),
    Apache 2.0, with pugixml, tinyobjloader and miniz (MIT), fast_float
    (MIT, Apache 2.0 or Boost), stb_image and stb_image_write (MIT or
    public domain), tinyply (public domain) and tinyexr with OpenEXR code
    (BSD 3-clause)
  - The glTF and OBJ plugins (usdGltf, usdObj), a fork of Adobe's
    USD-Fileformat-plugins, Apache 2.0, with tinygltf, nlohmann/json and fmt
    (MIT), fast_float (MIT or Apache 2.0) and stb_image and stb_image_write
    (MIT or public domain)
  - PrismRT Viewer and its Hydra host, Apache 2.0, with the Rune UI framework,
    Rust crates and the Rust standard library (MIT, Apache 2.0, BSD, Zlib and
    similar), the Inter and IBM Plex Mono fonts (SIL Open Font License 1.1) and
    icons from Tabler Icons (MIT); see
    licenses\PrismRT-Viewer-third-party-notices.txt
  - Intel Embree, Apache 2.0
  - Intel Open Image Denoise (CPU device), Apache 2.0
  - NVIDIA vk_oidn (Open Image Denoise's network as Vulkan compute, the GPU
    denoiser; linked statically), Apache 2.0, with the Open Image Denoise
    weights (Intel, Apache 2.0)
  - Intel oneTBB, Apache 2.0
  - OpenVDB with NanoVDB (Academy Software Foundation), Apache 2.0, with Blosc
    and Imath's half (BSD 3-clause), LZ4 (BSD 2-clause) and FastLZ (MIT)
  - OpenImageIO, OpenColorIO, OpenEXR/Imath and the image libraries they read
    (BSD / Apache 2.0 / MIT / zlib-style, see licenses\image-libraries).
    libjpeg-turbo: this software is based in part on the work of the
    Independent JPEG Group.
  - Python, PSF License, with OpenSSL (Apache 2.0), libffi (MIT) and the other
    libraries inside it (see the licenses\Python-* files)
  - PySide6 / Qt 6, LGPL v3. Qt is dynamically linked and its libraries are
    the wheels' unmodified, replaceable files in
    python\Lib\site-packages\PySide6; where to get their source:
    licenses\PySide6-Qt-NOTICE.txt. The third-party code in Qt and its
    licences: licenses\Qt-third-party-notices.txt (Qt's JPEG plug-in is
    based in part on the work of the Independent JPEG Group).
  - PyOpenGL (BSD, licenses\PyOpenGL-LICENSE.txt), NumPy (BSD)
  - nanobind (BSD-3-Clause), compiled into PrismRT's Python module
  - tinygltf (with nlohmann/json and stb_image) and tinyobjloader, MIT
    (compiled into prism.dll)
  - DirectX Shader Compiler (Microsoft), University of Illinois/NCSA license,
    used at run time to compile the GPU kernel
  - Khronos Vulkan loader (vulkan-1.dll, LunarG Vulkan SDK), Apache 2.0
  - Microsoft Visual C++ runtime, redistributable under the Visual Studio
    license terms

Versions
--------
@PRISM_DEPENDENCY_VERSIONS@
