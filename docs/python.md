# Python package

`prismrt` renders USD, glTF, OBJ and in-memory scenes from Python, with images as NumPy arrays. It has the same objects and defaults as the [C++ SDK](sdk.md); [Concepts](site/tutorials/concepts.md) introduces them.

## Install

```
pip install prismrt
```

The wheels need CPython 3.12 or newer on Windows x64, Linux x86_64 (glibc 2.28 or newer) or macOS 14 or newer on Apple silicon. NumPy is the only other Python package needed. The wheels render on Metal without more software. They compile their Metal shaders with SPIRV-Cross; Apple's converter is a [source-build option](metal_shader_paths.md).

To build the package yourself, see [Building the Python package](python_build.md).

### The `prismrt` command

The wheel also installs the `prismrt` command, the same command line as the `PrismRT` program of the packages. It takes the same options (`prismrt --help`) and writes the same images:

```
prismrt --scene scene.usda --camera /World/Camera --output out.png --device cpu --spp 16
```

It runs in the environment's Python, so it renders only on the devices and with the denoiser of the installed wheels.

## Preview a material

Render a MaterialX file on the built-in shaderball. This one is in the repository's [`assets/materials`](https://github.com/joaovbs96/prism-rt/tree/main/assets/materials); the wheel does not include it, but any `.mtlx` file works:

```python
import prismrt as prism

result = prism.preview_material("standard_surface_marble_solid.mtlx", samples=64, width=1280, height=1280)
prism.io.write("marble.png", result)
```

<figure markdown="span">
  ![A shaderball in white and blue marble on a numbered grid floor](images/guides/python_marble.jpg){ loading=lazy width="320" }
  <figcaption markdown="span">`marble.png`: `standard_surface_marble_solid.mtlx`, 1280 × 1280, 64 samples per pixel, on the CPU. Without `samples`, the preview uses up to 2048 per pixel and takes longer.
    <span data-k="Geometry">[Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), Chris Rydalch, USD Working Group assets, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Material">`standard_surface_marble_solid.mtlx`, [MaterialX project](https://github.com/AcademySoftwareFoundation/MaterialX), Apache License 2.0</span>
  </figcaption>
</figure>

[Preview a material](material_preview.md) lists the options.

## Render a scene on a studio backdrop

Render a USD, glTF or OBJ file on a studio backdrop, from a camera that frames it:

```python
result = prism.render_backdrop("robot.usd", "dark")
prism.io.write("robot.png", result)
```

`shape="wall"` puts a flat wall in a sharp corner behind the subject instead of the curve (default `"cyclorama"`). `light_bounce="neutral"` keeps the subject's colour off the backdrop ([Light bounce](backdrop.md#light-bounce)). `azimuth=` turns the backdrop about the up axis, in degrees; `facing=` (in `add_backdrop`) turns its open side to your camera first. `prism.add_backdrop(scene, ...)` adds the backdrop to a scene of your own. [Studio backdrop](backdrop.md) lists the options.

## A first render

This script builds a scene from arrays and needs no files. Later snippets reuse `r`, `scene`, `points`, `indices` and `uvs`.

```python
import numpy as np
import prismrt as prism

r = prism.Renderer()
scene = r.create_scene()

points = np.array([[-3, -3, 0], [3, -3, 0], [3, 3, 0], [-3, 3, 0]], np.float32)
indices = np.array([[0, 1, 2], [0, 2, 3]], np.int32)
uvs = np.array([[0, 0], [1, 0], [1, 1], [0, 1]], np.float32)

scene.add_material(diffuse=(0.5, 0.5, 0.5), name="grey")
scene.add_material(diffuse=(0.8, 0.2, 0.1), name="red")
scene.add_mesh(points, indices=indices, uvs=uvs, name="floor_mesh")
scene.add_instance("floor_mesh", materials=["grey"], name="floor")
scene.add_spheres(np.array([[0, 0, 0.5]], np.float32), np.array([0.5], np.float32), name="ball_shape")
scene.add_instance("ball_shape", materials=["red"], name="ball", prim_id=7)
scene.add_light("sphere", intensity=10, transform=prism.translate(1, -1, 3), name="lamp")
scene.add_environment(color=(0.25, 0.5, 0.75))
scene.add_camera(prism.Camera.look_at((0, -4, 2.5), (0, 0, 0.4), up=(0, 0, 1), vertical_fov=40), name="main")
scene.commit()                            # compiles materials, builds the acceleration structure

session = r.create_session(scene, device="cpu", width=1280, height=720, camera="main",
                           samples=64, adaptive_threshold=0.0, seed=1)
result = session.render()                 # blocks until all samples are done
prism.io.write("first.png", result)       # display-encoded colour
prism.io.write("first.exr", result)       # every AOV as a layer, linear floats
```

