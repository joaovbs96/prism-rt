# Changelog

All notable changes to PrismRT. 1.0.0 is the first public release.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## 1.1.0 - Unreleased

### Changed

- **usdview keeps its saved preferences.** usdview saves its colour correction mode and its **Enable Default Dome Light** toggle between sessions. PrismRT's usdview plugin (`prismUsdview`) used to replace both at every start-up, with `openColorIO` and on, also in sessions that render with Storm or another renderer. It now changes them only when `PRISM_USDVIEW_COLOR_CORRECTION` or `PRISM_USDVIEW_DEFAULT_DOME_LIGHT` names a state, and the usdview launchers (`run_usdview` in a source build, `usdview` in the packages) set both, so they start as before. A `usdview` started another way with the plugin on its plug-in path keeps the saved mode and toggle; set the two variables to get the launchers' start-up state there. An unknown value of either variable is warned about and now keeps the saved state ([docs/hydra.md](docs/hydra.md#launcher-variables)).
- **Hydra: tiles in the colour AOV.** A host that reads the `color` AOV with `Map()` while a pass runs now sees its finished 32x32 tiles as they complete, as usdview's viewport does, instead of a new image only at the end of each pass. Converged images are unchanged. Colour AOVs of other formats than four 32-bit floats still change at the end of each pass ([docs/hydra_internals.md](docs/hydra_internals.md#interactive-rendering)).

## 1.0.1 - 2026-12-??

### Fixed

- **Python 3.13 and newer.** `import prismrt.usd` failed on Python 3.13 and newer on Windows: the wheels' OpenUSD libraries were linked against Python 3.12. The wheels now carry an OpenUSD build without Python on every platform, so one wheel works on every CPython from 3.12, and each release tests the wheels on every supported Python version.
- **Hydra: interactive previews.** In usdview and other Hydra hosts, previews could stay at a low resolution after switching scenes, and moving the camera soon after opening a scene could freeze the viewport for a few seconds while a GPU shader compiled. Previews are now sized from the tracing time of the device that renders and can grow to full resolution on a fast GPU, every preview shown before a camera change counts, the shader compiles in the background, and the CPU preview starts at once when the camera moves while the GPU is still being prepared.
- **GPU: editing one instance of a large instanced scene.** After a transform-only edit, the Vulkan and Metal devices rebuilt each instance's per-triangle material table, so moving one instance of many detailed prototypes took a long time. Instances that share a prototype and its material bindings now share one table, so that work is done once per prototype. Images are unchanged.
- `oiio:BitsPerSample=16` now writes a real 16-bit PNG or TIFF with the display-view values; it was written as an 8-bit file.
- Float TIFF output is scene-linear, like EXR, as documented.
- **Exit status.** A host that exits while PrismRT's background work still runs keeps its own exit status; the exit waits for the work instead of ending the process with status 0. The command line tool still ends at once with its own status. `PRISM_GPU_PROGRAM_REPORT` no longer ends a process that renders through a session; only the command line tool honours it.
- **Hydra: no earlier image in a converged render.** A render that failed, had no scene or had an output of zero size reported its AOVs converged while they still held the previous render's pixels; they now hold the values of an empty render. The `denoised` AOV no longer shows an earlier render's denoise while a new one refines, and a converged render always ends with its own final denoise. Hosts that save converged images should check the `renderError` and `snapshotError` render statistics first ([docs/hydra_internals.md](docs/hydra_internals.md#converged-images)).

### Changed

- **Default view of 8-bit and 16-bit outputs.** With the built-in OpenColorIO config and no view set, PNG, JPEG and other 8-bit outputs, and 16-bit PNG and TIFF, now use the `Un-tone-mapped` view of the display instead of ACES 2.0 SDR, in the command line, the Hydra delegate, the C++ SDK and Python. Written images now match usdview, which starts on the same view. This is an image-result change that makes the front ends agree. ACES 2.0 SDR stays one setting away (`--view "ACES 2.0 - SDR 100 nits (Rec.709)"`, `prism:color:view`, `view=`), a config of your own (`$OCIO`, `--ocio-config`) keeps its own default view, and EXR files are unchanged ([docs/color_management.md](docs/color_management.md)).
- **Release file names.** The packages are named `prismrt-<version>-<os>-<arch>[-<variant>]`, version first and lower case, and extract to the folder `prismrt-<version>`: `prismrt-<version>-windows-x86_64.zip`, `prismrt-<version>-linux-x86_64.tar.gz`, `prismrt-<version>-linux-x86_64-cli.tar.gz` and `prismrt-<version>-macos-arm64.tar.gz`. A release also has the four wheels of each platform in one zip, `prismrt-<version>-python-<os>-<arch>.zip`, and `prismrt-<version>-SHA256SUMS.txt`. The wheels keep their names ([docs/site/get-started/install.md](docs/site/get-started/install.md)).

### Added

- **Settings in usdview.** usdview's **Hydra Settings > More...** dialog, which has no scroll bar, shows only the everyday settings, because the usdview launchers set `PRISM_HYDRA_SETTINGS=basic`; **Prism > Render Settings...** shows every setting with one tab per group, search, choice lists and a per-setting default button, applied as it is edited. Other Hydra hosts see every setting, as in 1.0.0, unless `PRISM_HYDRA_SETTINGS=basic` is set; every setting keeps its key, type and default and works by its key in either list, and the read-only `prism:device:settingDescriptors` lists them all as JSON ([docs/hydra.md](docs/hydra.md)).

### Build and CI

- **OpenEXR 3.2 or newer.** OpenEXR 3.2 is now the minimum version, and configuring checks it.
- **MDL SDK build script on Windows.** `tools/ci/build_mdl_sdk.ps1` takes `dumpbin.exe` from the folder of the build's linker, so it works with any Visual Studio 2022 or Build Tools location, including `Program Files (x86)` (#3).
- **Package versions.** Linux packages built on a release tag in CI were named `<version>-g<commit>`. The workflow now gives every platform the version: builds of `main` and of the tag carry the version, other builds `<version>-dev-g<commit>`.
- **Releases.** CI runs on every push to `main` and attests the build provenance of its packages and wheels. A release publishes the packages and wheels of the `main` CI run of the tagged commit after checking that provenance, instead of building them again ([docs/deployment.md](docs/deployment.md#releasing)).
- **Wheel tests.** CI tests the wheels on every supported CPython (3.12 to 3.15) on Windows, Linux and macOS, and fails a wheel build when a bundled library depends on Python outside the extension modules.

## 1.0.0 - 2026-12-15

The first public release.

### Features

- **Devices.** One path tracer runs on the CPU (Embree and oneTBB, on Windows, Linux and macOS), on Vulkan (inline ray queries, Windows and Linux) and on Metal (macOS on Apple silicon); a scene gives the same image on each within sampling noise ([docs/devices.md](docs/devices.md)).
- **Scenes.** USD in usdview, and in other Hydra hosts with a matching OpenUSD, through the hdPrism render delegate, and USD, glTF and OBJ files from the command line, the C++ SDK and Python; pbrt-v4 and Mitsuba 3 scenes open through two optional OpenUSD file-format plugins ([docs/hydra.md](docs/hydra.md), [docs/scene_plugins.md](docs/scene_plugins.md)).
- **Materials.** Every material is MaterialX compiled through the NVIDIA MDL SDK: `standard_surface`, OpenPBR, `UsdPreviewSurface`, glTF PBR and OBJ/MTL. Known MaterialX and MDL problems are repaired in memory at load time, never in the source files ([docs/materialx_compatibility.md](docs/materialx_compatibility.md)). A material preview renders a `.mtlx` document on the Standard Shader Ball ([docs/material_preview.md](docs/material_preview.md)).
- **Lights.** UsdLux dome, distant, rect, disk, sphere and cylinder lights, `ShapingAPI` spotlights and IES profiles, emissive surfaces sampled as lights, and light and shadow linking, with next-event estimation and multiple importance sampling over a light table.
- **Media and caustics.** Random-walk subsurface scattering and absorbing transmission with nested dielectrics; manifold next-event estimation through smooth glass to small lights, an opt-in caustic pass on the CPU, Vulkan and Metal devices, and dispersion ([docs/hydra_settings.md](docs/hydra_settings.md)).
- **Geometry and motion.** OpenSubdiv subdivision, load-time displacement, primvars, GeomSubsets, instancing and PointInstancer, UsdSkel skinning, analytic spheres, and motion blur of cameras, transforms, deformations, velocities, instancers and skeletons ([docs/motion_blur.md](docs/motion_blur.md)).
- **Sampling and denoising.** Adaptive sampling on by default, and denoising with Intel Open Image Denoise on the CPU and Metal and with vk_oidn on Vulkan ([docs/denoising.md](docs/denoising.md)).
- **Colour management.** OpenColorIO with a linear Rec.709 working space by default (ACEScg on request) and the ACES 2.0 SDR view for 8-bit outputs ([docs/color_management.md](docs/color_management.md)).
- **Output.** AOVs (albedo, normal, depth, position, light components, ids, material values), multi-part EXR (`prism:output:exrMultiPart`) and every RenderProduct of a scene's RenderSettings. OpenImageIO attributes such as the compression or the JPEG quality are set per output with `prism:output:oiioAttributes`, `--output-oiio-attrib NAME=VALUE`, the SDK's `oiioAttributes` or Python's `oiio_attributes`; 8-bit colour outputs are dithered by default (`oiio:dither=0` turns it off) ([docs/hydra.md](docs/hydra.md)).
- **Studio backdrop.** Any scene can be put on a backdrop sized from its bounds, with its own lights and a framing camera: a floor that curves up into a back wall (cyclorama) or meets it in a sharp corner (wall), turned about the up axis. It is available as `--backdrop` with `--backdrop-shape cyclorama|wall`, the `prism:geometry:backdrop*` render settings in Hydra, the SDK and Python's `render_backdrop` ([docs/backdrop.md](docs/backdrop.md)).
- **SDK and Python.** The shared `prism` library with public headers in `include/prism/`, incremental `Scene::commit` and progressive `Session`s ([docs/sdk.md](docs/sdk.md)); the `prismrt` Python package with NumPy arrays in and out, USD loading and 21 examples, each with a `--device` option ([docs/python.md](docs/python.md)).
- **Render settings in the SDK and Python.** `prism::usd::ResolveRenderSettings` and `prism.usd.resolve_render_settings` return what the command line applies from a USD file's `RenderSettings` prim (view, products, purposes and `prism:*` settings), for the SDK's and Python's options; the USD loaders never apply the prim on their own ([docs/sdk.md](docs/sdk.md#render-settings-of-a-usd-file)).
- **Command-line features in the SDK and Python.** `prism::usd::WriteProduct` and `prism.usd.write_product` write a render product as the command line does (a layer or a part per var, its OpenImageIO attributes, the data window); `prism::gltf::FindCamera` / `CameraForImage` and `prism.gltf.camera` pick a glTF file's camera as `--camera` does (Python's glTF result now lists its cameras and lights, and `prism.gltf.load` takes `light_scale` and `variant`); `prism::EnvironmentFromFile` / `ConstantEnvironment` and `prism.environment_from_file` / `constant_environment` are `--env` and `--env-color` ([docs/sdk.md](docs/sdk.md), [docs/python.md](docs/python.md)).
- **Caches.** Prepared textures, materials and shaders are cached with a size budget, an age limit and a free-space floor; files in use by a running process are never removed, and processes sharing a cache folder do not replace a valid generated MDL file under each other ([docs/caches.md](docs/caches.md)).
- **Packaging.** Wheels for Windows x64, Linux x86_64 and macOS arm64, optionally split into four wheels under PyPI's file limit, and self-contained Windows, macOS and Linux packages with usdview and the command line, built in CI by the scripts in `tools/` ([docs/deployment.md](docs/deployment.md)).
- **Stable interfaces.** The command-line flags, the render settings, and the C++ and Python APIs are recorded in contract baselines that tests check. Within 1.x they stay backward compatible: releases add to them, and anything that has to go is first marked deprecated and removed only in 2.0 ([docs/site/development.md](docs/site/development.md)).
- **Licences.** The code is Apache 2.0; the car paint material and the project's own renders and images are CC BY 4.0, and third-party assets keep their own licences ([assets/ATTRIBUTION.md](assets/ATTRIBUTION.md), [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)).

### Changed before release

- **Math types.** The C++ math types (`Float2`, `Float3`, `Float4`, `Color3` and the others in `include/prism/math/`) are in namespace `prism`.
- **USD render settings.** `prism::usd::Load` and Python's `prismrt.usd.load` never apply a stage's `RenderSettings` prim; `prism::usd::ResolveRenderSettings` and `prismrt.usd.resolve_render_settings` read it, and `ApplyTo` / `apply_to` apply it to the options ([docs/sdk.md](docs/sdk.md#render-settings-of-a-usd-file)).
- **Settings in every front end.** The EXR output space (`--output-space`, `prism:color:outputSpace`) and the exposure (`--exposure`, `prism:color:exposure`) are set the same way from the command line, a `RenderSettings` prim, the C++ SDK and Python; a USD load in the SDK and Python takes the cameras' own shutters (`cameraShutters`, `camera_shutters`) and per-prim material overrides (`materialOverrides`, `material_overrides`) ([docs/settings_reference.md](docs/settings_reference.md)).
- **Environment variables.** Each `PRISM_*` variable belongs to a class: setting defaults, renderer options, unsupported overrides, or diagnostics and tuning; only the first two are part of the compatibility contract ([docs/environment.md](docs/environment.md)).
- **Exit status.** The command line exits with 0 when the image is written and every material loaded and with 1 for a failed run, on every device ([docs/site/cli.md](docs/site/cli.md#exit-status)).
- **Large images on Vulkan.** Dispatches wider than the device's workgroup count limit are split into rows, so large images render on Vulkan.
- **Light order.** The light table is ordered by world-space keys instead of the order in which lights were attached, so every front end and device draws the same light samples for the same scene; images of scenes with several emitters can change within sampling noise.
- **Geometric outputs.** The geometric AOVs (depth, normals, positions, ids) come from one hit at each pixel centre on the host scene, on every device, so they are the same on every device and in every front end.
- **Default dome in `prism_hydra_render`.** `prism_hydra_render` supplies the default dome as a Hydra host does, and `--default-dome false` turns it off ([docs/hydra.md](docs/hydra.md)).
- **Host settings in Hydra.** A `prism:*` setting a Hydra host sets takes precedence over the active `RenderSettings` prim and stays in effect across prim changes and re-syncs; a host value equal to the current one is not an override ([docs/hydra.md](docs/hydra.md)).
- **Metal.** The reference texture filter reads each image's resident mip level, and the SPIRV-Cross path sets its math mode in a way macOS 14 supports.
