# Curves and hair

PrismRT renders USD `BasisCurves` as round tubes, for hair, fur, grass, cables and yarn. It works on the CPU, Vulkan and Metal, in usdview, on the command line, and from C++ and Python.

<figure class="pr-compare" markdown="span">
  ![A ball of striped yarn around a hole, filling the picture](images/gallery/yarn_spiral.jpg){ loading=lazy data-label="Wide" }
  ![A close view of the hole, with single fibres](images/gallery/yarn_spiral_closeup.jpg){ loading=lazy data-label="CloseUp" }
  <figcaption markdown="span">Yarn made of instanced hair curves, with the MaterialX hair material: the cameras `Wide` and `CloseUp` of a [sample scene](site/quickstart.md#sample-scenes).
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/), copyright 2026 João Vítor Silva</span>
    <span data-k="Source">In the samples repository, `scenes/YarnSpiral` ([how it was made and credits](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/YarnSpiral/README.md))</span>
  </figcaption>
</figure>

## What is read from USD

| Attribute | Support |
| --- | --- |
| `type` | `linear` and `cubic` |
| `basis` (cubic) | `bezier`, `bspline`, `catmullRom` |
| `wrap` | `nonperiodic`, `periodic`, `pinned` |
| `curveVertexCounts`, `points`, `curveIndices` | Yes |
| `widths` | The diameter, in scene units. `constant`, `uniform`, `varying` or `vertex` |
| `primvars` | `constant`, `uniform`, `varying` and `vertex`. Materials read them with `geompropvalue` |
| Material binding | One material per prim |

Instances work: native instances and `PointInstancer`. So do light and shadow linking and motion blur of the transform.

**Widths.** Without widths, a curve is 1 scene unit wide, and the log says so. In a stage in metres that is very thick. Author `widths`, or change the default with `--default-curve-width`, `prism:geometry:defaultCurveWidth`, or `defaultCurveWidth` in C++ (`default_curve_width` in Python).

