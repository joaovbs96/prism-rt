# C++ starter

This tutorial builds a program that renders a scene, edits a material and renders again. The code is in [`examples/cpp/hello_render`](https://github.com/joaovbs96/prism-rt/tree/main/examples/cpp/hello_render).

## Build and run

You need a C++20 compiler, CMake 3.20, and PrismRT from a [release package](../get-started/install.md) or from your own [build](../../building.md). The packages do not contain the example's code: clone the [repository](https://github.com/joaovbs96/prism-rt) and run the commands in its folder. `<prefix>` is the full path of the extracted package, or of the folder where you install your build.

For your own build, install it first:

```
cmake --install <build> --config RelWithDebInfo --prefix <prefix>
```

Build the example:

```
cmake -S examples/cpp/hello_render -B build-hello -DCMAKE_PREFIX_PATH=<prefix>
cmake --build build-hello --config RelWithDebInfo
```

Set the environment and run the program. These blocks are for your own build; the lines for a release package follow them. On Windows, in PowerShell:

```powershell
. <prefix>\bin\prism_env.ps1
build-hello\RelWithDebInfo\hello_render.exe out cpu
```

On macOS and Linux:

```sh
. <prefix>/bin/prism_env.sh
build-hello/hello_render out cpu
```

With a release package, the first line is `. <prefix>/env_setup.sh` on macOS and Linux. On Windows, open a Command Prompt and run `<prefix>\env_setup.bat`, then the program.

It writes `out_1.ppm` with a red ball and `out_2.ppm` with a green ball. The second argument is `cpu`, `vulkan`, `metal` or `auto`.

<figure class="pr-compare" markdown="span">
  ![A red ball on a blue-grey floor](../../images/guides/cpp_hello_1.jpg){ loading=lazy data-label="out_1.ppm" }
  ![The same ball, now green](../../images/guides/cpp_hello_2.jpg){ loading=lazy data-label="out_2.ppm" }
  <figcaption markdown="span">The two images, rendered with `samples = 1024`; the example's 64 leave visible grain. The PPM writer of the example applies a plain sRGB curve, so the colours differ from the Un-tone-mapped view of the command line and `prism.io.write`.</figcaption>
</figure>

## CMake

```cmake
cmake_minimum_required(VERSION 3.20)
project(HelloRender LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Prism CONFIG REQUIRED)

add_executable(hello_render main.cpp write_ppm.h)
target_link_libraries(hello_render PRIVATE Prism::prism)
```

On Windows, do not use the `Debug` configuration: it has another C++ runtime library.

## Create a scene

```cpp
#include <prism/renderer.h>

prism::Renderer renderer;
prism::Scene scene = renderer.createScene();

const std::vector<float> centre{0, 0, 0.5f}, radius{0.5f};
prism::SpheresDesc ball;
ball.centers = prism::Constant(prism::BufferView::Of(centre, 3, prism::DataType::Float32));
ball.radii = prism::BufferView::Of(radius, 1, prism::DataType::Float32);

prism::MaterialDesc ballMaterial;
ballMaterial.color = prism::Color3(0.8f, 0.2f, 0.1f);
const prism::MaterialId ballMaterialId = scene.addMaterial(ballMaterial);

prism::InstanceDesc sphere;
sphere.prototype = scene.addSpheres(ball);
sphere.materials = {ballMaterialId};
scene.addInstance(sphere);
```

`SpheresDesc` is the geometry, and `InstanceDesc` places it with a material. The example adds a floor mesh, a sky, a light and a camera in the same way.

`commit()` publishes the scene:

```cpp
const prism::CommitResult commit = scene.commit();
for (prism::Diagnostic const& note : scene.diagnostics())
    std::cerr << note.category << ": " << note.message << '\n';
```

Keep the buffers valid until `commit()` returns.

## Render

```cpp
prism::SessionOptions options;
options.camera = camera;
options.width = 640;
options.height = 360;
options.settings.samples = 64;
options.settings.adaptiveThreshold = 0.0f;
options.device = prism::DevicePreference::Cpu;
prism::Session session = renderer.createSession(scene, options);

session.start();
WaitForRevision(session, commit.revision);
WritePpm(prefix + "_1.ppm", session.aov(prism::Aov::Color));
```

`start()` renders in the background. `WaitForRevision`, in the example, calls `session.wait()` in a loop, prints the progress and returns when the image is complete. Use `session.render()` if you do not need a preview.

## Edit the scene

```cpp
ballMaterial.color = prism::Color3(0.1f, 0.7f, 0.2f);
scene.updateMaterial(ballMaterialId, ballMaterial);
const prism::CommitResult edit = scene.commit();
WaitForRevision(session, edit.revision);
WritePpm(prefix + "_2.ppm", session.aov(prism::Aov::Color));
```

The commit updates only the material. The session then starts a new image.

## Write images

`session.aov()` returns linear float pixels, and the example writes them as PPM with a plain sRGB curve, so they look different from the images of the command line and Python, which use the Un-tone-mapped view. To write PNG or EXR files, use the `io` component and `prism::io::Write`, as in [this program](../../sdk.md#a-complete-program). The release packages do not carry this component: it needs your own build.

## Load a USD file

`load_usd.cpp` in the same folder loads a stage:

```cpp
#include <prism/usd.h>
#include <pxr/usd/usd/stage.h>

pxr::UsdStageRefPtr stage = pxr::UsdStage::Open(argv[1]);
prism::usd::Load(scene, stage);
const prism::CameraId camera = scene.addCamera(prism::usd::LoadCamera(stage, pxr::SdfPath(argv[2])));
scene.commit();
```

```
cmake -S examples/cpp/hello_render -B build-hello -DHELLO_RENDER_USD=ON "-DCMAKE_PREFIX_PATH=<prefix>;<OpenUSD prefix>;<dependency prefixes>"
cmake --build build-hello --config RelWithDebInfo
build-hello/hello_usd scene.usda /World/Camera out.ppm
```

On Windows, the program is `build-hello\RelWithDebInfo\hello_usd.exe`.

<figure markdown="span">
  ![The Cornell box](../../images/guides/cpp_hello_usd.jpg){ loading=lazy width="360" }
  <figcaption markdown="span">`hello_usd assets/scenes/CornellBox.usda /World/Camera out.ppm`, with `samples = 1024`; the example uses 64.</figcaption>
</figure>

Use the OpenUSD build that PrismRT was built with or, with a release package, an OpenUSD install of the same version ([C++ SDK](../../sdk.md#use-it-from-a-release-package)). The dependency prefixes are those of MaterialX, the image libraries, Embree, oneTBB and OpenSubdiv. Python 3.12 with its development files is also necessary.

## Next

The [C++ SDK](../../sdk.md) page covers meshes, MaterialX materials, AOVs, baking and errors.
