# Studio backdrop

Put any scene on a studio backdrop: a floor that curves up into a back wall (or meets it in a sharp corner, with `--backdrop-shape wall`), sized from the scene's bounds, with its own lights and a camera that frames the subject.

```
PrismRT --scene robot.usd --backdrop light --output robot.png
```

```python
import prismrt as prism

result = prism.render_backdrop("robot.usd", "light")
prism.io.write("robot.png", result)
```

Both give the same image. USD, glTF and OBJ files work.

## Styles

| Style | Backdrop | Lights |
| --- | --- | --- |
| `light` | Light grey | A grey dome and a cool key light from the side away from the camera |
| `dark` | Charcoal | A dim warm dome and a warm key light from the camera's side |
| `none` | | The default: no backdrop |

The backdrop is a matte surface. The key light is a square soft box above the front of the subject. Both looks are built in: no image files are needed.

While the backdrop is on, only its own lights light the scene. The scene's lights and domes are not used. On the command line, `--env` or `--env-color` replaces the backdrop's dome. Emissive surfaces still glow. The scene's [shadow catchers](shadow_catcher.md) are left out and do not count for its bounds: the backdrop takes their place.

## Shapes

| Shape | Backdrop |
| --- | --- |
| `cyclorama` | The default: the floor curves up into the wall |
| `wall` | The same floor and a flat vertical wall behind the subject, in a sharp 90 degree corner |

The wall stands where the cyclorama's curve starts on the floor, a fixed gap behind the subject's bounds that follows from their size. There is no setting for this distance. The floor, material, lights, camera, orientation and units are the same for both shapes.

## Light bounce

The subject's surfaces bounce light to the backdrop, in their own colour: a red model tints the floor and the wall next to it. `--backdrop-light-bounce neutral` takes that colour out:

| Light bounce | Backdrop |
| --- | --- |
| `color` | The default, and physically correct: bounced light has the colour of the surfaces it comes from |
| `neutral` | The backdrop is as bright as with `color`, in the colour it has without the subject, so its shadows and contact areas stay neutral |

`neutral` is not physically correct. It is for product and catalogue pictures, where the background should show the shape of the shadow and no colour of the model. It changes only the backdrop's own pixels, also through cut-outs: the subject looks the same, so a mirror or solid glass still shows the backdrop with that colour. The colour of light that passes through the subject, such as coloured glass, goes too; light from emissive parts of the subject keeps its colour. On a GPU, the first start of a scene with `neutral` takes longer, because its shaders are compiled then.

In each row, the third picture is the difference of the other two, made four times stronger: only the backdrop changes, the objects do not.

<div class="pr-gallery" markdown>

<figure markdown="span">
  ![A green, a red and a yellow wall on a light grey backdrop, which takes on their colours next to them](images/guides/backdrop_walls_color.jpg){ loading=lazy }
  <figcaption markdown="span">**`color`**
    <span data-k="About">The default light bounce</span>
    <span data-k="Device">Vulkan, 4096 samples per pixel, not denoised</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A green, a red and a yellow wall on the same backdrop, which stays grey](images/guides/backdrop_walls_neutral.jpg){ loading=lazy }
  <figcaption markdown="span">**`neutral`**
    <span data-k="About">The same scene with `--backdrop-light-bounce neutral`</span>
    <span data-k="Device">Vulkan, 4096 samples per pixel, not denoised</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![Black objects and a mostly black backdrop, with colours next to the walls](images/guides/backdrop_walls_difference.jpg){ loading=lazy }
  <figcaption markdown="span">**Difference, four times stronger**
    <span data-k="About">How far apart the first two pictures are in red, green and blue, times 4</span>
    <span data-k="Device">Vulkan, 4096 samples per pixel, not denoised</span>
  </figcaption>
</figure>

</div>

<div class="pr-gallery" markdown>

