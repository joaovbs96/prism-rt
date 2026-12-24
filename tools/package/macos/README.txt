PrismRT package (macOS, Apple silicon)
=====================================

PrismRT is a physically-based path tracer. This package contains everything
needed to view and render scenes with the PrismRT renderer. Nothing is
installed and no environment variables are needed.

Quick start
-----------
1. Extract the archive (spaces in the folder name are fine):
       tar -xzf prismrt-<version>-macos-arm64.tar.gz
   (<version> is the release version.) This gives the folder
   prismrt-<version>.
   A browser download is quarantined by macOS, and the package's programs are
   not notarized: clear the flag once before the first run:
       xattr -dr com.apple.quarantine prismrt-<version>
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
                     folder for each run in ~/.local/state/prismrt-viewer, and
                     removes that folder when it closes, unless there was an error.
  list_devices.sh    Lists the render devices PrismRT can use.
  python.sh          The package's Python 3.12 with the prismrt module (the
                     Python API, docs/python.md) and USD's pxr importable:
                       ./python.sh -c "import prismrt"
                       ./python.sh my_script.py

Requirements
------------
  - macOS 14 or newer on Apple silicon. Tested systems:
    https://joaovbs96.github.io/prism-rt/get-started/install/#tested-systems
  - GPU rendering (Metal) needs nothing else: PrismRT translates its Metal
    shaders with SPIRV-Cross, which is part of the package. Apple's Metal
    shader converter is neither part of this package nor used by it; only
    PrismRT built from source with it can use it (docs/metal_shader_paths.md).
  - PrismRT Viewer needs nothing else.
  - About 2 GB of free disk space once extracted.

Choosing the device
-------------------
The device is picked automatically (the Metal GPU if available, otherwise the
CPU). To force one, set PRISM_DEVICE before starting a launcher:
    PRISM_DEVICE=cpu ./usdview.sh
Valid values: auto, cpu, metal.

Colour
------
PrismRT renders in linear Rec.709 by default (prism_render.sh --working-space
acescg renders in ACEScg). usdview shows the image through OpenColorIO
(Display > Color Management > openColorIO) with the Un-tone-mapped view on the
sRGB display, and the PNG/JPEG images of prism_render.sh use the same view
(with the built-in config; --view "ACES 2.0 - SDR 100 nits (Rec.709)" selects ACES
2.0 SDR, which looks darker and less saturated in usdview). The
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
Compiled shaders and materials are cached in the per-user cache folder,
~/Library/Caches/PrismRT. Set PRISM_CACHE_DIR to use
another folder. The cache can be deleted at any time.

Known limits
------------
  - The first render of a new scene can pause while shaders compile.
  - The programs are signed ad hoc, not notarized (see Quick start).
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
  - Intel Open Image Denoise (CPU and Metal devices), Apache 2.0
  - Intel oneTBB, Apache 2.0
  - OpenVDB with NanoVDB (Academy Software Foundation), Apache 2.0, with Blosc
    and Imath's half (BSD 3-clause), LZ4 (BSD 2-clause) and FastLZ (MIT)
  - OpenImageIO, OpenColorIO, OpenEXR/Imath and the image libraries they read
    (BSD / Apache 2.0 / MIT / zlib-style, see licenses/image-libraries).
    libjpeg-turbo: this software is based in part on the work of the
    Independent JPEG Group.
  - Python, PSF License, with OpenSSL (Apache 2.0), libffi (MIT) and the other
    libraries inside it (see the licenses/Python-* files)
  - PySide6 / Qt 6, LGPL v3. Qt is dynamically linked and its libraries are
    the wheels' replaceable files (thinned to arm64, stripped and signed ad
    hoc) in python/lib/python3.12/site-packages/PySide6; where to get their
    source: licenses/PySide6-Qt-NOTICE.txt. The third-party code in Qt and
    its licences: licenses/Qt-third-party-notices.txt (Qt's JPEG plug-in is
    based in part on the work of the Independent JPEG Group).
  - PyOpenGL (BSD, licenses/PyOpenGL-LICENSE.txt), NumPy (BSD),
    OpenColorIO's Python bindings (BSD)
  - tinygltf (with nlohmann/json and stb_image) and tinyobjloader, MIT
    (compiled into libprism.dylib)
  - nanobind, BSD 3-clause (compiled into the prismrt module)
  - SPIRV-Cross (Khronos), Apache 2.0 (linked into libprism.dylib; translates
    the Metal kernel)
  - DirectX Shader Compiler (Microsoft), University of Illinois/NCSA license,
    used at run time to compile the GPU kernel

Versions
--------
@PRISM_DEPENDENCY_VERSIONS@
