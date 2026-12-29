# C++ SDK

The `prism` library renders scenes from C++. You build a scene in memory or load a USD, glTF or OBJ file, render it on the CPU or a GPU, and read or write the images.

The [C++ starter](site/tutorials/cpp-starter.md) builds a small program step by step. The headers in `include/prism/` have the exact contract of each call.

## New in 1.1

| New | C++ | Python |
| --- | --- | --- |
| Curves and hair | `CurvesDesc`, `Scene::addCurves`, `updateCurves`, `SceneOptions::defaultCurveWidth`, `curveAcceleration` | `add_curves`, `update_curves` |
| Volumes | `VolumeDesc`, `VolumeFieldDesc`, `Scene::addVolume`, `updateVolume`, `RenderSettings::maxVolumeDepth`, `DeviceInfo::volumes` | `add_volume`, `update_volume`, `max_volume_depth` |
| Shadow catchers | `InstanceDesc::shadowCatcher`, `usd::LoadOptions::shadowCatchers` | `shadow_catcher`, `shadow_catchers` |
| Normals of a deforming mesh at each time | `MeshDesc::normalSamples` | `normal_samples` |
| A type for what an instance places | `PrototypeId` | |
| Pixel filter | `RenderSettings::pixelFilter` | `pixel_filter` |
| Backdrop light without the subject's colour | `BackdropOptions::lightBounce` | `light_bounce` |
| An earlier start of the device | `Renderer::prepareDevice` | `prepare_device` |
| Progressive rendering | `ProgressiveOptions::previewEnabled`, `cpuReservedThreads`, `cpuWorkerPriority`, `keepPassScratch` | `preview_enabled`, `cpu_reserved_threads`, `cpu_worker_priority`, `keep_pass_scratch` |
| Status of a render | `SessionStatus::preparing`, `passScratchBytes` | `preparing`, `pass_scratch_bytes` |
| Everything that an OBJ file added | `obj::LoadResult::meshes`, `instances` | `meshes`, `instances` |

[Upgrading from 1.0](site/upgrading.md) says what to change in your code.

## Use it in a project

Install PrismRT from a build:

```
cmake --install <build> --config RelWithDebInfo --prefix <prefix>
```

Then, in your `CMakeLists.txt`:

```cmake
find_package(Prism CONFIG REQUIRED)
target_link_libraries(my_tool PRIVATE Prism::prism)
```

Configure with `-DCMAKE_PREFIX_PATH=<prefix>`. The core library needs no other package. For the other libraries, name their components, such as `find_package(Prism CONFIG REQUIRED COMPONENTS io)`:

| Target | Component | Header | Contents | Packages needed |
| --- | --- | --- | --- | --- |
| `Prism::prism` | none | `prism/renderer.h` | Renderer, scenes, sessions, materials, devices | none |
| `Prism::prism_io` | `io` | `prism/io.h` | Image files | OpenImageIO, MaterialX |
| `Prism::prism_usd` | `usd` | `prism/usd.h` | USD scenes | OpenUSD |
| `Prism::prism_gltf` | `gltf` | `prism/gltf.h` | glTF scenes | Embree, OpenImageIO, MaterialX |
| `Prism::prism_obj` | `obj` | `prism/obj.h` | OBJ scenes | Embree, OpenImageIO, MaterialX |

- The packages must be the ones PrismRT was built with (OpenUSD and its dependencies, OpenImageIO, MaterialX, Embree, oneTBB). `Prism` records their configuration directories and sets `<Package>_DIR` to them when you set none, so no `CMAKE_PREFIX_PATH` entry is needed. A `<Package>_DIR` that names another build is an error that names both directories, and so is a recorded directory that no longer exists (set `<Package>_DIR` to the same build). The packages' own dependencies (fmt, expat, ...) are searched in the install prefixes of those packages. `-DPRISM_ALLOW_DEPENDENCY_MISMATCH=ON` skips the mismatch check only: the defaults stay, so one package can be overridden, and the build's prefixes are searched last. The result is undefined if the builds differ.
- The `usd` component also needs the dependencies of OpenUSD (MaterialX, the image libraries, Embree, oneTBB and OpenSubdiv) and Python 3.12 with its development files.
- An install from a source build finds its dependencies at their location on the build machine, so use it on that machine. To run a program elsewhere, use the libraries of a [package](deployment.md), or put the dependencies on the library path.
- Use C++20. On Windows, build your program in the same configuration as PrismRT (`RelWithDebInfo` or `Release`), because the C++ runtimes must match.
- `prism` and `prism_usd` are shared libraries. The others are static.
- Source `prism_env.ps1` (`. <prefix>\bin\prism_env.ps1`, Windows) or `prism_env.sh` (`. <prefix>/bin/prism_env.sh`) from the `bin` folder of the install before you start a program. It sets the library paths and the OCIO, MaterialX and MDL locations.
- Inside the PrismRT project, the targets have no `Prism::` prefix.