<figure markdown="span">
  ![A red ball, a yellow ball and a blue cube on a light grey backdrop, which takes on their colours next to them](images/guides/backdrop_toys_color.jpg){ loading=lazy }
  <figcaption markdown="span">**`color`**
    <span data-k="About">The default light bounce</span>
    <span data-k="Device">Vulkan, 4096 samples per pixel, not denoised</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A red ball, a yellow ball and a blue cube on the same backdrop, which stays grey](images/guides/backdrop_toys_neutral.jpg){ loading=lazy }
  <figcaption markdown="span">**`neutral`**
    <span data-k="About">The same scene with `--backdrop-light-bounce neutral`</span>
    <span data-k="Device">Vulkan, 4096 samples per pixel, not denoised</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![Black objects and a mostly black backdrop, with colours next to the toys](images/guides/backdrop_toys_difference.jpg){ loading=lazy }
  <figcaption markdown="span">**Difference, four times stronger**
    <span data-k="About">How far apart the first two pictures are in red, green and blue, times 4</span>
    <span data-k="Device">Vulkan, 4096 samples per pixel, not denoised</span>
  </figcaption>
</figure>

</div>

The scenes are the [sample scenes](site/samples.md) [BackdropWalls](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/BackdropWalls/README.md) and [BackdropToys](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/BackdropToys/README.md). In the folder of BackdropWalls, these commands make the pictures of the first row, the last one the difference, with OpenImageIO's `oiiotool`:

```
PrismRT --scene BackdropWalls.usda --camera /World/Camera --backdrop light --spp 4096 --adaptive-threshold 0 --denoise none --output color.png
PrismRT --scene BackdropWalls.usda --camera /World/Camera --backdrop light --backdrop-light-bounce neutral --spp 4096 --adaptive-threshold 0 --denoise none --output neutral.png
oiiotool color.png neutral.png --absdiff --mulc 4 -o difference.png
```

## Options

