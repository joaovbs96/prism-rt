PrismRT package (Linux x86_64)
===============================

PrismRT is a physically-based path tracer. This package contains everything
needed to view and render scenes with the PrismRT renderer. Nothing is
installed and no environment variables are needed.

Quick start
-----------
1. Extract the archive (spaces in the folder name are fine):
       tar -xzf prismrt-<version>-linux-x86_64.tar.gz
   (<version> is the release version.) This gives the folder
   prismrt-<version>.
2. Run ./usdview.sh in that folder. It opens the bundled Cornell box
   in usdview rendered by PrismRT. To open your own USD (.usd, .usda, .usdc,
   .usdz), glTF (.gltf, .glb) or OBJ scene:
       ./usdview.sh path/to/scene.usd
   Other usdview options can follow the scene (./usdview.sh --help).
3. The first render of a scene compiles its materials and (on the GPU) the
   ray-tracing kernel, which can take several seconds. Later runs reuse the
   cache.

Other launchers
---------------
  prism_render.sh    Command-line renderer (PrismRT). With no arguments it
                     renders the Cornell box to cornell_box.png in the current
                     folder. Otherwise it passes its arguments through, e.g.
                       ./prism_render.sh --scene my.usd --camera /Camera --spp 256 --output out.png
                     Run ./prism_render.sh --help for all options.
                     More sample scenes are in bin/assets/scenes.
  prism_viewer.sh    PrismRT Viewer (preview): a small window that shows USD, glTF and
                     OBJ scenes and MaterialX materials (.mtlx) rendered by
                     PrismRT. Open a file with its Open button, drag one onto the
                     window, name one after the launcher, or start one of the
                     sample scenes.
                     It writes its log files, viewer.log and host.log, to a
                     folder for each run in ~/.local/state/prismrt-viewer (or
                     $XDG_STATE_HOME/prismrt-viewer), and removes that folder when
                     it closes, unless there was an error.
  list_devices.sh    Lists the render devices PrismRT can use.
  prism_python.sh    The package's Python (3.12) with the prismrt module and
                     USD's pxr importable, e.g.
                       ./prism_python.sh -c "import prismrt; print(prismrt.__version__)"

Requirements
------------
  - Linux on x86_64 with glibc 2.28 or later and the libstdc++ of GCC 8 or
    later (RHEL/AlmaLinux/Rocky 8, Debian 10, Ubuntu 20.04 and newer).
    Tested systems:
    https://joaovbs96.github.io/prism-rt/get-started/install/#tested-systems
  - For usdview: an X11 or XWayland session and the graphics, windowing, font
    and D-Bus libraries Qt loads from the system (Qt's own libraries are in
    the package). A desktop installation usually has them all:
      libGL, libEGL (the graphics driver's OpenGL), libX11, libX11-xcb,
      libxcb with its cursor, icccm, image, keysyms, randr, render,
      render-util, shape, shm, sync, xfixes, xkb and glx libraries,
      libxkbcommon and libxkbcommon-x11, fontconfig, freetype, glib2 and
      libdbus-1.
    For example, on Debian and Ubuntu: libgl1 libegl1 libx11-xcb1
    libxcb-cursor0 libxcb-icccm4 libxcb-image0 libxcb-keysyms1 libxcb-randr0
    libxcb-render-util0 libxcb-shape0 libxcb-xfixes0 libxcb-xkb1
    libxkbcommon-x11-0 libfontconfig1 libdbus-1-3 libsm6 libxt6 libopengl0
    libglib2.0-0. On RHEL and its
    rebuilds: mesa-libGL mesa-libEGL libSM libXt libglvnd-opengl libX11-xcb
    xcb-util-wm xcb-util-image xcb-util-keysyms xcb-util-renderutil
    libxkbcommon-x11 fontconfig dbus-libs, and xcb-util-cursor (from EPEL on
    RHEL 8 and its rebuilds). A missing one stops usdview with "Could not load
    the Qt platform plugin "xcb""; ldd python/lib/python3.12/site-packages/
    PySide6/Qt/plugins/platforms/libqxcb.so names it. The command line and
    prism_python.sh need none of them.
  - Optional GPU rendering: a Vulkan 1.3 GPU with hardware ray tracing
    (VK_KHR_ray_query) and its driver, which provides the Vulkan loader
    (libvulkan.so.1; not bundled). Without them, PrismRT renders on the CPU.
  - PrismRT Viewer needs an X11 or Wayland session, a graphics driver with
    Vulkan (its window) and OpenGL 4.5 with EGL, also when PrismRT renders on
    the CPU, and libxkbcommon. Its Open button uses the desktop's file dialog
    (xdg-desktop-portal); without one, name the file after the launcher.
  - About 2 GB of free disk space once extracted.

Choosing the device
-------------------
The device is picked automatically (a Vulkan GPU if available, otherwise the
CPU). To force one, set PRISM_DEVICE before starting a launcher:
    PRISM_DEVICE=cpu ./usdview.sh
Valid values: auto, cpu, vulkan.

Colour
------
PrismRT renders in linear Rec.709 by default (prism_render.sh --working-space
acescg renders in ACEScg). usdview shows the image through OpenColorIO
(Display > Color Management > openColorIO) with the Un-tone-mapped view on the
sRGB display, and the PNG/JPEG images of prism_render.sh use the same view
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
Compiled shaders and materials are cached in the per-user cache folder:
$XDG_CACHE_HOME/PrismRT, or ~/.cache/PrismRT when XDG_CACHE_HOME is unset.
Set PRISM_CACHE_DIR to use another folder. The cache
can be deleted at any time.

Known limits
------------
  - The first render of a new scene can pause while shaders compile.
  - The launchers clear LD_LIBRARY_PATH, so the package's libraries are the
    ones loaded.
  - usdview's OCIO menu is empty (OpenColorIO's Python bindings are not
    included); PrismRT's colour management is unaffected.
  - On minimal installs without a graphics stack, usdview needs the system's
    OpenGL and X libraries (see Requirements); the command line and
    prism_python.sh are unaffected.
  - Please report issues on GitHub:
    https://github.com/joaovbs96/prism-rt/issues

