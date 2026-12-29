# Shadow catcher

A shadow catcher is a floor or wall that only shows the shadow that falls on it. Use it to put a rendered object on a photo or another image: render the object with its shadow on a transparent background, and lay the result over the picture.

USD has no standard way to mark one. PrismRT reads the primvar `primvars:prism:shadowCatcher`:

```usda
def Mesh "Floor"
{
    bool primvars:prism:shadowCatcher = true
    ...
}
```

or takes it from the command line, without a change to the file. In the sample scene `InOneWeekend.usda`, the ground is `/World/Geometry/Object_0`:

```
PrismRT --scene assets/scenes/InOneWeekend.usda --camera /World/Camera --shadow-catcher /World/Geometry/Object_0 --dome-camera-visibility false --output spheres.exr
```

Then lay the image over a photo of the same size, for example with OpenImageIO's `oiiotool`:

```
oiiotool spheres.exr photo.jpg --ch R,G,B,A=1 --colorconvert sRGB lin_rec709 --over --colorconvert lin_rec709 sRGB --ch R,G,B -o result.jpg
```

The EXR is linear, so the photo is made linear too before the two are combined. In Python, [example 24](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/24_shadow_catcher) does the same with NumPy.

These pictures are of another scene, with three toys on a floor:

<div class="pr-gallery" markdown>

<figure markdown="span">
  ![A red ball, a yellow ball and a blue cube float in a photo of a cobblestone road](images/guides/shadow_catcher_none.jpg){ loading=lazy }
  <figcaption markdown="span">**No floor**
    <span data-k="About">The objects have no contact with the road</span>
    <span data-k="Device">CPU, 256 samples per pixel, denoised</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![The same objects on a grey floor that hides the cobblestones](images/guides/shadow_catcher_floor.jpg){ loading=lazy }
  <figcaption markdown="span">**An ordinary floor**
    <span data-k="About">It hides the road</span>
    <span data-k="Device">CPU, 256 samples per pixel, denoised</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![The same objects with their shadows on the cobblestones](images/guides/shadow_catcher_catcher.jpg){ loading=lazy }
  <figcaption markdown="span">**The same floor as a shadow catcher**
    <span data-k="About">Only its shadow is left</span>
    <span data-k="Device">CPU, 256 samples per pixel, denoised</span>
  </figcaption>
</figure>

</div>

Photo: [Cobblestone Parish Road](https://polyhaven.com/a/cobblestone_parish_road) by Elvis Posa, Poly Haven, CC0.

## Mark an object

| Where | How |
| --- | --- |
| USD, in every front end | `bool primvars:prism:shadowCatcher = true` on a mesh, sphere, curves or implicit shape, or on a prim above it. The nearest value holds, so `false` lower down takes a part out |
| `PointInstancer` | One value on the instancer for all instances, or a `bool[]` with one value per instance and `interpolation = "vertex"` |
| Command line | `--shadow-catcher PRIMPATH`: the geometry at or under the prim. Repeat it for more prims |
| Python | `shadow_catcher=True` on an instance; `prism.usd.load(scene, source, shadow_catchers=["/World/Floor"])` |
| C++ | `InstanceDesc::shadowCatcher`; `usd::LoadOptions::shadowCatchers` |

The interpolation of an array on a `PointInstancer` belongs to the primvar's metadata. Without it, the prototypes below the instancer inherit the array and take its first value, and PrismRT warns:

```usda
def PointInstancer "Tiles"
{
    bool[] primvars:prism:shadowCatcher = [1, 0, 0] (
        interpolation = "vertex"
    )
    ...
}
```

In usdview, an edit of the primvar restarts the image. `--shadow-catcher` does not work on glTF and OBJ files: use a USD file that marks the object.

The shadows behind glass are in the alpha too ([Transparent background](hydra_settings.md#transparent-background)).

The image needs an alpha channel, so write an EXR or a PNG. `--output` has one with `--dome-camera-visibility false`, or when the scene has a shadow catcher and no dome. Python and C++ images always have one. A render product has one if its colour `RenderVar` is of type `color4f`.

## What it shows

Where the camera sees a shadow catcher, the object itself is invisible. The image shows what lies behind it, darkened by the shadow. Behind it can be other objects, a visible dome, or nothing:

| Behind the catcher | Image |
| --- | --- |
| Nothing, or a dome that is [hidden from the camera](hydra_settings.md#paths-prismpaths) | Black with the shadow in alpha: 0 without shadow, 1 where objects block all light. Where no light would arrive without them either, it is 0 |
| An object or a visible dome | Its colour times the light that is left |

The shadow is the direct light the catcher receives, divided by what it would receive with only the shadow catchers in the scene. All lights count: UsdLux lights, domes and emissive meshes, with their light and shadow linking. It is one grey number from 0 to 1, so a catcher only darkens: coloured light, light bounced from the objects and the bright spots under glass (caustics) do not show on it. The same holds for the alpha: laid over a photo, the image darkens the photo and never brightens or tints it. The material of the catcher has no influence on it, except for its cutouts, which stay holes.

- Shadow catchers cast no shadow on each other or on themselves. On other objects they cast shadows as usual.
- Reflections, refractions and bounced light see the ordinary object with its material: a chrome ball reflects the floor, and the floor's colour lights it. Only with a [transparent background](hydra_settings.md#transparent-background) does the camera see a shadow catcher behind glass too. Over a photo, give the catcher a material like the floor in the photo.
- Several catchers behind each other: the first one the camera meets gives the shadow, the others are skipped.
- Depth, normals, positions, ids and picking give the surface of the catcher. The light AOVs and the denoiser's albedo and normals give what lies behind it.
- The shadow comes from random light samples, like the rest of the image: few samples per pixel leave it grainy. At each point of a catcher, PrismRT takes a few light samples spread evenly over the lights, compares the light that arrives with the light that would arrive without the other objects, and now and then takes many more to correct the error of using few: the shadow is right on average, and more samples only remove noise. The [denoiser](denoising.md) also cleans the alpha.
- With the [studio backdrop](backdrop.md) on, shadow catchers are left out: the backdrop is the floor.

## Limits

- Light that other objects bounce to the catcher does not count, so the shadow is a little darker than on a real floor next to bright objects.
- Solid glass casts a full shadow.
- Next to an emissive mesh, the parts of the mesh that hide each other also count as shadow. This can leave a faint haze on the catcher.
- With more than 64 lights, the shadow can be too weak where the only light that reaches a place is much weaker than the others, and more samples hardly help. The same holds where each of hundreds of small emissive meshes, or of thousands of lights, reaches only a small part of the catcher.
- Volumes can shade a catcher, but cannot be one.
- The [caustic pass](hydra_settings.md#caustic-pass) is off in scenes with a shadow catcher, with a warning.