| Command line | Hydra setting | Python | Meaning |
| --- | --- | --- | --- |
| `--backdrop STYLE` | `prism:geometry:backdrop` | `style` | `none`, `light` or `dark`. Default `none`, or `PRISM_BACKDROP` |
| `--backdrop-shape SHAPE` | `prism:geometry:backdropShape` | `shape` | `cyclorama` or `wall`. Default `cyclorama` |
| `--backdrop-light-bounce BOUNCE` | `prism:geometry:backdropLightBounce` | `light_bounce` | `color` or `neutral` ([Light bounce](#light-bounce)). Default `color` |
| `--backdrop-up-axis y\|z` | `prism:geometry:backdropUpAxis` | `up_axis` | The scene's up axis. Default: the USD stage's `upAxis`; `y` for glTF and OBJ |
| `--backdrop-azimuth DEGREES` | `prism:geometry:backdropAzimuth` | `azimuth` | Turns the backdrop, its key light and its camera about the up axis, counter-clockwise seen from above. Default 0: the wall is at -Z, or at +Y when Z is up; with a camera of your own, it counts from the side that faces that camera (see [Camera](#camera)) |
| `--backdrop-bounds X0,Y0,Z0,X1,Y1,Z1` | | `bounds` | The subject's world bounds. Default: the bounds of the scene's visible geometry, volumes left out |
| `--width`, `--height` | | `width`, `height` | The camera frames the subject for this aspect ratio. Python's default is 768x512 |
| `--env`, `--env-color` | | | Keep these instead of the backdrop's dome |

On the command line, the precedence is the option, then the RenderSettings prim's `prism:geometry:backdrop`, then `PRISM_BACKDROP`. `--backdrop-shape` takes the option, then `prism:geometry:backdropShape`, then the default, and `--backdrop-light-bounce` does the same with `prism:geometry:backdropLightBounce`.

## Camera

Without `--camera` or `--camera-position`, the command line renders from the backdrop's camera: in front of the subject, a little to the side and above, with a 50 mm lens. The camera of the RenderSettings and its products are not used, and a message says so.

With `--camera` or `--camera-position`, that camera renders the backdrop, and the backdrop faces it. Of the four quarter turns about the up axis, the backdrop takes the one whose open side is nearest the camera's direction from the subject, so the wall is always behind the subject, never between the camera and it. A scene whose camera looks along +Z (Y up) gets the half turn. The azimuth then turns the backdrop further, from that quarter turn: `--backdrop-azimuth 20` with a camera on the +X side puts the wall 20 degrees from straight behind the subject.

In usdview and other Hydra hosts, the backdrop renders from the viewer's camera and faces it in the same way. Orbiting the camera past a diagonal of the subject turns the backdrop a quarter turn; moving it within a quarter does not rebuild anything. Use the up axis of the stage: the prismUsdview extension sets it from the stage, and other hosts pass `prism:geometry:backdropUpAxis`. Without it, Hydra assumes Y up.

## Bounds

The bounds hold the visible meshes, spheres and curves of `default` and `render` purpose, at the frame time. Instanced meshes count with the box of their points, and curves with their control points and the widest radius of the prim (the default curve width's when it has no widths). Subdivision and displacement are not applied. With an azimuth, the corners of these world bounds are measured along the turned backdrop, so the floor and margins still fit; the box is then a little larger than the subject.

Volumes are not measured: the box of a grid also holds the thin haze and the margin around what shows of it. A scene of volumes alone needs the subject's bounds (`--backdrop-bounds`, or `bounds` in Python). Hydra has no setting for them, so such a stage gets no backdrop there.

A large ground plane or sky sphere makes the bounds large and the subject small. Give the subject's bounds instead:

```
PrismRT --scene street.usd --backdrop dark --backdrop-bounds -1,0,-1,1,2,1 --output car.png
```

The backdrop is built once, for the bounds at load time. In Hydra it follows the scene: when geometry moves, the backdrop and its lights move with it.

## In a scene of your own

Python:

```python
renderer = prism.Renderer()
scene = renderer.create_scene()
prism.gltf.load(scene, "robot.glb")
backdrop = prism.add_backdrop(scene, "dark", aspect_ratio=16 / 9)
scene.commit()
session = renderer.create_session(scene, camera="backdrop.camera", width=1280, height=720)
image = session.render()
prism.remove_backdrop(scene, backdrop)  # the scene's own lights come back
```

`prism.scene_bounds(scene)` gives the bounds. With a camera of your own, pass its position as `facing=(x, y, z)`: the backdrop turns its open side to it, as on the command line. `add_backdrop` names the backdrop's objects `backdrop`, `backdrop.instance`, `backdrop.material`, `backdrop.key`, `backdrop.dome` and `backdrop.camera`.

C++ (`prism/backdrop.h`, in `prism.dll`):

```cpp
prism::gltf::Load(scene, "robot.glb");
prism::BackdropOptions options;
options.style = prism::BackdropStyle::Dark;
options.aspectRatio = 16.0 / 9.0;
options.azimuth = 30.0;  // degrees about the up axis
options.shape = prism::BackdropShape::Wall;  // default: Cyclorama
options.lightBounce = prism::BackdropLightBounce::Neutral;  // default: Color
// With a camera of your own: face it (the quarter turn towards it, then the azimuth).
// options.facing = std::array<double, 3>{0.0, 1.5, -8.0};
const prism::Backdrop backdrop = prism::AddBackdrop(scene, options);
const prism::CameraId camera = scene.addCamera(backdrop.camera);
scene.commit();
```

For USD files, `prism::usd::LoadWithBackdrop` (`prism/usd.h`) loads the stage without its domes and uses its up axis. `prism::RemoveBackdrop` takes the backdrop away, and `prism::SceneBounds` gives the bounds.

## Errors

| Problem | Command line | Python and C++ |
| --- | --- | --- |
| An unknown style, shape, light bounce or axis | Error, exit status 1 | `InvalidArgumentError` (Hydra: a warning, and the previous value stays) |
| The scene has no visible geometry (volumes do not count) | Error, exit status 1 | `InvalidArgumentError` |
| `--backdrop` with `--material` | Error, exit status 1 | |
| A second backdrop in one scene | | `InvalidArgumentError` |
