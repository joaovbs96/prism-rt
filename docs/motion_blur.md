# Motion blur

PrismRT blurs moving objects, lights and cameras over the camera's shutter, on every device.

```
PrismRT --scene motion.usda --camera /World/Camera --time 1 --shutter -0.5,0.5 --output blur.png
```

Motion blur needs three things:

- **A frame time.** On the command line this is `--time`. Without it, the scene is read at USD's default time code and nothing blurs, even with an open shutter.
- **An open shutter.** USD's default shutter is closed.
- **Something that moves.**

## The shutter

The shutter is an interval of time codes around the frame time. `-0.5` to `0.5` is one time code, centred on the frame.

| Where | How |
| --- | --- |
| USD camera | `double shutter:open = -0.5` and `double shutter:close = 0.5` |
| Command line | `--shutter OPEN,CLOSE` replaces the camera's |
| C++ and Python | `CameraDesc::shutter`, or `RenderSettings::shutter` for cameras without one |
| USD loader in C++ and Python | `LoadOptions::shutter`, `prism.usd.load(..., shutter=(open, close))`: the interval in which motion is read |

To turn motion blur off, use `--motion-blur false` on the command line, `prism:geometry:motionBlur` in Hydra, or USD's `disableMotionBlur` on the render settings or product.

<figure class="pr-compare" markdown="span">
  ![A box with a short blur](images/guides/motion_shutter_025.jpg){ loading=lazy data-label="-0.125,0.125" }
  ![The box blurred over a longer path](images/guides/motion_shutter_1.jpg){ loading=lazy data-label="-0.5,0.5" }
  ![The box blurred across most of the image](images/guides/motion_shutter_2.jpg){ loading=lazy data-label="-1,1" }
  <figcaption markdown="span">A quarter, one and two time codes of shutter: the box moves 3 units per time code. -0.5,0.5 is the camera's shutter in the example. The `motion.usda` example below, at frame 1, on the CPU.</figcaption>
</figure>

## What blurs

| Motion | Source |
| --- | --- |
| Camera | Time samples of its transform |
| Objects | Time samples of the transform of a prim or its parents |
| Deforming meshes | Time samples of `points`, also for subdivision surfaces and displaced meshes |
| Velocities | `velocities` and `accelerations`, scaled by `motion:blurScale`. They take precedence over time samples |
| Point instancers | Time samples, velocities and angular velocities |
| Skeletons | UsdSkel animation: the points, and the authored normals except in Hydra |
| Lights and emissive meshes | Their transform or deformation, and that of the instances they lie in |

These stay at the frame time: the deformation of curves, domes, other light attributes such as colour, and the camera's lens. `BasisCurves` blur with their transforms; when their points or `velocities` move them over the shutter, PrismRT warns once. glTF and OBJ files have no motion.

<figure class="pr-compare" markdown="span">
  ![A wobbling teapot, sharp](images/guides/motion_sharp.jpg){ loading=lazy data-label="No shutter" }
  ![The same teapot blurred by its deformation](images/guides/motion_blur.jpg){ loading=lazy data-label="Shutter -2 to 2" }
  <figcaption markdown="span">A deforming mesh (point time samples) at frame 24, without a shutter and with `--shutter -2,2`.
    <span data-k="Device">Vulkan, 256 samples per pixel, denoised</span>
    <span data-k="Author">USD Working Group</span>
    <span data-k="Licence">Apache 2.0</span>
    <span data-k="Source">The animated teapot of the USD Working Group's [assets](https://github.com/usd-wg/assets)</span>
    <span data-k="About">On a studio backdrop</span>
  </figcaption>
</figure>


## Example

A box that moves across the image. Save it as `motion.usda`:

```usda
#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Y"
    timeCodesPerSecond = 24
)

def Xform "World"
{
    def Camera "Camera"
    {
        double shutter:open = -0.5
        double shutter:close = 0.5
        double3 xformOp:translate = (0, 0, 8)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Cube "Box"
    {
        double size = 1
        double3 xformOp:translate.timeSamples = {
            0: (-3, 0, 0),
            2: (3, 0, 0),
        }
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}
```

```
PrismRT --scene motion.usda --camera /World/Camera --time 1 --spp 256 --output blur.png
```

In Python:

```python
import prismrt as prism

r = prism.Renderer()
scene = r.create_scene()
prism.usd.load(scene, "motion.usda", time=1, shutter=(-0.5, 0.5))
scene.commit()
session = r.create_session(scene, camera="/World/Camera", width=640, height=360, samples=256)
prism.io.write("blur.png", session.render())
```

In usdview, the camera's shutter and the current time apply. The `prism:geometry:motionBlur` setting (**Hydra Settings**) turns the blur off.

## Motion from C++ and Python

Pass a list of time samples where a transform, mesh points or sphere centres are expected: `Sampled<>` in C++, `(time, value)` pairs in Python. [Example 20](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/20_simulation_motion_blur) renders a simulation this way.

- Times are in time codes from the frame time, sorted and distinct.
- Every sample of a mesh must have the same number of points.
- `MeshDesc::normalSamples` (`normal_samples` in Python) gives the normals at the times of the points. Without it, `normals` hold at every time.
- Velocities are per second and use `SceneOptions::timeCodesPerSecond`.

## Limitations

- Motion is approximated by at most 8 straight steps over the shutter.
- On Vulkan and Metal, all pixels of a pass share one time. With few samples, a fast object shows as separate copies. They merge as samples accumulate.
- Depth, normal, position, id and material AOVs are not blurred. They show one instant.
- The denoiser does not know about motion.
- [Volumes](site/usd_support.md#volumes) are not blurred. One that moves while the shutter is open renders at the frame time, with a warning.
- [UV layouts](sdk.md#uv-layouts-for-baking) do not support an open shutter.
