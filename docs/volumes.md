# Volumes

PrismRT renders OpenVDB volumes: clouds, fog, smoke and fire. This page shows how to set one up. The [USD support page](site/usd_support.md) has the full rules.

<figure markdown="span">
  ![A valley between two walls of cloud in the evening sun](images/gallery/cloud.jpg){ loading=lazy }
  <figcaption markdown="span">Clouds from OpenVDB files with a MaterialX volume material, in the light of a low sun and a dome: the camera `Inside` of the [sample scene](site/quickstart.md#sample-scenes) `bin/assets/scenes/Cloud/Cloud.usda` in the package.
    <span data-k="Author">PrismRT; created with AI assistance and reviewed and edited by the author</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/), copyright 2026 João Vítor Silva</span>
    <span data-k="Source">[`Cloud`](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/Cloud/README.md) in the samples repository</span>
  </figcaption>
</figure>

Fog or coloured glass inside a closed mesh does not need a volume: use a [material](site/usd_support.md#media).

## What you need

| | |
| --- | --- |
| Scene | A USD `Volume` prim with `OpenVDBAsset` fields |
| Files | `.vdb` files on disk (not inside a `.usdz`) |
| Grids | Scalar grids of `float`, `half` or `double` values. No level sets and no vector grids |
| Devices | CPU, Vulkan and Metal ([tested systems](site/get-started/install.md#tested-systems)) |
| Build | The packages and wheels read OpenVDB files. A source build needs `PRISM_ENABLE_OPENVDB=ON`; without it PrismRT warns and leaves volumes out |
| Front ends | usdview and other Hydra hosts, the command line, C++ and Python |

## Fields and density

Each `field:<name>` relationship of the `Volume` names a field. `filePath` names the file, relative to the USD layer. `fieldName` names the grid in the file; when empty, PrismRT reads the first scalar grid.

Without a material, only the `density` field renders. The extinction is the density per scene unit (per metre with auto [media units](site/media_units.md)). The volume scatters all of it (albedo 1), equally in every direction.

The [OpenVDB site](https://www.openvdb.org/download/) has sample files. Take a cloud, smoke or fire, not a level set, and name it `cloud.vdb`. Save this small scene beside it as `cloud.usda`:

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
        double3 xformOp:translate = (0, 0, 6)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def DomeLight "Dome"
    {
        color3f inputs:color = (0.03, 0.06, 0.15)
    }

    def DistantLight "Sun"
    {
        float inputs:intensity = 4
        bool inputs:normalize = true
        float3 xformOp:rotateXYZ = (-35, 40, 0)
        uniform token[] xformOpOrder = ["xformOp:rotateXYZ"]
    }

    def Volume "Cloud"
    {
        rel field:density = </World/Cloud/density>

        def OpenVDBAsset "density"
        {
            asset filePath = @./cloud.vdb@
            token fieldName = "density"
        }
    }
}
```

```sh
PrismRT --scene cloud.usda --camera /World/Camera --output cloud.png
```

From the PrismRT package, use `prism_render.bat` or `./prism_render.sh` in place of `PrismRT`.

### Frame your grid

Grids come in every size, from less than one unit to hundreds. If the image shows only the sky, the grid is outside the view, tiny in it, or too thin. If it shows only flat fog, the camera may be inside the grid.

Blender, Houdini and OpenVDB's own `vdb_print -l` show the voxel size and the box of voxels of a grid. The box times the voxel size is its size in scene units. Then do one of these:

- **Move the camera.** The image is as wide as the grid at the distance *width × `focalLength` / `horizontalAperture`*. The camera above has USD's defaults, 50 and 20.955, so the distance is 2.4 times the width, plus some margin. It looks down -Z from 6 units away, which suits a grid about 2 units wide around the origin. A grid need not lie around the origin: point the camera at the middle of its box.
- **Scale the volume.** Keep the camera, and place the grid with the transform of the `Volume`. This one brings a grid 100 units wide, with its middle at (0, 50, 0), to 2 units around the origin:

```usda
    def Volume "Cloud"
    {
        float3 xformOp:scale = (0.02, 0.02, 0.02)
        double3 xformOp:translate = (0, -50, 0)
        uniform token[] xformOpOrder = ["xformOp:scale", "xformOp:translate"]
        # fields as before
    }
```

The density stays the same per scene unit, so a volume scaled to a tenth is ten times thinner. A material can multiply the density.

## Materials

A MaterialX `volumematerial` sets the look. Bind it to the `Volume`, through the `outputs:mtlx:volume` terminal. Its `geompropvalue` nodes read fields by name: `geomprop = "density"` reads `field:density`.

This material scatters a bluish colour, scaled by the density, forward:

```usda
    def Material "Smoke"
    {
        token outputs:mtlx:volume.connect = </World/Smoke/Volume.outputs:out>

        def Shader "Density"
        {
            uniform token info:id = "ND_geompropvalue_float"
            string inputs:geomprop = "density"
            float outputs:out
        }

        def Shader "Scattering"
        {
            uniform token info:id = "ND_multiply_vector3FA"
            float3 inputs:in1 = (0.6, 0.9, 1.5)
            float inputs:in2.connect = </World/Smoke/Density.outputs:out>
            float3 outputs:out
        }

        def Shader "Vdf"
        {
            uniform token info:id = "ND_anisotropic_vdf"
            float3 inputs:scattering.connect = </World/Smoke/Scattering.outputs:out>
            float inputs:anisotropy = 0.4
            token outputs:out
        }

        def Shader "Volume"
        {
            uniform token info:id = "ND_volume"
            token inputs:vdf.connect = </World/Smoke/Vdf.outputs:out>
            token outputs:out
        }
    }
```

Put it inside `World`, and add the binding to the volume:

```usda
    def Volume "Cloud" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding = </World/Smoke>
        # fields as before
    }
```

For fire, add a `uniform_edf` to the `edf` input of `volume`, with a colour multiplied by a temperature or flame field. Emission is light per unit distance, and it is not multiplied by the density.

A material that needs more than PrismRT supports gives a warning, and the volume renders as the default volume. [Volumes in the USD page](site/usd_support.md#volumes) lists what a material can read.

## Settings

| Setting | Default | What it does |
| --- | --- | --- |
| `prism:paths:maxVolumeDepth` (`--max-volume-depth`) | 1024 | Scattering events per path in volumes, 0 to 1024. 0 only darkens what is behind; 1 is single scattering. `maxDepth` does not limit them |

In C++ the field is `RenderSettings::maxVolumeDepth`, in Python `max_volume_depth`. Dense white clouds need many events: a low value makes them darker:

<figure class="pr-compare" markdown="span">
  ![A ball of fog, dark grey](images/guides/volume_depth_1.jpg){ loading=lazy data-label="1" }
  ![The same ball, light grey](images/guides/volume_depth_16.jpg){ loading=lazy data-label="16" }
  ![The same ball, almost white](images/guides/volume_depth_1024.jpg){ loading=lazy data-label="1024" }
  <figcaption markdown="span">One ball of fog with `maxVolumeDepth` 1, 16 and 1024 (the default). It is the grid of the [Python example](#from-python), denser and white, with a distant light added.
    <span data-k="Device">CPU, 256 samples per pixel</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
  </figcaption>
</figure>

## From Python

`add_volume` takes an OpenVDB file, or a NumPy array of shape (z, y, x):

```python
import numpy as np
import prismrt as prism

r = prism.Renderer()
if not r.capabilities().volumes:
    raise SystemExit("this build reads no volume grids")
scene = r.create_scene()

z, y, x = np.mgrid[-1:1:32j, -1:1:32j, -1:1:32j]
density = np.clip(1 - np.sqrt(x * x + y * y + z * z), 0, 1).astype(np.float32)
# Voxel (i, j, k) sits at (i, j, k); this maps the grid onto a cube of side 2.
step = 2 / 31
index_to_object = [[step, 0, 0, 0], [0, step, 0, 0], [0, 0, step, 0], [-1, -1, -1, 1]]
volume = scene.add_volume(values=density, index_to_object=index_to_object,
                          extinction=(8, 8, 8), albedo=(0.8, 0.5, 0.2))
scene.add_instance(volume)
scene.add_environment(color=(0.8, 0.9, 1.0))
camera = scene.add_camera(prism.Camera.look_at((0, 0, 4), (0, 0, 0), vertical_fov=35))
scene.commit()

session = r.create_session(scene, width=256, height=256, camera=camera, samples=64)
prism.io.write("sphere.png", session.render(), r)
```

<figure markdown="span">
  ![A soft orange-brown ball, dense in the middle, in front of a pale blue background](images/guides/volume_python.jpg){ loading=lazy width="400" }
  <figcaption markdown="span">The example's picture, rendered here at 512 × 512 with 512 samples per pixel, on the CPU.
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
  </figcaption>
</figure>

For a file, use `scene.add_volume("cloud.vdb", grid_name="density")`. [Example 23](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/23_volumes) builds patchy fog from noise and lights it through slats.

## Limits

- Not read: fields the material does not use, instanced volumes, `fieldIndex` above 0, and animation inside the shutter. Each gives a warning.
- One extinction can depend on one float field, and the emission on one float field.
- Emission lights the scene only where paths reach the volume. It is not sampled as a light.
- Editing a volume, its field or its material in a Hydra host rebuilds the scene.
- On a GPU the grids stay in its memory, at most 4 GB together. A larger scene renders on the CPU with a message, or stops with it when you asked for the GPU device.
- Very long paths can reach an internal limit. PrismRT then warns, and the image is darker where it happened.
- Volumes are for objects in the scene. There is no scene-wide atmosphere.