## Use it from a release package

The PrismRT package of each system (Windows, Linux and macOS) carries the SDK: the headers in `include/prism`, the import libraries on Windows (`lib\prism.lib`, `lib\prism_usd.lib`) and the CMake package in `lib/cmake/Prism`. The libraries it names are the package's own (`bin\prism.dll` on Windows, `lib/libprism.so` and `lib/libprism.dylib` elsewhere), so a program built against the package runs with the package's dependencies and nothing else.

```
cmake -S my_tool -B build -DCMAKE_PREFIX_PATH=<extracted package folder>
```

- The package has the core, `Prism::prism`, which needs no other package. The `usd` component, `Prism::prism_usd`, is there too, but `prism/usd.h` includes OpenUSD headers, which the package does not carry: for that component, add an OpenUSD install of the same version (the package's `usd` folder holds its libraries only) to `CMAKE_PREFIX_PATH`.
- The `io`, `gltf` and `obj` components are static libraries that use the headers of OpenImageIO, MaterialX and Embree. A package does not carry them: build PrismRT from source for those (above).
- Windows: build in the same configuration as PrismRT (`RelWithDebInfo` or `Release`), and put the package's `bin` folder on `PATH` when you run the program. Linux: the program finds the package's `lib` folder through its run path. macOS: the program finds the package's `lib` folder through its run path too; source the package's `env_setup.sh` before you run it, as the package's launchers do, for the package's MDL SDK and MaterialX libraries.

## A complete program

This program renders a sphere over a quad and writes an EXR and a PNG file. It needs the `io` component.

```cpp
#include <prism/io.h>
#include <prism/renderer.h>

#include <cstdint>
#include <iostream>
#include <vector>

// Matrix4d follows USD: row vectors, translation in row 3, local to world.
prism::Matrix4d Translate(double x, double y, double z)
{
    prism::Matrix4d m;
    m[3][0] = x;
    m[3][1] = y;
    m[3][2] = z;
    return m;
}

int Render()
{
    prism::Renderer renderer;
    prism::Scene scene = renderer.createScene();

    // A quad. The buffers must stay valid until commit().
    const std::vector<float> points{-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0};
    const std::vector<int32_t> counts{4}, indices{0, 1, 2, 3};
    prism::MeshDesc quad;
    quad.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
    quad.faceVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
    quad.faceVertexIndices = prism::BufferView::Of(indices, 1, prism::DataType::Int32);

    prism::MaterialDesc red;  // a diffuse material
    red.color = prism::Color3(0.8f, 0.1f, 0.1f);
    prism::InstanceDesc floor;
    floor.prototype = scene.addMesh(quad);
    floor.materials = {scene.addMaterial(red)};
    scene.addInstance(floor);

    // A sphere.
    const std::vector<float> centre{0, 0, 0.5f}, radius{0.4f};
    prism::SpheresDesc ball;
    ball.centers = prism::Constant(prism::BufferView::Of(centre, 3, prism::DataType::Float32));
    ball.radii = prism::BufferView::Of(radius, 1, prism::DataType::Float32);
    prism::InstanceDesc sphere;
    sphere.prototype = scene.addSpheres(ball);
    scene.addInstance(sphere);

    prism::EnvironmentDesc sky;
    sky.kind = prism::EnvironmentDesc::Kind::Constant;
    sky.color = prism::Color3(0.25f, 0.5f, 0.75f);
    scene.addEnvironment(sky);

    prism::LightDesc lamp;  // a sphere light
    lamp.transform = prism::Constant(Translate(0, 0, 3));
    lamp.intensity = 10;
    scene.addLight(lamp);

    prism::CameraDesc lens;  // looks along -Z
    lens.cameraToWorld = prism::Constant(Translate(0, 0, 4));
    lens.focalLength = 20;
    const prism::CameraId camera = scene.addCamera(lens);

    scene.commit();

    prism::SessionOptions options;
    options.camera = camera;
    options.width = 640;
    options.height = 360;
    options.aovs = {prism::Aov::Color, prism::Aov::Normal};
    options.settings.samples = 128;
    prism::Session session = renderer.createSession(scene, options);
    const prism::RenderResult result = session.render();

    prism::io::Write("render.exr", result, renderer);
    prism::io::Write("render.png", result, renderer);
    return 0;
}

int main()
{
    int code = 1;
    try {
        code = Render();
    } catch (std::exception const& error) {  // prism::Error and the others
        std::cerr << "PrismRT: " << error.what() << '\n';
    }
    prism::finishDeviceTeardowns();
    return code;
}
```

Link it with `Prism::prism` and `Prism::prism_io`.

## Objects

```
Renderer          options, colour management, materials, textures, caches, logging
  Scene           meshes, spheres, instances, materials, lights, environments, cameras
  Session         a device, settings and images; renders one Scene
```

- The three types are handles to shared state. A copy refers to the same object. A scene keeps its renderer alive, and a session keeps its scene alive.
- Objects in a scene have typed ids, such as `MeshId` and `MaterialId`. A removed id throws `InvalidHandle` in scene calls; a session renders the objects of the last commit, so a material removed since still renders (or bakes) until the next commit.
- Edits to a scene take effect at `commit()`. Sessions render the last committed revision. Cameras are the exception: a render reads its camera when it starts, without a commit.

### Threads and lifetimes

- Edit a scene from one thread at a time. Sessions can render while you edit.
- `commit()` blocks. It rebuilds only what changed.
- Sessions of one scene render one at a time.
- You can control a progressive session from any thread.
- Render callbacks run on an internal thread about ten times a second. Return `false` to cancel: the call then throws `Cancelled`.
- PrismRT reads a `BufferView` at `commit()`. Keep the data valid until then, or pass an owner with `BufferView::Of(shared_ptr, ...)`.
- Call `prism::finishDeviceTeardowns()` before `main` returns. GPU devices are destroyed on another thread.

### Errors

PrismRT reports its errors as `prism::Error` exceptions with a `code()`. Failures it does not classify, such as `std::bad_alloc` or an error of a dependency, can arrive as other `std::exception` types, so catch `std::exception` too.

| `ErrorCode` | Cause |
| --- | --- |
| `InvalidArgument` | Wrong use: no commit, no camera, invalid values, or a strict-mode failure |
| `InvalidHandle` | A removed object |
| `NotFound` | A missing file, or an AOV that was not rendered |
| `Unsupported` | The build or the machine does not have the device or the denoiser |
| `DeviceLost` | The GPU device that was asked for was lost during `render()` (with the automatic device, the render starts again on the CPU instead, and `deviceNote()` says so) |
| `OutOfMemory` | The GPU device had no memory left for `render()`, or for the scene (with the automatic device, the scene renders on the CPU instead, and `deviceNote()` says so) |
| `Cancelled` | A callback or `cancel()` stopped the work |
| `Internal` | Any other error PrismRT detects |

### File names

- File names in a `std::string` are UTF-8 on every platform: `MaterialDesc::path`, `EnvironmentDesc::texture`, `ColorOptions::config`, `prism::io::Write` and the others. So are the names in the strings and messages that PrismRT returns.
- Some functions take a `std::filesystem::path`. On Windows, the C++ library converts a narrow string to a path with the code page of your process: make the path from a wide string or, for UTF-8 text, a `std::u8string`.
- On Windows, OpenUSD and MaterialX read `.mtlx` files through the code page of the process. PrismRT handles this for the files that it opens itself. A stage that your program opens finds the `.mtlx` files it references in a folder with non-ASCII characters only if the manifest of the program sets `activeCodePage` to `UTF-8`.

## Build a scene

### Geometry

`MeshDesc`, `SpheresDesc`, `CurvesDesc` and `VolumeDesc` describe prototypes, and `InstanceDesc` places them. Several instances can share one mesh.

- **Triangles:** set `faceVertexIndices` and leave `faceVertexCounts` empty. Normals, UVs, tangents and primvars are per vertex.
- **Polygons:** also set `faceVertexCounts`. `SubdivisionDesc` adds Catmull-Clark, Loop or bilinear subdivision.
- Without normals, a mesh is flat shaded. Subdivision surfaces get smooth normals.
- `Primvar` holds named values for MaterialX `geompropvalue` nodes.
- `BufferView` accepts `Float32` and `Float64` points, `Int32` and `UInt32` indices, and strided data.

- **Curves:** `CurvesDesc` follows `UsdGeomBasisCurves`: `type`, `basis` (Bezier, B-spline, Catmull-Rom), `wrap`, `curveVertexCounts`, optional `curveIndices`, `widths` (diameters) of any interpolation, and primvars. Curves render as round tubes on every device. Without widths they are `SceneOptions::defaultCurveWidth` wide. `SceneOptions::curveAcceleration` (`Compact`, `Balanced`, `Fast`) trades memory for the speed of cubic curves, without changing their shape. This adds two hairs of four points each:

```cpp
const std::vector<float> points{0, 0, 0, 0.1f, 0.4f, 0, 0.3f, 0.8f, 0, 0.7f, 1, 0,
                                0.5f, 0, 0, 0.6f, 0.4f, 0, 0.8f, 0.8f, 0, 1.2f, 1, 0};
const std::vector<int32_t> counts{4, 4};
const std::vector<float> widths{0.05f, 0.01f, 0.05f, 0.01f};  // at the root and the tip of each
prism::CurvesDesc hair;  // cubic Bezier curves by default
hair.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
hair.curveVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
hair.widths = prism::BufferView::Of(widths, 1, prism::DataType::Float32);
hair.widthsInterpolation = prism::Interpolation::Varying;
prism::InstanceDesc strands;
strands.prototype = scene.addCurves(hair);
scene.addInstance(strands);
```

- **Volumes:** `VolumeDesc` has a list of fields. A `VolumeFieldDesc` reads a grid of an OpenVDB file (`file`, `gridName`), or takes your own values (`dims`, `values`, `indexToObject`). This adds a cloud from a file:

```cpp
prism::VolumeFieldDesc density;  // the field "density"
density.file = "cloud.vdb";
density.gridName = "density";    // the grid in the file
prism::VolumeDesc cloud;
cloud.fields = {density};
cloud.extinction = prism::Color3(2.0f);  // per unit of density, per scene unit
cloud.albedo = prism::Color3(0.9f);
prism::InstanceDesc placed;
placed.prototype = scene.addVolume(cloud);
scene.addInstance(placed);
```

An `InstanceDesc` has a transform, materials (`faceMaterialSlots` selects one per face), visibility, light link categories, and ids for the id AOVs. `shadowCatcher` makes it a [shadow catcher](shadow_catcher.md). Geometry without a material is grey ([per format](site/materials/support.md#sources)).

`InstanceDesc::prototype` is a `PrototypeId`: a `MeshId`, `SpheresId`, `CurvesId` or `VolumeId` converts to it, and `kind()` with `mesh()`, `spheres()`, `curves()` or `volume()` reads it back (the call for another kind throws `InvalidArgument`). Code that read it as a `std::variant<MeshId, SpheresId>` keeps compiling through a deprecated conversion, removed in 2.0; `std::get` and `std::visit` on the field itself no longer compile.

A volume instance's first material is a MaterialX `volumematerial`; without one, `VolumeDesc`'s `extinction`, `albedo` and `anisotropy` describe the default volume of its `density` field ([Volumes](volumes.md), [full rules](site/usd_support.md#volumes)).

Transforms, points, lights and cameras are `Sampled<>` values: `Constant(x)`, or several time samples for [motion blur](motion_blur.md). `velocities` and `accelerations` also move points, and `normalSamples` holds the normals of a mesh whose points have several samples.

### Materials

| `MaterialDesc::kind` | Fields |
| --- | --- |
| `Diffuse` (default) | `color`, `opacity`. `displayColorPrimvar` and `displayOpacityPrimvar` read them from the geometry |
| `Emissive` | `color`, `intensity` |
| `MaterialXFile` | `path`, and optionally `materialName` and `searchPath` |
| `MaterialXString` | `document`: the XML text |

- MaterialX materials compile at `commit()`. A material that fails renders magenta and adds a diagnostic.
- `color` is in the working space of the renderer, linear Rec.709 by default.

### Lights and cameras

- `LightDesc` follows UsdLux: sphere, rect, disk, cylinder, distant and point. Set `Shaping::active` to `true` to use cones and IES profiles.
- `EnvironmentDesc` is a dome with an optional texture (`Dome`, `LatLong`) or one colour (`Constant`). Several environments add up.
- `prism::EnvironmentFromFile(path, exposure)` is the command line's `--env FILE --env-exposure STOPS`: the lat-long image as an untransformed dome at intensity 1. It throws `Error(NotFound)` for a missing file. `prism::ConstantEnvironment(color, exposure)` is `--env-color`. The command line uses them in place of the file's domes: load USD with `LoadOptions::domes = false`, and set `BackdropOptions::dome = false` under a backdrop.
- `CameraDesc` follows the USD camera. `focalLength` and the apertures are in tenths of a scene unit. The camera looks along its -Z axis. A far clip that is infinite, not beyond the near clip, or empty is repaired to 1e30 when a session sets up its rays (the command line, Python and the Hydra delegate do the same), so such a camera renders as one with no far plane.
- A scene with no lights, no dome and no emissive geometry or volume gets the [default dome](site/usd_support.md#default-dome). Set `SceneOptions::defaultDome` to `false` to turn it off.

### Edit a scene

Every `add*` function has an `update*` function, and `remove` removes any object. `setTransform`, `setVisible`, `setMaterials` and `updateMeshPoints` are the fastest edits.

`CommitResult` reports what `commit()` did. `commit(callback)` reports its progress. If the callback returns `false`, the edits stay pending.

## Load files

```cpp
#include <prism/usd.h>

pxr::UsdStageRefPtr stage = pxr::UsdStage::Open("scene.usda");
prism::usd::Load(scene, stage);
prism::CameraId camera = scene.addCamera(prism::usd::LoadCamera(stage, pxr::SdfPath("/World/Camera")));
scene.commit();
```

| Function | Adds | Notes |
| --- | --- | --- |
| `prism::usd::Load` | Geometry, materials, lights, domes | `LoadOptions` sets the time, purposes, shutter, dome and camera loading, material overrides and [shadow catchers](shadow_catcher.md). `LoadResult::cameras` has the cameras it added (`LoadOptions::cameras`); `LoadCamera` reads one |
| `prism::usd::LoadMaterialPreview` | One material on the [preview scene](material_preview.md) | |
| `prism::usd::LoadWithBackdrop` | A USD file on the [studio backdrop](backdrop.md) | Without its domes. `BackdropOptions::shape` (`Cyclorama`, `Wall`) picks the form; `BackdropOptions::azimuth` turns it about the up axis; `BackdropOptions::facing` turns its open side to your camera first. For glTF and OBJ, load the file, then call `prism::AddBackdrop` (`prism/backdrop.h`) |
| `prism::gltf::Load` | Geometry, materials, lights | `LoadResult::cameras` has the cameras; `FindCamera(cameras, "top")` picks one by name or index and `CameraForImage(camera, width, height)` gives it the image's aspect ratio, as `--camera` does. See [glTF](gltf.md) |
| `prism::obj::Load` | Geometry, materials | `LoadResult::meshes` and `LoadResult::instances` list all that the file added. See [OBJ](obj.md) |
| `prism::obj::LoadMtlMaterial` | One MTL material | |

- The loaders add to the scene. Call `commit()` after them.
- glTF and OBJ files open with the built-in loaders. Programs that include `prism/usd.h` can also use [a file format plugin of your own](gltf.md#loaders).
- With a numeric time, the USD loader reads motion over the shutters of the cameras. Set `LoadOptions::cameraShutters` to `false` to load one instant. For a moving camera, pass `MotionShutter(stage, options)` to `LoadCamera`.
- Your code must use the same OpenUSD build as `prism_usd`.

### Render settings of a USD file

`prism::usd::Load` never reads the stage's `UsdRenderSettings`: its camera, resolution, data window, purposes and `prism:*` settings do not apply. To render a file with its settings, as the command line does, resolve them with `prism::usd::ResolveRenderSettings` and apply them to your options:

```cpp
#include <prism/usd.h>

pxr::UsdStageRefPtr stage = pxr::UsdStage::Open("shot.usda");
prism::usd::ResolvedRenderSettings file = prism::usd::ResolveRenderSettings(stage);

prism::RendererOptions rendererOptions = prism::RendererOptions::FromEnvironment();
file.ApplyTo(rendererOptions);
prism::Renderer renderer(rendererOptions);

prism::SceneOptions sceneOptions;  // from the environment
file.ApplyTo(sceneOptions);
prism::Scene scene = renderer.createScene(sceneOptions);
prism::usd::LoadOptions load;
file.ApplyTo(load);                // purposes
prism::usd::Load(scene, stage, load);
scene.commit();

prism::SessionOptions options;     // from the environment
file.ApplyTo(options);             // device, RenderSettings, denoising, resolution, data window
options.cameraDesc = prism::usd::LoadCamera(stage, pxr::SdfPath(file.view.camera));
options.settings.adaptiveThreshold = 0.0f;  // your own choices last
prism::Session session = renderer.createSession(scene, options);
```

- `ResolveRenderSettings` takes a stage or a file path, and `ResolveRenderSettingsOptions`: the prim (`settingsPrim`; default the stage's `renderSettingsPrimPath`), the folder relative product names resolve against (`outputDirectory`) and `strict`.
- The result (`prism/usd_render_settings.h`) has the prim's own view (`view`: camera, resolution, data window, pixel aspect ratio, conform policy), its raster `products` with their vars, `includedPurposes`, `materialBindingPurposes`, `renderingColorSpace`, and one optional field per `prism:*` setting that applies to a render. A field is set only when the prim authors it.
- `ApplyTo` writes the set fields into `RendererOptions`, `SceneOptions`, `RenderSettings`, `SessionOptions`, `BackdropOptions` or `usd::LoadOptions`, and leaves the others alone. The command line applies the same values: one resolver serves both.
- Precedence is the command line's: your own values > the `RenderSettings` prim > the environment > the built-in defaults. Start from options that read the environment, call `ApplyTo`, then set your own values.
- A stage without a settings prim gives an empty `settingsPrim` and changes nothing. A `settingsPrim` that is not a `RenderSettings` prim, or a setting with an unusable value, throws `Error(InvalidArgument)`. An attribute that no setting uses is a warning in `warnings`, or an error with `strict`.
- The cache policy is the host's: authored cache settings are listed in `ignoredSettings` and not applied.
- `DataWindowPixels(ndc, width, height)` gives the pixels of a data window when you change the resolution.
- `products` lists each product's output path, view and vars. Render each product's view: its camera, `width`, `height`, `dataWindow`, `pixelAspectRatio` and `conformPolicy` in the `SessionOptions`, and the `aov` of each var in `aovs`. Then write it with `prism::usd::WriteProduct`, as the command line does:

```cpp
for (prism::usd::RenderProductSpec const& product : file.products) {
    // ... set options from the product, render `result`
    std::vector<std::string> warnings;
    prism::usd::WriteProductOptions write;  // materialAovs: material AOV layers to add (EXR)
    if (!prism::usd::WriteProduct(product, result, renderer, write, &warnings))
        std::cerr << "nothing to write to " << product.output << '\n';
}
```

- `WriteProduct` writes a layer per var, named after it (the first colour var is the beauty), in one part or, with the product's `prism:output:exrMultiPart` (`multiPart`), a part per var. The product's `prism:output:oiioAttributes` (`oiioAttributes`) go to the file. The data window is the result's. Vars the result lacks are left out with a warning; when none was rendered it writes nothing and returns `false`.

## Render

`SessionOptions` sets the image size, the camera, the AOVs, the device, denoising and the `RenderSettings`. [Render settings](hydra_settings.md) describes each setting.

- `device` is `Auto`, `Cpu`, `Vulkan` or `Metal`. `Auto` uses the GPU if it can, else the CPU. It does not count a [software Vulkan device](devices.md) as a GPU, which `Vulkan` accepts.
- A device that is not available throws `Unsupported`. With `allowFallback`, the CPU replaces it and `deviceNote()` gives the reason. `deviceNote()` also says when a GPU device renders the current scene on the CPU because its shaders failed; the failure itself goes to the log sink (category `gpu`, see [GPU shader failures](devices.md#gpu-shader-failures)).
- `Renderer::devices()` lists the devices. See [Render devices](devices.md).
- `Renderer::prepareDevice(device)` starts creating the device and returns at once. Call it before you load the scene: a GPU device then compiles shaders while the materials load, as the command line does. The next `createSession` with the same `device` takes it. Images are unchanged.
- `SessionStatus::preparing` is true while a progressive render's device prepares the scene or compiles a shader the passes need, the one of the light AOVs and the denoiser's guides included. The progress phase is then `device`, not `rendering`. The CPU may show samples meanwhile.
- `setSettings`, `setCamera`, `resize`, `setAovs`, `setMaterialAovs`, `setUvLayout` and `setDenoise` apply to the next render.
- For repeatable images, set `adaptiveThreshold` to 0 and fix `samples`.

### Batch and progressive rendering

`render()` blocks and returns a `RenderResult`. `prepare()` compiles and uploads before the first render. Only `start()` reads `ProgressiveOptions::cpuReservedThreads` and `cpuWorkerPriority`; `render()` uses every CPU thread that `limits.threads` allows.

`start()` renders in the background: a preview first, then passes that refine the image.

```cpp
session.start();
while (session.wait(0.5).state == prism::SessionState::Running) {
    prism::Image preview = session.aov(prism::Aov::Color);
    // show it
}
session.cancel();
```

`pause()`, `resume()`, `cancel()` and `restart()` control the session, and `pick(x, y)` returns the object at a pixel. A commit or a changed setting starts the image again.

### Images and AOVs

An `Image` has rows from top to bottom. `floats()` returns `Float32` data, and `ints()` returns `Int32` data for the id AOVs.

| `Aov` | Name | Contents |
| --- | --- | --- |
| `Color` | `color` | Linear RGBA in the working space, premultiplied by alpha |
| `Denoised` | `denoised` | The denoised colour |
| `Albedo` | `albedo` | Albedo of the first non-mirror surface |
| `Diffuse`, `Specular`, `Emission` | `diffuse`, `specular`, `emission` | Parts of the colour |
| `Depth` | `depth` | Normalised device depth, 1 on a miss |
| `CameraDepth` | `cameraDepth` | Distance along the camera's -Z axis |
| `Normal`, `Neye` | `normal`, `Neye` | Shading normal in world and eye space |
| `Pworld`, `Peye` | `Pworld`, `Peye` | Position in world and eye space |
| `St` | `primvars:st` | Texture coordinates |
| `PrimId`, `ElementId`, `InstanceId` | `primId`, `elementId`, `instanceId` | Ids, -1 on a miss |

For denoising, set `SessionOptions::denoise` or request `Aov::Denoised`. See [Denoising](denoising.md).

### Write images

`prism::io::Write(path, result, renderer)` selects the format from the file name.

- EXR files hold all AOVs in linear colour. `WriteOptions::multiPart` writes one part per layer.
- PNG, JPEG and other formats hold the colour, converted to the display and view.
- `WriteOptions::layers` selects and renames layers.
- `WriteOptions::oiioAttributes` is a map of OpenImageIO attributes (`int`, `float` or `std::string` values), for example `{"compression", "dwaa:45"}` for EXR, `{"compression", "jpeg:90"}` for JPEG or `{"png:compressionLevel", 6}`. Formats ignore the attributes they do not use; the colour space tags, `oiio:UnassociatedAlpha` and `DateTime` are PrismRT's own and ignored with a warning. 8-bit colour outputs are dithered by default; `{"oiio:dither", 0}` turns it off. Data layers are never dithered. See [Product settings](hydra.md#product-settings) for useful attributes per format.
- `prism::io::ToDisplay` returns the display colour as floats.

### Defaults

All front ends use the defaults in `include/prism/defaults.h`. Option structures read the `PRISM_*` environment variables when you construct them. A value you set takes precedence.

`EnvironmentDefaults()` (`include/prism/environment_defaults.h`) returns the values the variables give, read once per process. Python has the same as `prismrt.environment_defaults()`.

To ignore the environment, start from `SceneOptions::BuiltIn()`, `SessionOptions::BuiltIn()`, `RenderSettings::BuiltIn()` and `RendererOptions{}`.

## Images from memory

`Scene::setImage(name, ImageDesc)` registers pixels under a name. MaterialX image nodes whose `file` is that name read them.

- `ImageDesc` has `width`, `height`, 1 to 4 `channels`, a `format` (`Float32`, `Float16`, `UInt8`), `colorSpace` and `associatedAlpha`. Rows go from top to bottom, without padding.
- The pixels are copied.
- A changed image recompiles the materials that use it at the next commit. `removeImage` removes it.

## Material outputs as AOVs

A session can render an input of a MaterialX material, for example the base colour, as an image.

1. Declare the output in `MaterialDesc::outputs` or, for all materials, in `SceneOptions::materialOutputs`.
2. Add its name to `SessionOptions::materialAovs`.
3. Read it from `RenderResult::materialAovs`.

- `MaterialOutputDesc::source` is an input of the surface shader (`"base_color"`) or the path of a node input or graph output. The default is `name`.
- The value is read once, at the pixel centre. Pixels without it are 0.
- An output that cannot compile gives a warning and NaN. With `SceneOptions::strict`, it is an error.
- `color4` and `vector4` outputs are not supported.
- `Scene::materialOutputs(id)` lists the outputs of a material.

## UV layouts for baking

`SessionOptions::uvLayout` renders one point per texel instead of using a camera.

| Field | Result |
| --- | --- |
| `material` without an instance | A flat surface with the texel centres as texture coordinates |
| `instance` | The mesh of the instance in UV space, after subdivision and displacement. `uvSet` selects the UVs |
| `uvMin`, `uvMax` | The UV rectangle. A UDIM tile is a unit square |

- It renders the geometric AOVs and the material outputs. Other AOVs, an open shutter, spheres and progressive rendering throw `InvalidArgument`.
- Texels without a surface have `ElementId` -1. There is no padding.
- `RenderResult::overlappedTexels` counts the texels that several triangles cover.
- Use the `lin_rec709` working space to get the exact values. [Baking in Python](python.md#baking-the-data-mode) has a full example.

## Diagnostics and logging

- `Scene::diagnostics()` lists the problems of the last commit, such as failed materials and missing textures.
- `SceneOptions::strict` makes `commit()` throw on these problems. It is off by default: `commit()` succeeds, a failed material renders with the magenta error material, and `Scene::diagnostics()` holds an `Error` entry for it. This default is part of the 1.x contract, as are the [command-line exit status](site/cli.md#exit-status) and the Hydra delegate's behaviour (warnings, no strict mode).
- A `MaterialXFile` whose `path` does not exist is different: every `commit()` throws `NotFound` until you remove the material or the file exists.
- `RendererOptions::log` receives the renderer's and the devices' messages, from any thread. Without it, they go to the standard error stream. `logLevel` filters them, and `debugCategories` (`"mdl"`, `"gpu"`, `"lights"`) adds debug output.
- `commit()` also prints each diagnostic to the standard error stream; read them from `Scene::diagnostics()`.

## Renderer options

| Field | Use |
| --- | --- |
| `color` | OCIO config, working space, display and view ([Colour management](color_management.md)) |
| `materials` | MaterialX libraries, compile mode, repairs, media units |
| `textures` | Texture preparation |
| `devices` | `disableVulkan`, `disableMetal` |
| `cacheEnabled`, `cacheDirectory` | [Caches](caches.md) |
| `limits.threads` | CPU threads, 0 for all. The smallest value of all renderers applies |
| `limits.diskCacheGiB`, `shaderCacheGiB`, `sessionCacheGiB` | Cache budgets. 0 is the default |
| `limits.cacheMaxAgeDays`, `shaderCacheMaxAgeDays`, `cacheRecentUseHours` | Cache ages. -1 is the default |
| `limits.cacheMinFreeGiB` | Minimum free disk space. 0 is the default |

`TrimCache()`, `ClearCache()` and `GetCacheInfo()` manage the caches. Call `ReleaseCache()` when the host shuts down, not from a static destructor.

## Version information

`prism/version.h` has `prism::Version()`, `prism::BuildInfo()` (git hash, build time, compiler, devices and dependency versions) and `prism::MdlSdk()` (the loaded MDL SDK library and its warnings). `Version()`, `BuildInfo()` and `MdlSdkLine()` contain no machine names or paths; `MdlSdk().path` is the location of the loaded library.

## C++ and Python names

Python uses the C++ names in snake_case: `addMesh` is `add_mesh`, and the fields of the option structures are keyword arguments. These names differ:

| C++ | Python |
| --- | --- |
| `prism::io::ToDisplay(result, renderer)` | `result.to_display()` |
| `prism::io::Write(path, result, renderer)` | `prism.io.write(path, result)` |
| `prism::defaults::k*` | `prism.defaults()` |
| `RenderSettings::BuiltIn()` and the others | `Renderer(env=False)` |
| `RendererOptions` fields such as `cacheEnabled`, `limits.threads`, `limits.diskCacheGiB` | Flat `Renderer` keywords such as `cache`, `threads`, `cache_budget_gb` (see [Renderer options](python.md#renderer-options)); fields without a keyword, such as `devices.disableMetal`, are set on a `prism.RendererOptions` |
| `prism::Error` with a code | One [exception class](python.md#errors-and-logging) per code |
| `prism::usd::ResolveRenderSettings(stage)`, `ApplyTo(options)` | `prism.usd.resolve_render_settings(source)`, `apply_to(options)`; the backdrop fields are names, and the purposes go to `prism.usd.load` as keywords |