Third-party software
--------------------
This package redistributes the following components under their own licenses.
Their license files are in the licenses folder; THIRD_PARTY_NOTICES.md there
lists them all.
  - OpenUSD (Pixar), Tomorrow Open Source Technology License 1.0 (Apache 2.0
    based), with its NOTICE
  - MaterialX (Academy Software Foundation), Apache 2.0
  - OpenSubdiv (Pixar), Modified Apache 2.0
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
    licenses/PrismRT-Viewer-third-party-notices.txt
  - Intel Embree, Apache 2.0
  - Intel Open Image Denoise (CPU device), Apache 2.0
  - Intel oneTBB, Apache 2.0
  - OpenVDB with NanoVDB (Academy Software Foundation), Apache 2.0, with Blosc
    and Imath's half (BSD 3-clause), LZ4 (BSD 2-clause) and FastLZ (MIT)
  - OpenImageIO, OpenColorIO, OpenEXR/Imath and the image libraries they read
    and libktx (BSD / Apache 2.0 / MIT / zlib-style, see
    licenses/image-libraries). libjpeg-turbo: this software is based in part
    on the work of the Independent JPEG Group.
  - tinygltf (MIT) with nlohmann/json (MIT), tinyobjloader (MIT), nanobind
    (BSD 3-clause)
  - Python, PSF License, and the software it incorporates (see
    licenses/Python-license-incorporated-software.rst)
  - PySide6 / Qt 6, LGPL v3. Qt is dynamically linked and its libraries are
    the wheels' unmodified, replaceable files in
    python/lib/python3.12/site-packages/PySide6; where to get their source:
    licenses/PySide6-Qt-NOTICE.txt. The third-party code in Qt and its
    licences: licenses/Qt-third-party-notices.txt (Qt's JPEG plug-in is
    based in part on the work of the Independent JPEG Group).
  - ICU (Unicode, Inc.), Unicode License Agreement for Data Files and
    Software (licenses/ICU-LICENSE.txt): the ICU libraries Qt loads, shipped
    beside Qt's
  - PyOpenGL (BSD, licenses/PyOpenGL-LICENSE.txt), NumPy (BSD, with the OpenBLAS, LAPACK and GCC runtime
    libraries its wheel bundles), OpenColorIO's Python bindings (BSD; when
    included)
  - libffi (MIT), bzip2 and xz (liblzma), which the Python's ctypes, bz2 and
    lzma modules load
  - DirectX Shader Compiler (Microsoft), University of Illinois/NCSA license,
    used at run time to compile the GPU kernel

Versions
--------
@PRISM_DEPENDENCY_VERSIONS@
