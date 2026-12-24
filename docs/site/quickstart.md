# Quickstart

Render a first image with a package, with Python, or from a source build.

## From a package

Download the package for your system from [Releases](https://github.com/joaovbs96/prism-rt/releases) and extract it. On Windows, extract it to a [short folder](get-started/install.md#keep-the-path-short). On macOS, first run `xattr -dr com.apple.quarantine prismrt-<version>`.

In the `prismrt-<version>` folder:

```powershell
.\prism_render.bat          # Windows
./prism_render.sh           # Linux, macOS
```

This writes `cornell_box.png`. The first render is slower, because PrismRT compiles the materials and [caches](../caches.md) the result.

<figure markdown="span">
  ![A Cornell box: red and green walls, a white ceiling light and two grey blocks](../images/guides/quickstart_cornell.jpg){ loading=lazy width="480" }
  <figcaption markdown="span">`cornell_box.png`: 1280 × 1280 from the scene's RenderSettings, 128 samples per pixel, on the CPU. The grain is expected at this sample count.</figcaption>
</figure>

Render your own scene:

```sh
./prism_render.sh --scene scene.usda --camera /World/Camera --spp 256 --output out.png
```

glTF and OBJ files work too. An OBJ file has no camera, so add one:

```sh
./prism_render.sh --scene model.obj --camera-position 0,1,3 --camera-target 0,0.5,0 --output out.png
```

Open a scene in usdview, with PrismRT already selected:

```sh
./usdview.sh scene.usda     # .\usdview.bat on Windows
```

See the [command line](cli.md) and [usdview and Hydra](../hydra.md).

## From pip

```
pip install prismrt
```

```python
import prismrt as prism

renderer = prism.Renderer()
scene = renderer.create_scene()
prism.usd.load(scene, "scene.usda")
result = prism.render(scene, "/World/Camera", width=640, height=360, samples=64)
prism.io.write("out.png", result)
```

To render a MaterialX material without a scene, pass any `.mtlx` file. This one is in the repository's [`assets/materials`](https://github.com/joaovbs96/prism-rt/tree/main/assets/materials); the wheel does not include it:

```python
result = prism.preview_material("standard_surface_marble_solid.mtlx", samples=64, width=1280, height=1280)
prism.io.write("marble.png", result)
```

<figure markdown="span">
  ![A shaderball in white and blue marble on a numbered grid floor](../images/guides/python_marble.jpg){ loading=lazy width="320" }
  <figcaption markdown="span">`marble.png`: `standard_surface_marble_solid.mtlx` on the built-in shaderball, 1280 × 1280, 64 samples per pixel, on the CPU.
    <span data-k="Geometry">[Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), Chris Rydalch, USD Working Group assets, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Material">`standard_surface_marble_solid.mtlx`, [MaterialX project](https://github.com/AcademySoftwareFoundation/MaterialX), Apache License 2.0</span>
  </figcaption>
</figure>

See the [Python package](../python.md) and the [examples](python-examples.md).

## From source

[Build PrismRT](../building.md) first. Then, in the repository:

```powershell
. .\prism_env.ps1
build\RelWithDebInfo\PrismRT.exe --scene assets\scenes\CornellBox.usda --camera /World/Camera --spp 128 --output cornell.png
.\run_usdview.ps1 assets\scenes\CornellBox.usda --renderer PrismRT
```

```sh
. ./prism_env.sh
build-linux/PrismRT --scene assets/scenes/CornellBox.usda --camera /World/Camera --spp 128 --output cornell.png
./run_usdview.sh assets/scenes/CornellBox.usda --renderer PrismRT
```

On macOS, the build folder is `build-mac`.

## Sample scenes

The repository has these scenes in `assets/scenes`, and the packages in `bin/assets/scenes`. Each opens on its own and names its render camera and resolution in its render settings.

| Scene | Shows | Render |
| --- | --- | --- |
| `CornellBox.usda` | The Cornell box | `PrismRT --scene CornellBox.usda --camera /World/Camera --output cornell.png` |
| `InOneWeekend.usda` | A field of small spheres with glass, metal and matte ones | `PrismRT --scene InOneWeekend.usda --camera /World/Camera --output spheres.png` |
| `QuadTest.usda` | Five green quads under a sky | `PrismRT --scene QuadTest.usda --camera /World/Camera --output quads.png` |
| `BackdropToys.usda` | Three toys on the [studio backdrop](../backdrop.md) | `PrismRT --scene BackdropToys.usda --camera /World/Camera --output toys.png` |
| `BackdropWalls.usda` | Coloured walls on the backdrop, and the light they bounce onto it | `PrismRT --scene BackdropWalls.usda --camera /World/Camera --output walls.png` |
| `GlassMugOfBeads.usda` | A glass mug of gel beads: refraction and coloured absorption | `PrismRT --scene GlassMugOfBeads.usda --camera /World/Camera --output mug.png` |
| `ShaderballCarPaint.usda` | A red car paint on the Standard Shader Ball | `PrismRT --scene ShaderballCarPaint.usda --camera /standard_shader_ball_scene/camera --output shaderball.png` |
| `YarnSpiral.usda` | A ball of self-striping yarn seen into its centre: instanced hair curves and depth of field ([how it was made](https://github.com/joaovbs96/prism-rt/blob/main/assets/scenes/YarnSpiral/README.md)) | `PrismRT --scene YarnSpiral.usda --camera /World/Wide --output yarn.png` |

The licences are in [assets/ATTRIBUTION.md](https://github.com/joaovbs96/prism-rt/blob/main/assets/ATTRIBUTION.md).

## Next

- [Gallery](gallery.md)
- [Author a material](../materials_tutorial.md)
- [FAQ](faq.md)
