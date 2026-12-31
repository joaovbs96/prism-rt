# Quickstart

Render a first image with a package, with Python, or from a source build.

## From a package

[Download PrismRT](get-started/install.md#download) for your system and extract it. On Windows, extract it to a [short folder](get-started/install.md#keep-the-path-short). On macOS, first run `xattr -dr com.apple.quarantine prismrt-<version>`.

In the `prismrt-<version>` folder on Windows:

```powershell
.\prism_render.bat
```

On Linux and macOS:

```sh
./prism_render.sh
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

Open a scene in usdview, with PrismRT already selected (on Windows, `.\usdview.bat scene.usda`):

```sh
./usdview.sh scene.usda
```

For a simpler window, use [PrismRT Viewer](../viewer.md), which is a preview and a download of its own.

See the [command line](cli.md) and [usdview and Hydra](../hydra.md).

## From pip

```
pip install prismrt
```

This script needs no files. It writes a red ball under a blue sky to `ball.png`:

```python
import prismrt as prism

renderer = prism.Renderer()
scene = renderer.create_scene()
scene.add_material(diffuse=(0.8, 0.2, 0.1), name="red")
scene.add_spheres([[0, 0, 0]], [1.0], name="ball_shape")
scene.add_instance("ball_shape", materials=["red"], name="ball")
scene.add_environment(color=(0.25, 0.5, 0.75))
scene.add_light("sphere", intensity=40, transform=prism.translate(3, -3, 4), name="lamp")
scene.add_camera(prism.Camera.look_at((0, -5, 1), (0, 0, 0), up=(0, 0, 1), vertical_fov=40), name="main")
result = prism.render(scene, "main", width=640, height=360, samples=64)
prism.io.write("ball.png", result)
```

To render a USD file of your own, load it and name its camera:

```python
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

The packages have these scenes in `bin/assets/scenes`, each in a folder of its own with its files, a description and its licence. They come from the [prism-rt-samples](https://github.com/joaovbs96/prism-rt-samples) repository, and the [sample scenes page](samples.md) has more pictures and a download of each. This repository keeps copies of CornellBox, InOneWeekend and QuadTest in `assets/scenes`. Each scene opens on its own and names its render camera and resolution in its render settings. In the folder of the package on Windows:

```powershell
.\prism_render.bat --scene bin\assets\scenes\BackdropToys\BackdropToys.usda --camera /World/Camera --output toys.png
```

On Linux and macOS:

```sh
./prism_render.sh --scene bin/assets/scenes/BackdropToys/BackdropToys.usda --camera /World/Camera --output toys.png
```

| | Scene | Shows | Camera |
| --- | --- | --- | --- |
| ![Strands of striped yarn around a hole](../images/samples/YarnSpiral.jpg){ width="120" loading=lazy } | [YarnSpiral](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/YarnSpiral/README.md) | A ball of self-striping yarn seen into its centre: instanced hair curves and depth of field | `/World/Wide` |
| ![Pink evening clouds around a valley](../images/samples/Cloud.jpg){ width="120" loading=lazy } | [Cloud](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/Cloud/README.md) | A valley between two walls of cloud in the evening sun: [OpenVDB volumes](../volumes.md) | `/World/Inside` |
| ![A glass mug of orange beads on a dark table](../images/samples/GlassMugOfBeads.jpg){ width="120" loading=lazy } | [GlassMugOfBeads](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/GlassMugOfBeads/README.md) | A glass mug of gel beads: refraction and coloured absorption | `/World/Camera` |
| ![White dandelion seed heads before green grass](../images/samples/Dandelions.jpg){ width="120" loading=lazy } | [Dandelions](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/Dandelions/README.md) | A hill full of dandelion seed heads in low sun: hair curves in instances of instances | `/World/Main` |
| ![Many small coloured spheres around a large metal and a glass one](../images/samples/InOneWeekend.jpg){ width="120" loading=lazy } | [InOneWeekend](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/InOneWeekend/README.md) | A field of small spheres with glass, metal and matte ones | `/World/Camera` |
| ![A box with a green and a red wall, two grey blocks and a ceiling light](../images/samples/CornellBox.jpg){ width="120" loading=lazy } | [CornellBox](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/CornellBox/README.md) | The Cornell box | `/World/Camera` |
| ![A red ball, a yellow ball and a blue cube on a white backdrop](../images/samples/BackdropToys.jpg){ width="120" loading=lazy } | [BackdropToys](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/BackdropToys/README.md) | Three toys on the [studio backdrop](../backdrop.md) | `/World/Camera` |
| ![A yellow, a red and a green wall on a grey backdrop](../images/samples/BackdropWalls.jpg){ width="120" loading=lazy } | [BackdropWalls](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/BackdropWalls/README.md) | Coloured walls on the backdrop, and the light they bounce onto it | `/World/Camera` |
| ![Five green squares under a pale sky](../images/samples/QuadTest.jpg){ width="120" loading=lazy } | [QuadTest](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/QuadTest/README.md) | Five green quads under a sky | `/World/Camera` |

The packages also have a material in `bin/assets/materials`, in a folder of its own like the scenes. Render it on the built-in [shaderball](../material_preview.md):

```sh
./prism_render.sh --material bin/assets/materials/open_pbr_car_paint/open_pbr_car_paint.mtlx --output paint.png
```

| | Material | Shows |
| --- | --- | --- |
| ![A shaderball with a red metallic paint](../images/samples/open_pbr_car_paint.jpg){ width="120" loading=lazy } | [open_pbr_car_paint](https://github.com/joaovbs96/prism-rt-samples/blob/main/materials/open_pbr_car_paint/README.md) | A red car paint with flakes and a clear coat: OpenPBR without textures |

The scenes and the material are under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). The credits of each are in the `LICENSE.md` of its folder.

## Next

- [Gallery](gallery.md)
- [Author a material](../materials_tutorial.md)
- [FAQ](faq.md)