- `device` defaults to `PRISM_DEVICE`, else `"auto"`: the GPU if it can be used, else the CPU ([Devices](#devices)).
- `samples` defaults to 2048 with adaptive sampling. `adaptive_threshold=0.0` gives every pixel exactly `samples`.
- `prism.render(scene, "main", width=1280, height=720, samples=64)` commits, creates the session and renders in one call.
- `create_session` takes every render setting as a keyword. The [render settings](#render-settings) used most are below.

<figure markdown="span">
  ![A red ball on a grey floor under a blue sky](images/guides/python_first.jpg){ loading=lazy width="480" }
  <figcaption markdown="span">`first.png`, rendered on the CPU at 1024 samples per pixel; the script's 64 leave visible grain on the floor.</figcaption>
</figure>

### Render settings

`create_session` and `prism.render` take the fields of `prism.RenderSettings` as keywords, and `session.set_settings` changes them later. These are used most:

| Keyword | Default | Meaning |
| --- | --- | --- |
| `samples` | 2048 | The most samples per pixel |
| `adaptive_threshold` | 0.01 | The noise at which a pixel stops early; 0 gives every pixel all samples |
| `time_limit_seconds` | 0 | Stops the render after this time; 0 is no limit |
| `seed` | 0 | Another seed gives another noise pattern |
| `max_depth` | 32 | The longest path: 2 is direct light, 3 adds the first bounce |
| `max_volume_depth` | 1024 | Scattering events in volumes per path |
| `pixel_filter` | `"blackman_harris"` | `"box"` gives sharper, less smooth edges |
| `indirect_clamp` | 0 | Limits bright indirect light, against fireflies; 0 is off |
| `exposure` | 0 | Stops on top of the camera's exposure |
| `dome_camera_visibility` | `True` | `False` hides the domes from the camera, for a transparent background |

[Settings by front end](settings_reference.md) lists every setting with its Python name, and [Render settings](hydra_settings.md) explains them. `denoise`, `device`, `width`, `height`, `camera` and `aovs` are keywords of `create_session` itself.

## Images and AOVs

Request extra images with `aovs=`:

```python
session = r.create_session(scene, device="cpu", width=1280, height=720, camera="main",
                           aovs=["color", "albedo", "normal", "cameraDepth", "primId"],
                           samples=64, adaptive_threshold=0.0, seed=1)
result = session.render()

rgba = np.asarray(result.aovs["color"])                   # (720, 1280, 4) float32
srgb = np.asarray(result.to_display())                    # encoded as in the PNG, in [0, 1]
ball = np.asarray(result.aovs["primId"])[..., 0] == 7     # exact mask
depth = np.asarray(result.aovs["cameraDepth"])[..., 0]    # distance along the view axis
```

<figure class="pr-compare" markdown="span">
  ![Four images: colour, albedo, normal and depth](images/guides/python_aovs.jpg){ loading=lazy data-label="color, albedo, normal, cameraDepth" }
  ![The ball as a white mask on black](images/guides/python_aov_mask.jpg){ loading=lazy data-label="ball mask" }
  <figcaption markdown="span">The colour (`to_display()`), `albedo`, `normal` (as 0.5 + 0.5 n) and `cameraDepth` (near is light, misses black) at 1024 samples per pixel, and the `ball` mask from `primId`.</figcaption>
</figure>

- Arrays are `(height, width, channels)`, top row first. Ids are `int32`; everything else is `float32`.
- `np.asarray(image)`, `np.from_dlpack(image)` and `torch.from_dlpack(image)` share the memory. The NumPy view from `np.asarray` is read-only; the DLPack export carries no read-only flag, so copy a DLPack tensor (`.clone()`, `.copy()`) before writing to it. Use `.copy()` to modify the pixels. `prism.Image(array)` makes an image from an array.
- The colour is linear, in the working space (linear Rec.709 by default). Its alpha is the coverage: 0 where a ray leaves a scene without an environment, also [through glass](hydra_settings.md#transparent-background); the [glow of a volume](site/usd_support.md#volumes) stays in the colour there.
- `"depth"` is normalised device depth, close to 1 everywhere. For distances use `"cameraDepth"`, which is `+inf` on a miss.
- `primId` and `instanceId` hold the `prim_id=` and `instance_id=` of the instance, or -1.
- `denoise=True` with `"denoised"` in `aovs` adds a denoised colour. See [Denoising](denoising.md).
- AOVs are named by Hydra token or `prism.Aov` member. The [AOV table](sdk.md#images-and-aovs) lists them.

## Scene files

```python
loaded = prism.usd.load(scene, "shot.usda")     # cameras are named by prim path: "/World/Camera"
gltf = prism.gltf.load(scene, "model.glb")      # a mesh, "<name>.instance", materials and lights
prism.obj.load(scene, "model.obj")
scene.commit()
```

- `prism.gltf.load` takes `light_scale` and `variant`, as `--gltf-light-scale` and `--gltf-variant`. Its result lists the file's cameras in `cameras` (`name`, `index`, `desc`; not added to the scene). `prism.gltf.camera(gltf, "top", width, height)` picks one by name or index and gives it the image's aspect ratio, as `--camera` does: pass it as `create_session`'s `camera` or `SessionOptions.camera_desc`.
- `prism.gltf.load` and `prism.obj.load` open a file as the command line does: with the built-in loader, or with [a file format plugin of your own](gltf.md#loaders). The built-in loaders do not load OpenUSD (`create_scene` does when it can, for the texture of the default dome, unless `default_dome=False`). With both, the meshes placed once are one mesh in world space (`result.mesh`, prim id 0), and `result.meshes` and `result.instances` list everything the file added. If `prismrt.usd` cannot be imported, for example because another USD build is loaded, the built-in loader opens the file.
- `prism.environment_from_file(path, exposure=0)` is the command line's `--env FILE --env-exposure STOPS`, and `prism.constant_environment(color, exposure=0)` is `--env-color`. Add the result with `scene.add_environment(desc=...)`. The command line uses them in place of the file's domes: pass `domes=False` to `prism.usd.load` and `dome=False` to `add_backdrop`.
- File names are `str` or path objects and can have any characters. The names in the results and messages are `str`.

### USD

`prism.usd.load(scene, source)` loads geometry, materials, lights, domes and cameras.

| Argument | Default | Meaning |
| --- | --- | --- |
| `source` | | A file path or a `pxr` `Usd.Stage` |
| `time` | USD's default time | The time code to load |
| `shutter` | the cameras' shutters, with a numeric `time` | `(open, close)` time code offsets for motion blur |
| `binding_purposes`, `included_purposes` | `()` | Material binding and geometry purposes |
| `domes`, `cameras` | `True` | Load dome lights and cameras |
| `camera_shutters` | `True` | Read motion over the cameras' authored shutters (with a numeric `time`); `False` loads one instant |
| `material_overrides` | none | A mapping from a prim path to a material of the scene (a handle or its name) that replaces the bound material of the gprims at or under the path; the longest path wins |
| `shadow_catchers` | `()` | Prim paths whose geometry, at or under them, are [shadow catchers](shadow_catcher.md) |

`loaded.cameras` maps prim paths to cameras. `prism.usd.load_camera(source, path)` returns one camera's description.

To render a stage with unsaved edits, pass the stage. Import `pxr` first:

```python
from pxr import Usd
import prismrt as prism

stage = Usd.Stage.Open("shot.usda")
loaded = prism.usd.load(scene, stage, time=0)
```

- `prism.usd.load_cached(scene, id)` loads a stage of `UsdUtils.StageCache` by its id.

#### Render settings of a USD file

`prism.usd.load` never reads the stage's `UsdRenderSettings`: its camera, resolution, purposes and `prism:*` settings do not apply. `prism.usd.resolve_render_settings(source)` returns what the command line applies from the prim, to pass on:

```python
import prismrt as prism

file = prism.usd.resolve_render_settings("shot.usda")   # settings_prim="/Render/Final" picks another prim

renderer_options = prism.RendererOptions.from_environment()
file.apply_to(renderer_options)
renderer = prism.Renderer(renderer_options)

scene_options = prism.SceneOptions.from_environment()
file.apply_to(scene_options)
shot = renderer.create_scene(scene_options)
prism.usd.load(shot, "shot.usda", included_purposes=file.included_purposes,
               binding_purposes=file.material_binding_purposes)
shot.commit()

options = prism.SessionOptions.from_environment()
file.apply_to(options)          # device, render settings, denoising, resolution, data window
options.camera_desc = prism.usd.load_camera("shot.usda", file.view.camera)
session = renderer.create_session(shot, options, samples=64)   # your own values last
```

- The result has the prim's `view` (camera, resolution, data window), its raster `products` (output path and vars), `included_purposes`, `material_binding_purposes`, `rendering_color_space`, and one attribute per `prism:*` setting that applies to a render: `None` unless the prim authors it.
- To write the products as the command line does, render each product's view and pass the result to `prism.usd.write_product`:

```python
file = prism.usd.resolve_render_settings("shot.usda", output_directory="renders")
for product in file.products:
    options = prism.SessionOptions.from_environment()
    file.apply_to(options)
    options.camera_desc = prism.usd.load_camera("shot.usda", product.camera)
    options.width, options.height = product.width, product.height
    options.data_window = product.data_window
    options.pixel_aspect_ratio = product.pixel_aspect_ratio
    options.conform_policy = product.conform_policy
    options.aovs = list(dict.fromkeys(var.aov for var in product.vars if var.aov is not None))
    result = renderer.create_session(shot, options).render()
    warnings = prism.usd.write_product(product, result)   # renderer: the one that rendered it
```

- `write_product` writes a layer per var, in one part or a part per var (`product.multi_part`, `prism:output:exrMultiPart`), with the product's `oiio_attributes`; `material_aovs` adds material AOV layers (EXR). It returns the warnings, and raises `InvalidArgumentError` when none of the vars was rendered.
- `apply_to` writes the authored values into a `RendererOptions`, `SceneOptions`, `RenderSettings` or `SessionOptions` and leaves the rest alone. The command line applies the same values.
- Precedence is the command line's: your own values > the `RenderSettings` prim > the environment > the defaults.
- The backdrop settings (`backdrop`, `backdrop_shape`, `backdrop_light_bounce`, `backdrop_up_axis`, `backdrop_azimuth`) are `add_backdrop`'s keywords.
- A stage without a settings prim gives `settings_prim == ""`. A `settings_prim` that is not a `RenderSettings` prim, or an unusable setting value, raises `InvalidArgumentError`. Unknown attributes are listed in `warnings`, or raise with `strict=True`.
- `pxr` and `prismrt` must use the same OpenUSD build. Importing `prismrt.usd` raises `ImportError` otherwise.
- The wheel has no `pxr`, and its OpenUSD cannot share a process with another one, such as `usd-core`. With the wheel, load files. To pass a `Usd.Stage`, use `prismrt` from a [source build](python_build.md#use-from-the-build-tree) or a [release package](deployment.md).

#### Textures from numpy arrays (memtex)

memtex is a separate project of OpenUSD plugins; PrismRT does not include it, so install it yourself. With memtex, USD textures can also come from arrays. Publish them in the process that renders. The snippet passes a `Usd.Stage`, so it needs `prismrt` from a source build or a release package, not the wheel:

```python
from pxr import Sdf, Usd
import numpy as np
import memtex
import prismrt as prism

albedo = np.zeros((256, 256, 4), np.uint8)
albedo[..., 0] = 255
albedo[..., 3] = 255
memtex.publish("albedo.png", albedo, color_space="srgb_texture")

stage = Usd.Stage.Open("shot.usda")
texture = stage.GetPrimAtPath("/World/Mat/Texture")
texture.GetAttribute("inputs:file").Set(Sdf.AssetPath("memtex:/albedo.png"))
loaded = prism.usd.load(scene, stage)
```

See [In-memory textures](in_memory_textures.md).

## Scenes from arrays

| Call | Adds |
| --- | --- |
| `add_material(diffuse=...)`, `add_material(mtlx_file=...)`, `add_material(mtlx_string=...)` | A material |
| `add_mesh(points, indices=..., counts=..., uvs=...)` | A mesh prototype: triangles, or polygons with `counts` (vertices per face) |
| `add_spheres(centers, radii)` | A sphere prototype |
| `add_curves(points, counts, basis=..., wrap=..., widths=...)` | A curves prototype: `BasisCurves` as round tubes (`SceneOptions.curve_acceleration`: `"compact"`, `"balanced"` or `"fast"` trades memory for speed) |
| `add_instance(prototype, transform=..., materials=[...])` | A placement of a prototype |
| `add_light("rect", width=2, height=2, intensity=10, transform=...)` | A light |
| `add_environment(color=...)`, `add_environment(texture=...)` | A constant environment or a dome |
| `add_camera(prism.Camera.look_at(eye, target, vertical_fov=40))` | A camera |

- **Names.** Each call takes `name=` and returns a handle. Other calls accept either. Names are unique across all kinds: a material and an instance cannot both be `"floor"`.
- **Fields.** Keywords are the fields of the C++ descriptions in snake_case (`prism.LightDesc`, `prism.MeshDesc`). `add_material(diffuse=c)` and `emissive=c` are shortcuts: a Diffuse or Emissive material whose `color` field is `c`, so `update_material` takes `color=`. `desc=` takes a whole description. Enums accept strings, such as `"rect"` or `"face_varying"`. Progressive rendering is configured with a `prism.ProgressiveOptions`, passed as `create_session(progressive=prism.ProgressiveOptions(cpu_worker_priority="below"))` or set as `SessionOptions.progressive`.
- **Transforms.** Matrices are 4x4 in USD's layout: row vectors, translation in the last row, local to world. `prism.translate`, `scale`, `rotate`, `look_at` and `identity` return NumPy arrays. Combine them with `a @ b`.
- **Arrays.** C-contiguous arrays of an accepted type (`float32` or `float64` points, `int32` or `uint32` indices) are read at `commit()` without a Python-side copy. Other arrays are converted. Such an array is read at the first `commit()`, so changes made to it before then are used; after that commit, changes to it take effect only through `update_mesh_points` and another commit.
- **Volumes.** `add_volume("cloud.vdb", grid_name="density")` adds a volume prototype from an OpenVDB file, or from a NumPy array with `values=`. A `VolumeDesc` with several `fields` gives a material more than the density. Place it with `add_instance`. See [Volumes](volumes.md#from-python).
- **Light shaping.** `add_light(..., shaping=prism.LightShaping(cone_angle=30))` makes a spot light. Setting any shaping field turns shaping on; `active=False` turns it off.

<figure markdown="span">
  ![A procedural scene built from NumPy arrays](images/examples/python/02_scene_from_numpy/procedural.png){ loading=lazy width="480" }
  <figcaption markdown="span">The scene that [example 02](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/02_scene_from_numpy) builds from arrays. CPU, 1920 × 1080, not denoised.</figcaption>
</figure>

### Textures from arrays

```python
tiles = (np.indices((256, 256)) // 32).sum(axis=0) % 2
array = np.where(tiles[..., None], (230, 180, 30), (30, 60, 160)).astype(np.uint8)   # (256, 256, 3)
scene.set_image("checker", array, color_space="srgb_texture")
```

MaterialX image nodes whose `file` is `"checker"` then read the array. It has shape `(height, width)` or `(height, width, channels)`, 1 to 4 channels, type `float32`, `float16` or `uint8`, top row first.

- The pixels are copied. Materials that use the name recompile at the next commit.
- `color_space=` applies to nodes that name no colour space. The default is raw values.
- `associated_alpha=True` marks premultiplied colour.
- `scene.remove_image("checker")` removes the image.

For textures in a USD scene, see [In-memory textures](in_memory_textures.md).

<figure markdown="span">
  ![The red ball on a yellow and blue checkered floor](images/guides/python_texture_array.jpg){ loading=lazy width="480" }
  <figcaption markdown="span">A 256 × 256 `uint8` checker array as `"checker"`, read by an `image` node of a `standard_surface` material on the first render's `floor` (which needs its `uvs`). 1024 samples per pixel.</figcaption>
</figure>

### Motion

A list of `(time, value)` pairs is a time-sampled value. Transforms, mesh points, sphere centres and cameras accept it, and it blurs while the shutter is open. Open the shutter with the camera's `shutter`, or for a session with `create_session(shutter=prism.Shutter(open=-0.25, close=0.25))`. See [Motion blur](motion_blur.md).

<figure markdown="span">
  <video autoplay loop muted playsinline preload="metadata" width="480" height="160" poster="../images/animations/simulation_motion_blur.jpg" aria-label="Bouncing balls, sharp with the shutter closed on the left and blurred along their paths with the shutter open on the right"><source src="../images/animations/simulation_motion_blur.mp4" type="video/mp4"></video>
  <figcaption markdown="span">[Example 20](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/20_simulation_motion_blur), where a simulation gives time-sampled transforms: the shutter closed (left) and open (right). Not denoised.</figcaption>
</figure>

### Material AOVs

Declare material values as outputs and render them as images. [`bake.mtlx`](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/assets/bake.mtlx) and [`paint.mtlx`](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/assets/paint.mtlx) are in `examples/python/assets`. Both are standard surface materials, so the same input names serve for the floor and the ball:

```python
aov_scene = r.create_scene(material_outputs={"base_color": "base_color",         # a surface shader input
                                             "roughness": "specular_roughness"})  # for every material
# ... the first render's setup, on aov_scene; then the materials of the ball and the floor
ball = aov_scene.add_material(mtlx_file="paint.mtlx", name="paint")
aov_scene.set_materials("ball", [ball])
mat = aov_scene.add_material(mtlx_file="bake.mtlx", name="bake",
                             outputs={"normal_ts": "NG_bake/normalmap1/in"})  # a MaterialX element path
aov_scene.set_materials("floor", [mat])
aov_scene.commit()
session = r.create_session(aov_scene, device="cpu", width=1024, height=1024, camera="main", aovs=[],
                           material_aovs=["base_color", "roughness", "normal_ts"], samples=1)
result = session.render()
roughness = np.asarray(result.material_aovs["roughness"])   # (1024, 1024, 1) float32
prism.io.write("bake.exr", result, multi_part=True)
```

`prism.io.write(..., oiio_attributes={...})` sets OpenImageIO attributes of the file: int, float or str values. For example `{"compression": "dwaa:45"}` (EXR), `{"compression": "jpeg:90", "jpeg:subsampling": "4:4:4"}` (JPEG) or `{"png:compressionLevel": 6}`. 8-bit colour outputs are dithered by default; `{"oiio:dither": 0}` turns it off. Data layers are never dithered. Formats ignore the attributes they do not use. See [Product settings](hydra.md#product-settings) for the attributes per format.

- `outputs=` also takes a list of names, for which the source is the name.
- `r.create_scene(material_outputs=...)` declares outputs for every material that has the source, including USD, glTF and OBJ materials. A USD path names the NodeGraph, the shader and the input: `"NG/Mul/in2"`.
- Values are taken once, at the first hit of each pixel centre. Samples, exposure and denoising do not affect them.
- Misses and materials without the output give 0. An output that fails to compile gives NaN and a diagnostic.
- `aov_scene.material_outputs("bake")` returns the type, channel count and validity of each output. In a progressive session, read the AOVs with `session.material_aov(name)`.

<figure class="pr-compare" markdown="span">
  ![A glossy blue ball on a checkered floor, lit](images/guides/python_material_aov_beauty.jpg){ loading=lazy data-label="colour" }
  ![The checker colours, flat, and the ball's blue](images/guides/python_material_aov_base_color.jpg){ loading=lazy data-label="base_color" }
  ![Cloudy grey roughness on the floor, a uniform dark grey on the ball](images/guides/python_material_aov_roughness.jpg){ loading=lazy data-label="roughness" }
  <figcaption markdown="span">A lit render of the same view, and the `base_color` and `roughness` AOVs of the snippet. Both materials declare the outputs, so the ball shows its own flat colour and roughness. `base_color` is shown with a display gamma. CPU; the lit render has 1024 samples per pixel, the AOVs 1.</figcaption>
</figure>

## Edits, `params` and commits

Edits take effect at `scene.commit()`, which rebuilds only what they changed:

```python
scene.update_material("red", color=(0.1, 0.7, 0.2))
scene.set_transform("ball", prism.translate(0.5, 0, 0))
scene.commit()

params = scene.params                     # the same edits by name
params["lamp.intensity"] = 40
params["ball.transform"] = prism.translate(0, 0, 0)
params.update()                           # scene.commit()
```

- `params` keys are `<name>.<field>`, for objects added from Python. Reads return copies.
- `session.render()` raises `InvalidArgumentError` while edits are uncommitted. `allow_uncommitted=True` renders the last commit instead. `scene.pending_edits` tells you whether there are any.
- `commit()` raises `NotFoundError` when the texture of a dome or rect light is missing. Correct or remove it and commit again.
- A progressive session moves to a new commit by itself.
- Camera edits (`scene.update_camera`) need no commit.
- `scene.camera(name)` returns a description, which stores its transform as `(time, matrix)` samples. `prism.matrix_at(samples, time=None)` and `prism.Camera.transform(desc, time=None)` return one matrix.

<figure class="pr-compare" markdown="span">
  ![The USD scene before the edits](images/examples/python/09_usd_unsaved_edits/usd_before.png){ loading=lazy data-label="before" }
  ![The scene after the edits](images/examples/python/09_usd_unsaved_edits/usd_after.png){ loading=lazy data-label="after" }
  <figcaption markdown="span">Before and after an edit and a commit, from [example 09](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/09_usd_unsaved_edits). CPU, 1600 × 1600, not denoised.</figcaption>
</figure>

## Dictionaries

```python
small_scene = prism.Scene.from_dict(r, {
    "materials": {"red": {"diffuse": (0.8, 0.1, 0.1)}},
    "meshes": {"floor_mesh": {"points": points, "indices": indices}},
    "instances": {"floor": {"prototype": "floor_mesh", "materials": [{"ref": "red"}]}},
    "lights": [{"name": "key", "shape": "rect", "intensity": 10, "transform": prism.translate(0, 0, 3)}],
    "environments": {"sky": {"color": (0.05, 0.05, 0.05)}},
    "cameras": {"main": {"look_at": {"eye": (0, 0, 5), "target": (0, 0, 0), "vertical_fov": 40}}},
})
small_scene.commit()
```

The sections are `materials`, `meshes`, `spheres`, `curves`, `volumes`, `instances`, `lights`, `environments` and `cameras`; `options` holds the scene's options. The entries are the keywords of the `add_*` calls. A section is a dictionary by name, or a list of entries with `name`. References are names or `{"ref": name}`, in any order. Errors name the key path, such as `scene.instances['floor'].materials[0]`. `small_scene.to_dict()` returns the same form.

## Sessions, progress and cancellation

`render()` blocks. `start()` renders in the background, so the program can show previews, pick and edit:

```python
def on_progress(p: prism.ProgressInfo) -> bool:
    print(f"\r{p.phase:10} {p.fraction:6.1%} {p.samples:7.1f} spp", end="")
    return True                                      # False cancels

session = r.create_session(scene, camera="main", width=640, height=360, samples=1024)
with session:                                        # cancels and joins at the end of the block
    session.start(on_progress)
    while session.wait(0.1).state == prism.SessionState.Running:
        preview = np.asarray(session.aov("color"))   # the last finished pass
    pick = session.pick(320, 180)                    # what is under this pixel?
    print(pick.hit, pick.instance, pick.position)
```

- `render(on_progress, samples=..., seed=...)` takes a callback and overrides for one call. `set_settings(**fields)` changes them for the session.
- Only `start()` reads `ProgressiveOptions.cpu_reserved_threads` and `cpu_worker_priority`. `render()` uses every CPU thread that the renderer's `threads` allows.
- After a cancel, `render()` raises `CancelledError`. An exception in a callback cancels the work and is raised from `render`, `commit` or the next `wait`.
- Ctrl-C raises `KeyboardInterrupt`. It cancels `render` and `commit`; during `wait`, the render continues.
- All long calls release the GIL. Callbacks run on other threads.
- Running sessions are cancelled when the interpreter exits.

<figure class="pr-compare" markdown="span">
  ![An early, grainy pass](images/examples/python/05_progressive_preview/preview.png){ loading=lazy data-label="preview" }
  ![The finished render](images/examples/python/05_progressive_preview/final.png){ loading=lazy data-label="final" }
  <figcaption markdown="span">A preview read during `start()` and the final image, from [example 05](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/05_progressive_preview). CPU, 1920 × 1080, not denoised.</figcaption>
</figure>

## Devices

```python
session = r.create_session(scene, device="vulkan", allow_fallback=True)
print(session.device, session.device_note)
```

- `device` is `"auto"`, `"cpu"`, `"vulkan"` or `"metal"`. It wins over `PRISM_DEVICE`, also when it is `"auto"`; leave it out to use the variable.
- A named device that is missing raises `UnsupportedError`, unless `allow_fallback=True` selects the CPU. `"auto"` falls back with a warning, also when the only Vulkan device is a [software one](devices.md) such as lavapipe, which `"vulkan"` accepts. `allow_fallback=False` does not change that: to insist on a GPU, check `session.device.kind`. `session.device_note` gives the reason, also when a GPU device renders the current scene on the CPU because its shaders failed (the `prismrt` logger has the error, see [GPU shader failures](devices.md#gpu-shader-failures)).
- `r.prepare_device("vulkan")`, called before the scene loads, starts creating the device and returns at once. A GPU device then compiles shaders while the materials load, as the command line does. The next `create_session` with the same `device` takes it. Images are unchanged. Pass the session's render settings too, if they are not the defaults.
- `session.status().preparing` is true while the device prepares the scene or compiles a shader the passes need, the one of the light AOVs and the denoiser's guides included. The progress phase is then `device`, not `rendering`.
- `r.devices()` lists the available devices. `prism.Renderer(disable_vulkan=True)` keeps the process off a Vulkan GPU.

## Baking: the data mode

To read exact material values, turn off lighting, filtering and colour conversion:

| What | Python | CLI |
| --- | --- | --- |
| No colour conversion (default) | `prism.Renderer(working_space="lin_rec709")` | `--working-space lin_rec709` |
| No clamps (default) | `indirect_clamp`, `direct_clamp`, `sample_clamp` at 0 | `--max-indirect-radiance 0 --max-direct-radiance 0 --max-sample-radiance 0` |
| Fixed samples | `samples=N, adaptive_threshold=0` | `--spp N --adaptive-threshold 0` |
| Rays through pixel centres, no anti-aliasing or pixel filter | `pixel_sampling=prism.PixelSampling.Center` | `--pixel-centers true` |
| Full-resolution texture reads | `texture_filtering=prism.TextureFiltering.Bilinear` | `--texture-filtering bilinear` |
| The CPU's texture filter on the GPU (slower) | `gpu_texture_filter="reference"` | `--gpu-texture-filter reference` |
| Nearest texel | `filtertype` `closest` on the MaterialX image nodes: within about 2e-5 of the texel. For exact texels, see [UV layouts](#uv-layouts) | the same |
| Float output | `prism.io.write("bake.exr", result)` | `--output bake.exr` |
| One tile of the image | `data_window=prism.Window(x=0, y=0, width=512, height=512)` (pixels, top row first) | `--data-window x0,y0,x1,y1` (NDC, `0,0` is the bottom left) |

```python
UNLIT = """<?xml version="1.0"?>
<materialx version="1.39">
  <checkerboard name="checker1" type="color3"><input name="uvtiling" type="vector2" value="6, 6" /></checkerboard>
  <surface_unlit name="unlit" type="surfaceshader"><input name="emission_color" type="color3" nodename="checker1" /></surface_unlit>
  <surfacematerial name="bake_unlit" type="material"><input name="surfaceshader" type="surfaceshader" nodename="unlit" /></surfacematerial>
</materialx>"""

bake_renderer = prism.Renderer(working_space="lin_rec709")
bake_scene = bake_renderer.create_scene()
bake_scene.add_material(mtlx_string=UNLIT, name="bake_unlit")      # an unlit material: emission_color is the value
bake_scene.add_mesh(np.array([[0, 0, 0], [1, 0, 0], [1, 1, 0], [0, 1, 0]], np.float32),
                    indices=np.array([[0, 1, 2], [0, 2, 3]], np.int32),
                    uvs=np.array([[0, 0], [1, 0], [1, 1], [0, 1]], np.float32), name="quad")
bake_scene.add_instance("quad", materials=["bake_unlit"], name="quad_instance")
# an orthographic camera that sees exactly the unit quad (apertures are in tenths of a unit)
bake_scene.add_camera(prism.Camera.look_at((0.5, 0.5, 1), (0.5, 0.5, 0), up=(0, 1, 0), projection="orthographic",
                                           horizontal_aperture=10, vertical_aperture=10), name="bake")
bake_scene.commit()
session = bake_renderer.create_session(
    bake_scene, device="cpu", width=1280, height=1280, camera="bake", aovs=["color"],
    samples=1, adaptive_threshold=0.0,
    pixel_sampling=prism.PixelSampling.Center,
    texture_filtering=prism.TextureFiltering.Bilinear)
result = session.render()
prism.io.write("bake.exr", result)
```

`surface_unlit` shows the value to bake as its `emission_color`, without lighting. One sample is exact for an unlit material.

<div class="pr-gallery pr-gallery--small" markdown>

<figure markdown="span">
  ![A red and cream checkerboard](images/guides/python_bake_texture.jpg){ loading=lazy }
  <figcaption markdown="span">**`bake.exr`**
    <span data-k="About">The checkerboard of `bake.mtlx` in an unlit material like `bake_unlit`, baked through an unlit quad. CPU, 1280 × 1280, 1 sample per pixel</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A sphere with the checkerboard, in a photo studio](images/guides/python_bake_model.jpg){ loading=lazy }
  <figcaption markdown="span">**The material on a sphere**
    <span data-k="Device">CPU, 1024 samples per pixel</span>
    <span data-k="Environment">"Studio Small 08" from [Poly Haven](https://polyhaven.com/a/studio_small_08) (CC0)</span>
    <span data-k="About">`bake.mtlx` on a sphere</span>
  </figcaption>
</figure>

</div>

### UV layouts

A session with `uv_layout=` renders texels directly, without a camera. This one uses the first render's `scene`, with its floor as polygons:

```python
counts = np.array([3, 3], np.int32)      # the vertices of each face
mat = scene.add_material(mtlx_file="paint.mtlx", outputs=["base_color", "specular_roughness"])
scene.add_mesh(points, indices=indices, counts=counts, uvs=uvs, name="body")
inst = scene.add_instance("body", materials=[mat])
scene.commit()
plane = r.create_session(scene, device="cpu", width=2048, height=2048, aovs=["primvars:st"],
                         material_aovs=["base_color", "specular_roughness"],
                         uv_layout=prism.UvLayout(material=mat)).render()
mesh = r.create_session(scene, device="cpu", width=2048, height=2048, aovs=["P", "normal", "elementId"],
                        material_aovs=["base_color"], uv_layout=prism.UvLayout(instance=inst)).render()
covered = np.asarray(mesh.aovs["elementId"])[..., 0] >= 0
```

- `UvLayout(material=m)` evaluates the material on a flat UV plane.
- `UvLayout(instance=i)` evaluates the converted mesh (subdivided, displaced) laid out in its UVs. `uv_set="st1"` selects another primvar.
- Row 0 of the image is the top of the UV rectangle (`v` = `uv_max`).
- `uv_min=(1, 1), uv_max=(2, 2)` selects a UDIM tile (here 1012).
- Only geometric and material AOVs are available. Colour, light and camera AOVs, denoising and `start()` raise `InvalidArgumentError`.
- Texels that no triangle covers have `elementId` -1 and are not padded. Where islands overlap, the lowest triangle wins and `result.overlapped_texels` counts the texels.

For exact texels on the UV plane, bake at the image's own size with MaterialX's default `linear` filter and power-of-two sizes. At other sizes, and with `filtertype closest`, values can differ from the source texels by up to about 2e-5.

A bake that renders many small materials on Vulkan can run faster with `PRISM_VULKAN_CALLABLES=1`. For a few small unlit materials, use the CPU: it compiles no GPU programs.

## Self-test

`python -m prismrt.self_test [report file]` checks a machine and writes a report to attach to an issue ([Self-test](self_test.md)). From a program, `prismrt.self_test.run(report)` returns the exit code and the report's path.

## Errors and logging

| Exception | Also a |
|---|---|
| `prismrt.Error` (base class) | `RuntimeError` |
| `InvalidArgumentError` | `ValueError` |
| `InvalidHandleError` | `ValueError` |
| `NotFoundError` | `LookupError` |
| `UnsupportedError` | `NotImplementedError` |
| `DeviceLostError` | |
| `OutOfMemoryError` | `MemoryError` |
| `CancelledError` | |
| `InternalError` | |

- Some messages, mostly warnings, go to the Python logger `prismrt`, with a child logger per category (`prismrt.device`, `prismrt.volume`). `Renderer(log=callable)` sends `(level, category, message)` to a function. `log=False` bypasses the Python logger and writes the messages to standard error.
- Most messages about loading files, compiling materials and GPU devices go to standard output and standard error instead.
- `scene.diagnostics()` lists the problems of the last commit. A failed material renders magenta and gives an `Error` diagnostic; `commit()` does not raise unless the scene was created with `strict=True` (off by default).
- A missing `mtlx_file` is different: `add_material` accepts the name, and every `commit()` raises `NotFoundError` until you remove the material (`scene.remove("name")`) or the file exists.
- `create_scene(strict=True)` makes `commit()` raise `InvalidArgumentError` for a failed material or a missing texture. See [Strict mode](hydra_settings.md#strict-mode).

## Renderer options

`Renderer()` reads the environment (`OCIO`, `PRISM_*`). `Renderer(env=False)` starts from the built-in defaults. A keyword always overrides a variable.

| Keyword | Meaning |
| --- | --- |
| `working_space`, `color_config`, `display`, `view`, `untagged_colors` | [Colour management](color_management.md) |
| `media_units` | [Units of media](site/media_units.md): `"scene"` or `"auto"` |
| `compile_mode` | [How materials compile](hydra_settings.md#materials-prismmaterials): `"auto"`, `"class"` or `"shared"` |
| `sss_fallback` | Render subsurface scattering as diffuse |
| `materialx_libraries` | The MaterialX library directory |
| `disable_vulkan` | Keep the process off the Vulkan device |
| `threads` | CPU threads for rendering and loading |
| `log`, `log_level` | [Logging](#errors-and-logging) |
| `cache`, `cache_directory` | `cache=False` turns the [caches](caches.md) off; `cache_directory` moves them |
| `cache_budget_gb`, `shader_cache_budget_gb`, `session_cache_gb`, `cache_max_age_days`, `shader_cache_max_age_days`, `cache_recent_use_hours`, `cache_min_free_gb` | [Cache limits](caches.md), for the whole process |

Other `RendererOptions` fields have no keyword. Set them on an options object and pass it: `o = prism.RendererOptions.from_environment(); o.materials.materialx_repairs = "-thin-walled"; prism.Renderer(o)`.

These keywords belong to the renderer. The settings of a render are keywords of `create_session` ([Render settings](#render-settings)).

`prism.defaults()` returns the built-in defaults, which are the command line's. `prism.environment_defaults()` returns the defaults the `PRISM_*` variables give the option structures (the C++ `EnvironmentDefaults()`). With the same settings, Python and command-line images are identical.

| Function | Does |
| --- | --- |
| `prism.clear_cache(kind=None)` | Removes `"textures"`, `"materials"`, `"shaders"` or every cache |
| `prism.trim_cache()` | Applies the cache limits now |
| `prism.cache_info()` | Returns sizes, limits and running users |
| `prism.release_cache()` | Ends this process's use of the caches (also done at exit) |
| `prism.default_cache_directory()` | Returns the default location |
| `prism.__version__`, `prism.build_info()` | The version; the version with the commit, devices and dependency versions |

Several renderers can exist in one process.

Do not fork a process that has rendered: a child made with `multiprocessing`'s `fork` method crashes when it renders, and a child made with `os.fork()` hangs when it exits. Use the `spawn` start method, or call `prism.release_cache()` just before the fork.

## Scene options

Keywords of `r.create_scene()`:

| Keyword | Default | Meaning |
| --- | --- | --- |
| `strict` | `False` | `commit()` raises an error for a failed material or a missing texture |
| `default_dome` | `True` | Lights a scene without lights with a default dome; `False` leaves it black |
| `material_outputs` | none | [Material AOVs](#material-aovs) for every material |
| `meters_per_unit` | 0 (the file's) | Metres per scene unit, for `auto` [media units](site/media_units.md) |

The subdivision and displacement settings are scene options too ([C++ SDK](sdk.md)).

## Known limitations

- The wheel's OpenUSD also reads `PXR_PLUGINPATH_NAME`. Unset it if it names plugins of another OpenUSD build.
- The wheels do not support free-threaded Python.
- On Windows, `import pxr` and `import prismrt` before PySide6, which ships an older C++ runtime. Otherwise `import prismrt` raises `ImportError`; `PRISM_SKIP_RUNTIME_CHECK=1` skips the check.
- On Windows, a long install path can exceed the 260-character limit. `import prismrt` then raises `ImportError`. Use a shorter folder or [enable long paths](deployment.md#path-length).
- On Windows, a stage that `pxr` opens (`Usd.Stage.Open`) does not find the `.mtlx` files it references in a folder with non-ASCII characters. Pass the file name to `prism.usd.load` instead: PrismRT then opens the stage.

## Next

The [Python examples](site/python-examples.md) cover turntables, parameter sweeps, datasets, relighting and motion blur.