**Shape.** Cubic curves are traced as curves, not as straight pieces: they stay smooth at any distance. The CPU, Vulkan and Metal use the same method for it, the roving capsules of [Reshetov and Hart 2024](#papers). Linear segments longer than 100 times their radius are traced in up to 16 equal parts, for precision; the shape, the widths and the primvars stay the same.

**Curves that cannot be drawn.** A curve with a vertex count its basis does not allow, an invalid point or index, no width above 0, or points that all coincide is skipped with a message. If no curve of a prim can be drawn, the message names the prim and the reason, and the prim does not count as geometry.

**Memory and speed.** `--curve-acceleration`, `prism:geometry:curveAcceleration`, or `curveAcceleration` in C++ (`curve_acceleration` in Python) sets the acceleration structure of cubic curves. The curves keep their shape: the picture is the same up to rounding.

| Against `balanced` | `compact` | `balanced` (default) | `fast` |
| --- | --- | --- | --- |
| Memory on a GPU | About 0.6 times | 1 | About 1.8 times |
| Memory on the CPU | About 0.6 times | 1 | The same |
| Rays on a GPU | Slower | 1 | Faster |
| Rays on the CPU | Slower | 1 | The same |

With `balanced`, a cubic segment takes 0.5 to 0.6 KB, so ten million segments take 5 to 6 GB.

**Texture coordinates.** A material reads the `st` primvar when the curves have one. Else `u` runs along the curve and `v` around it.

## Materials

Any surface material works on curves. For hair, use MaterialX's `chiang_hair_bsdf`, the hair model of [Chiang et al. 2016](#papers). It describes light that is reflected at the surface of a hair, passes through it or is reflected inside it. PrismRT runs it with the hair BSDF of NVIDIA's MDL SDK. These nodes set it:

| Node | Gives | Paper |
| --- | --- | --- |
| `chiang_hair_roughness` | The three roughness inputs, from a longitudinal and an azimuthal roughness | [Chiang et al. 2016](#papers) |
| `deon_hair_absorption_from_melanin` | The absorption, from a melanin amount | [d'Eon et al. 2011](#papers) |
| `chiang_hair_absorption_from_color` | The absorption, from a colour | [Chiang et al. 2016](#papers) |

`cuticle_angle` is in [0, 1]; 0.5 is no tilt. The hair BSDF ignores `tint_R`, `tint_TT`, `tint_TRT` and `curve_direction`. On geometry other than curves, a hair material renders black, with a warning.

Curves without a material use `displayColor` and `displayOpacity`, as meshes do.

## Example

Save this as `hair.usda`:

```usda
#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 1
    upAxis = "Y"
)

def Xform "World"
{
    def Camera "Camera"
    {
        float focalLength = 50
        float horizontalAperture = 24
        float verticalAperture = 24
        double3 xformOp:translate = (0, 0, 3)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def DomeLight "Dome"
    {
        float inputs:intensity = 0.4
    }

    def DistantLight "Sun"
    {
        float inputs:intensity = 2
        bool inputs:normalize = true
        float3 xformOp:rotateXYZ = (-30, 40, 0)
        uniform token[] xformOpOrder = ["xformOp:rotateXYZ"]
    }

    def BasisCurves "Locks" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        uniform token type = "cubic"
        uniform token basis = "bspline"
        uniform token wrap = "pinned"
        int[] curveVertexCounts = [4, 4, 4]
        point3f[] points = [
            (-0.3, -0.5, 0), (-0.4, -0.1, 0), (-0.2, 0.2, 0), (-0.3, 0.5, 0),
            (0.0, -0.5, 0), (0.1, -0.1, 0), (-0.1, 0.2, 0), (0.0, 0.5, 0),
            (0.3, -0.5, 0), (0.2, -0.1, 0), (0.4, 0.2, 0), (0.3, 0.5, 0)]
        float[] widths = [0.06] (interpolation = "constant")
        rel material:binding = </World/Hair>
    }

    def Material "Hair"
    {
        token outputs:mtlx:surface.connect = </World/Hair/Surface.outputs:out>

        def Shader "Roughness"
        {
            uniform token info:id = "ND_chiang_hair_roughness"
            float inputs:longitudinal = 0.25
            float inputs:azimuthal = 0.4
            float2 outputs:roughness_R
            float2 outputs:roughness_TT
            float2 outputs:roughness_TRT
        }

        def Shader "Melanin"
        {
            uniform token info:id = "ND_deon_hair_absorption_from_melanin"
            float inputs:melanin_concentration = 0.6
            float3 outputs:absorption
        }

        def Shader "Bsdf"
        {
            uniform token info:id = "ND_chiang_hair_bsdf"
            float2 inputs:roughness_R.connect = </World/Hair/Roughness.outputs:roughness_R>
            float2 inputs:roughness_TT.connect = </World/Hair/Roughness.outputs:roughness_TT>
            float2 inputs:roughness_TRT.connect = </World/Hair/Roughness.outputs:roughness_TRT>
            float3 inputs:absorption_coefficient.connect = </World/Hair/Melanin.outputs:absorption>
            token outputs:out
        }

        def Shader "Surface"
        {
            uniform token info:id = "ND_surface"
            token inputs:bsdf.connect = </World/Hair/Bsdf.outputs:out>
            token outputs:out
        }
    }
}
```

Render it:

```sh
PrismRT --scene hair.usda --camera /World/Camera --width 512 --height 512 --output hair.png
```

From the PrismRT package, use `prism_render.bat` or `./prism_render.sh` in place of `PrismRT`.

<figure markdown="span">
  ![Three times the same three wavy locks: blond, brown and almost black](images/guides/hair_melanin.jpg){ loading=lazy }
  <figcaption markdown="span">The example with a `melanin_concentration` of 0.25, 0.6 (as above) and 2. The locks are thick, so that their shape is easy to see. Hair needs thousands of thin curves.
    <span data-k="Device">CPU, 512 samples per pixel</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
  </figcaption>
</figure>

For a full scene, open `bin/assets/scenes/YarnSpiral/YarnSpiral.usda` in the package ([sample scenes](site/quickstart.md#sample-scenes)).

In Python, curves come from arrays. Each entry of `counts` is one curve, and `widths` are diameters:

```python
import numpy as np
import prismrt as prism

r = prism.Renderer()
scene = r.create_scene()
points = np.array([[0, -0.5, 0], [0.1, -0.1, 0], [-0.1, 0.2, 0], [0, 0.5, 0]], np.float32)
curve = scene.add_curves(points, [4], basis="bspline", wrap="pinned",
                         widths=[0.06], widths_interpolation="constant")
scene.add_instance(curve, materials=[scene.add_material(diffuse=(0.6, 0.3, 0.1))])
scene.add_environment(color=(1, 1, 1))
camera = scene.add_camera(prism.Camera.look_at((0, 0, 3), (0, 0, 0), vertical_fov=30))
scene.commit()

session = r.create_session(scene, width=256, height=256, camera=camera, samples=64)
prism.io.write("curve.png", session.render(), r)
```

[Example 22](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/22_procedural_hair) grows 2000 thin curves from arrays. It uses a plain diffuse material, so they look like dry grass:

<figure markdown="span">
  ![A patch of thin straw-coloured blades on a grey ground](images/examples/python/22_procedural_hair/hair.png){ loading=lazy }
  <figcaption markdown="span">Example 22.
    <span data-k="Device">CPU, 256 samples per pixel</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
  </figcaption>
</figure>

In C++, fill a `CurvesDesc` and call `Scene::addCurves` ([C++ SDK](sdk.md#geometry)).

## Limits

- Curves are tubes. Ribbons (authored `normals`) also render as tubes, with a warning.
- `HermiteCurves` and `NurbsCurves` prims do not render.
- Curves are thin: a ray never enters them, so a glass or subsurface material has no inside.
- `GeomSubset` bindings on curves are not read.
- Time-sampled `points` give no motion blur. Instance transforms do.
- Emissive curves glow and light the scene by bounces only. They are not sampled as lights, so they are noisier than emissive meshes.

## Papers

- **Shape of cubic curves:** Alexander Reshetov, David Hart. [Modeling Hair Strands with Roving Capsules](https://doi.org/10.1145/3641519.3657450). SIGGRAPH 2024 Conference Papers. PrismRT's code is a changed version of the authors' [demonstration](https://github.com/areshetov/shadertoy_demo_of_rocaps).
- **Hair material:** Matt Jen-Yuan Chiang, Benedikt Bitterli, Chuck Tappan, Brent Burley. [A Practical and Controllable Hair and Fur Model for Production Path Tracing](https://doi.org/10.1111/cgf.12830). Computer Graphics Forum 35(2), 2016 ([project page](https://benedikt-bitterli.me/pchfm/)).
- **Hair colour from melanin:** Eugene d'Eon, Guillaume Francois, Martin Hill, Joe Letteri, Jean-Marie Aubry. [An Energy-Conserving Hair Reflectance Model](https://doi.org/10.1111/j.1467-8659.2011.01976.x). Computer Graphics Forum 30(4), 2011.
- **The model that Chiang et al. and d'Eon et al. build on:** Stephen R. Marschner, Henrik Wann Jensen, Mike Cammarano, Steve Worley, Pat Hanrahan. [Light Scattering from Human Hair Fibers](https://doi.org/10.1145/882262.882345). ACM Transactions on Graphics 22(3), 2003.
