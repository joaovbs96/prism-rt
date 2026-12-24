PrismRT command-line package (Linux x86_64)
===========================================

PrismRT is a physically-based path tracer. This package contains the PrismRT
command-line renderer and the prismrt Python package, with everything they
load. Nothing is installed and no environment variables are needed. It has
no usdview and no Python of its own.

Quick start
-----------
1. Extract the archive (spaces in the folder name are fine):
       tar -xzf prismrt-<version>-linux-x86_64-cli.tar.gz
   (<version> is the release version.) This gives the folder
   prismrt-<version>.
2. Run ./prism_render.sh in that folder. With no arguments it renders
   the bundled Cornell box to cornell_box.png in the current folder. To
   render your own scene:
       ./prism_render.sh --scene my.usd --camera /Camera --spp 256 --output out.png
   More sample scenes are in bin/assets/scenes.
   Run ./prism_render.sh --help for all options. USD (.usd, .usda, .usdc,
   .usdz), glTF (.gltf, .glb), OBJ, pbrt-v4 (.pbrt) and Mitsuba 3 (.xml)
   scenes open directly.
3. The first render of a scene compiles its materials and (on the GPU) the
   ray-tracing kernel, which can take several seconds. Later runs reuse the
   cache.

Other launchers
---------------
  list_devices.sh    Lists the render devices PrismRT can use.
  prism_python.sh    A Python of this system (3.12 or later, with NumPy) with
                     the prismrt module importable, e.g.
                       ./prism_python.sh -c "import prismrt; print(prismrt.__version__)"
                     PRISM_PYTHON names the interpreter; otherwise python3
                     on PATH is used when it is 3.12 or later, else the first
                     of python3.15 ... python3.12 on PATH. A script or venv can also
                     import prismrt from lib/python (PYTHONPATH).

Requirements
------------
  - Linux on x86_64 with glibc 2.28 or later and the libstdc++ of GCC 8 or
    later (RHEL/AlmaLinux/Rocky 8, Debian 10, Ubuntu 20.04 and newer).
  - Optional GPU rendering: a Vulkan 1.3 GPU with hardware ray tracing
    (VK_KHR_ray_query) and its driver, which provides the Vulkan loader
    (libvulkan.so.1; not bundled). Without them, PrismRT renders on the CPU.
  - For prism_python.sh: CPython 3.12 or later with NumPy.
  - About 1 GB of free disk space once extracted.

Choosing the device
-------------------
The device is picked automatically (a Vulkan GPU if available, otherwise the
CPU). To force one, pass --device cpu or --device vulkan, or set
PRISM_DEVICE before starting a launcher:
    PRISM_DEVICE=cpu ./prism_render.sh
Valid values: auto, cpu, vulkan.

Colour
------
PrismRT renders in linear Rec.709 by default (prism_render.sh
--working-space acescg renders in ACEScg). PNG and JPEG images are written
through OpenColorIO with the Un-tone-mapped view of the built-in config (the
config's own default view for a config of your own; --view "ACES 2.0 - SDR 100
nits (Rec.709)" selects ACES 2.0 SDR); EXR images keep the linear working space. The OpenColorIO config
is the one the OCIO environment variable names, ocio://studio-config-latest
when it is unset.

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
  - Please report issues on GitHub:
    https://github.com/joaovbs96/prism-rt/issues

Third-party software
--------------------
This package redistributes the following components under their own licenses.
Their license files are in the licenses folder; THIRD_PARTY_NOTICES.md there
lists them all.
  - OpenUSD (Pixar), Tomorrow Open Source Technology License 1.0 (Apache 2.0
    based), with its NOTICE
  - The pbrt-v4 and Mitsuba 3 scene plugins (usd-pbrt, usd-mitsuba),
    Apache 2.0, with pugixml, tinyobjloader and miniz (MIT), fast_float
    (MIT, Apache 2.0 or Boost), stb_image and stb_image_write (MIT or
    public domain), tinyply (public domain) and tinyexr with OpenEXR code
    (BSD 3-clause)
  - MaterialX (Academy Software Foundation), Apache 2.0
  - OpenSubdiv (Pixar), Modified Apache 2.0
  - NVIDIA MDL SDK, BSD 3-clause, with the Boost headers (Boost Software
    License 1.0) and the third-party notices in MDL-SDK-LICENSE_THIRDPARTY.md
  - The glTF and OBJ plugins (usdGltf, usdObj), a fork of Adobe's
    USD-Fileformat-plugins, Apache 2.0, with tinygltf, nlohmann/json and fmt
    (MIT), fast_float (MIT or Apache 2.0) and stb_image and stb_image_write
    (MIT or public domain)
  - Intel Embree, Apache 2.0
  - Intel Open Image Denoise (CPU device), Apache 2.0
  - Intel oneTBB, Apache 2.0
  - OpenVDB with NanoVDB (Academy Software Foundation), Apache 2.0, with Blosc
    and Imath's half (BSD 3-clause), LZ4 (BSD 2-clause) and FastLZ (MIT)
  - OpenImageIO, OpenColorIO, OpenEXR/Imath, libktx and the image libraries
    they read (BSD / Apache 2.0 / MIT / zlib-style, see
    licenses/image-libraries). libjpeg-turbo: this software is based in part
    on the work of the Independent JPEG Group.
  - tinygltf (MIT) with nlohmann/json (MIT), tinyobjloader (MIT), nanobind
    (BSD 3-clause)
  - DirectX Shader Compiler (Microsoft), University of Illinois/NCSA license,
    used at run time to compile the GPU kernel

Versions
--------
@PRISM_DEPENDENCY_VERSIONS@
