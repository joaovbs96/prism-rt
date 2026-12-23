# USD

What PrismRT reads from a USD scene, on the command line, in Hydra hosts, and from C++ and Python. Every device supports the same features, except that the GPU devices read 2D textures only (see [Material support](materials/support.md#limitations)).

## Geometry

| Feature | Support | Notes |
| --- | --- | --- |
| Meshes | Yes | Any polygons, with `holeIndices`, `orientation` and authored normals |
| Subdivision surfaces | Yes | Catmull-Clark; the level and limits are [settings](../hydra_settings.md#geometry-prismgeometry) |
| GeomSubsets | Yes | Material bindings per subset |
| Implicit shapes | Yes | Spheres are exact; cubes, cylinders, cones, capsules and planes become meshes |
| `doubleSided` | Off by default | Every mesh is two-sided unless `prism:geometry:honorDoubleSided` is on |
| Displacement | Yes | Applied when the scene loads, and in Hydra again when an edit changes it. The materials of GeomSubsets displace their own faces: next to a material without displacement the shared edge stays in place, and between two with it the edge moves by the mean of both |
| Primvars | Yes | All interpolations. Materials read them with `geompropvalue` |
| Texture coordinates | Yes | Any number of sets, by name |
| Tangents | Partial | Computed from the UVs and averaged over the faces around a vertex; authored tangents are not read |
| Curves | Partial | `BasisCurves`: linear and cubic (Bezier, B-spline, Catmull-Rom), every wrap, widths of every interpolation, primvars. They render as round tubes on every device, with MaterialX hair BSDFs (`chiang_hair_bsdf`). Ribbons (authored normals) render as tubes; Hermite and `NurbsCurves` are skipped. Without widths a curve is 1 scene unit wide (`prism:geometry:defaultCurveWidth`). Animated points are not motion-blurred |
| Points | No | |
| Volumes (`UsdVol`, OpenVDB) | No | Fog and smoke inside a closed mesh work as a [material](#media) |

## Instancing

| Feature | Support | Notes |
| --- | --- | --- |
| Native instances | Yes | With their own bindings, visibility and purpose |
| `PointInstancer` | Yes | Nested, with `invisibleIds`, `inactiveIds`, velocities and primvars per instance |

## Cameras

| Feature | Support | Notes |
| --- | --- | --- |
| Perspective and orthographic | Yes | |
| Depth of field | Yes | `focusDistance`, `fStop`, `focalLength` |
| Exposure | Yes | `exposure`, `exposure:fStop`, `:iso`, `:time`, `:responsivity` |
| Shutter | Yes | See [Motion blur](../motion_blur.md) |

<figure class="pr-compare" markdown="span">
  ![Chess pieces, all sharp](../images/guides/camera_dof_pinhole.jpg){ loading=lazy width="1600" height="1000" data-label="fStop 0" }
  ![The same view with the queen sharp and the rest blurred](../images/guides/camera_dof_f4.jpg){ loading=lazy width="1600" height="1000" data-label="fStop 4" }
  <figcaption markdown="span">Depth of field from the USD camera: a 50 mm lens with `fStop` 0 (off) and 4, `focusDistance` on the white queen, in a stage in centimetres.
    <span data-k="Device">Vulkan, 512 samples per pixel, denoised</span>
    <span data-k="Author">USD Working Group, Academy Software Foundation</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Source">"The Open Chess Set" from the USD Working Group [assets](https://github.com/usd-wg/assets)</span>
    <span data-k="Environment">"Studio Small 09" from [Poly Haven](https://polyhaven.com/a/studio_small_09) (CC0)</span>
  </figcaption>
</figure>

## Lights

| Feature | Support | Notes |
| --- | --- | --- |
| Sphere, rect, disk, cylinder, distant | Yes | `treatAsPoint` makes point lights |
| Dome | Yes | Lat-long textures. `DomeLight_1`'s `poleAxis` is ignored: the pole is always +Y |
| Rect light textures | Yes | Upright when seen from the lit side |
| Shaping: cone, focus, IES | Yes | Not for distant and dome lights. See [Light shaping](#light-shaping) |
| Colour temperature | Yes | Also for domes |
| `diffuse` and `specular` multipliers | Yes | |
| Colour space of `inputs:color` and textures | Yes | `colorSpace` metadata or `UsdColorSpaceAPI` |
| Visible to the camera | Yes | `bool cameraVisibility` on the light; default false. Domes use [their own setting](../hydra_settings.md#paths-prismpaths) |
| Light and shadow linking | Yes | Up to 32 light and 32 shadow collections |
| Lights in instances | Yes | Once per visible instance; a dome once. See [Lights in instances](#lights-in-instances) |
| Emissive geometry | Yes | Lights the scene and is sampled as a light |
| Portal lights, `MeshLightAPI`, light filters | No | |

### Lights in instances

A light in a `PointInstancer` prototype or in a native instance lights the scene once per visible instance, from where the instance places it, and moves with it. An instance with scale 0 counts as hidden.

- A dome light in a prototype lights the scene once, turned as where it is authored or else as in its first visible instance. With several instances, PrismRT logs a warning.
- A distant light in a prototype lights the whole scene once per instance: a model placed 100 times makes it 100 times brighter.
- All instances of a light share its link collections. A collection of a light in a prototype that names a prim of that prototype names it in every instance: when a lamp's light excludes the lamp's shade, it lights none of the lamps' shades. A collection that names a `PointInstancer` applies to its instances wherever the prototypes are.
- Every ray tests every light, so render time grows with their number; above 1,000 lights PrismRT logs a warning, and a scene with more than 8,000 renders on the CPU by default ([Devices](../devices.md#time-limits)). Emissive geometry does not have this cost.

### Default dome

A scene with no lights, no dome light and no emissive geometry gets a default dome:

- on the command line, in C++ and in Python, a dome with USD's default dome texture. `--default-dome false` (C++ `SceneOptions::defaultDome`, Python `default_dome=False`) leaves the scene black;
- standalone tools (the command line, the SDK and Python) add the default dome to unlit scenes; inside a host application (and in `prism_hydra_render`, which acts as one), the host's default-light setting decides, and the dome is applied to every scene;
- in usdview, usdview's own default dome light, which PrismRT's usdview plugin (`prismUsdview`) turns on. **Lights > Enable Default Dome Light** turns it off. As with every Hydra renderer, the light is applied to every scene: it adds to the scene's lights and dome lights, and emissive geometry does not turn it off, because you asked for the light.

The command line, the SDK and Python add their dome on their own, so they skip it when the scene has emissive geometry, and log a warning that names the emissive materials. Pass `--env`, `--env-color` or a dome light to light such a scene.

<figure class="pr-compare" markdown="span">
  ![The tea set under a small sphere light: sharp shadows](../images/guides/usd_light_sphere.jpg){ loading=lazy data-label="SphereLight" }
  ![Under a rect light: softer shadows](../images/guides/usd_light_rect.jpg){ loading=lazy data-label="RectLight" }
  ![Under a disk light](../images/guides/usd_light_disk.jpg){ loading=lazy data-label="DiskLight" }
  ![Under a long cylinder light above: stretched shadows](../images/guides/usd_light_cylinder.jpg){ loading=lazy data-label="CylinderLight" }
  ![Under a distant light: parallel, sharp shadows](../images/guides/usd_light_distant.jpg){ loading=lazy data-label="DistantLight" }
  <figcaption markdown="span">One light of each type, with `normalize` on: the size changes the shadows, not the power. For the distant light, `normalize` makes the intensity the irradiance; without it, the intensity is a radiance spread over the light's small angle, and the light is very dim.
    <span data-k="Device">CPU, denoised</span>
    <span data-k="Author">Poly Haven</span>
    <span data-k="Licence">CC0</span>
    <span data-k="Source">"Tea Set 01" from [Poly Haven](https://polyhaven.com/a/tea_set_01)</span>
    <span data-k="About">On a generated backdrop</span>
  </figcaption>
</figure>

<figure class="pr-compare" markdown="span">
  ![The tea set lit by a 2700 K light](../images/guides/usd_temp_2700.jpg){ loading=lazy data-label="2700 K" }
  ![The tea set lit by a 4000 K light](../images/guides/usd_temp_4000.jpg){ loading=lazy data-label="4000 K" }
  ![The tea set lit by a 6500 K light](../images/guides/usd_temp_6500.jpg){ loading=lazy data-label="6500 K" }
  ![The tea set lit by a 10000 K light](../images/guides/usd_temp_10000.jpg){ loading=lazy data-label="10000 K" }
  <figcaption markdown="span">One sphere light with `enableColorTemperature` at 2700, 4000, 6500 and 10000 K.
    <span data-k="Device">CPU, denoised</span>
    <span data-k="Author">Poly Haven</span>
    <span data-k="Licence">CC0</span>
    <span data-k="Source">"Tea Set 01" from [Poly Haven](https://polyhaven.com/a/tea_set_01)</span>
    <span data-k="About">On a generated backdrop</span>
  </figcaption>
</figure>

<figure class="pr-compare" markdown="span">
  ![Three grey spheres, all lit red by a sphere light, with red light on the floor and wall](../images/guides/light_link_unlinked.jpg){ loading=lazy width="1600" height="1000" data-label="No link" }
  ![Only the middle sphere is lit red](../images/guides/light_link_linked.jpg){ loading=lazy width="1600" height="1000" data-label="Linked to the middle sphere" }
  <figcaption markdown="span">A red `SphereLight` with `collection:lightLink:includeRoot = 0` and `includes` set to the middle sphere lights only that sphere. The floor still picks up the red light that the sphere reflects. Vulkan, denoised.</figcaption>
</figure>

### Light shaping

The inputs of `UsdLuxShapingAPI` multiply the light's emission. The angle theta is measured from the light's local -Z axis.

| Input | Effect |
| --- | --- |
| `shaping:cone:angle`, `shaping:cone:softness` | No light beyond the angle; softness makes a smooth edge inside it. 180 degrees or more is no cone |
| `shaping:focus`, `shaping:focusTint` | Multiplies by `lerp(focusTint, 1, cos(theta)^focus)` |
| `shaping:ies:file` | The light distribution of an IES file (LM-63) |
| `shaping:ies:angleScale` | Scales the angles of the profile |
| `shaping:ies:normalize` | Keeps the light's total power |

Applying `ShapingAPI` without values also applies USD's default cone of 90 degrees. IES files of type A and B are read as type C, with a warning. With a missing or invalid file, the light renders without the profile.

<figure markdown="span">
  ![Four pools of light on a wall above a lime green teapot: a hard cone, a soft cone, a focused lobe and a ring from an IES file](../images/guides/light_shaping.jpg){ loading=lazy width="1600" height="900" }
  <figcaption markdown="span">Four shaped sphere lights on a wall: a 10 degree cone, the same cone with softness 0.8, focus 90, and an IES profile with a ring.
    <span data-k="Device">Vulkan, denoised</span>
    <span data-k="Author">USD Working Group</span>
    <span data-k="Licence">CC0</span>
    <span data-k="Source">The teapot of the USD Working Group's [assets](https://github.com/usd-wg/assets)</span>
    <span data-k="About">Coloured by its `displayColor`</span>
  </figcaption>
</figure>

## Materials

| Feature | Support | Notes |
| --- | --- | --- |
| MaterialX | Yes | From the `mtlx` render context or a `.mtlx` file. See [Material support](materials/support.md) |
| `UsdPreviewSurface` | Yes | Used when there is no MaterialX network |
| MDL files | No | |
| Bindings | Yes | Also with `materialBindingPurposes` |
| Textures | Yes | The [formats](#file-formats) our OpenImageIO build reads, UDIM, `usdz`, and [in-memory textures](../in_memory_textures.md) |
| Opacity | Yes | As coverage (cutouts) |
| Subsurface scattering | Yes | |
| No material | Yes | Uses `displayColor` and `displayOpacity`. A material that fails is magenta |

### Media

Subsurface scattering, coloured glass and fog in a closed mesh come from the material. Their lengths follow [Units of media](media_units.md). Volume prims and scene-wide atmosphere are not supported.

<figure class="pr-compare" markdown="span">
  ![A statue of a horse filled with white fog](../images/guides/media_horse_fog.jpg){ loading=lazy width="1280" height="800" data-label="fog" }
  ![The statue in amber glass](../images/guides/media_horse_glass.jpg){ loading=lazy width="1280" height="800" data-label="coloured glass" }
  ![The statue in wax, with subsurface scattering](../images/guides/media_horse_sss.jpg){ loading=lazy width="1280" height="800" data-label="subsurface scattering" }
  <figcaption markdown="span">The same statue with three OpenPBR materials: fog (`transmission_scatter`, with no surface reflection), amber glass (`transmission_color` and `transmission_depth`) and wax (`subsurface_weight`). Lengths in centimetres, read with `--media-units auto`.
    <span data-k="Device">Vulkan, 512 samples per pixel, denoised</span>
    <span data-k="Author">Poly Haven</span>
    <span data-k="Licence">CC0</span>
    <span data-k="Source">"Horse Statue 01" from [Poly Haven](https://polyhaven.com/a/horse_statue_01)</span>
    <span data-k="About">On a generated backdrop</span>
  </figcaption>
</figure>

## Motion

| Feature | Support | Notes |
| --- | --- | --- |
| Time samples | Yes | `--time` on the command line |
| Motion blur | Yes | Except the deformation of curves. See [Motion blur](../motion_blur.md) |
| UsdSkel skinning | Yes | Linear blend skinning |
| UsdSkel blend shapes | Hydra only | The command line, C++ and Python skip them; the command line warns |

## Composition, purpose and render settings

| Feature | Support | Notes |
| --- | --- | --- |
| Layers, references, payloads, variants, `usdz` | Yes | |
| Visibility | Yes | |
| Purposes | Yes | `default` and `render`, unless `includedPurposes` says otherwise |
| `RenderSettings`, `RenderProduct`, `RenderVar` | Yes | See [Render settings and products](../hydra.md#render-settings-and-products) |
| Light path expressions | Beauty only | Use the [light AOVs](../hydra.md#light-aovs) |

## File formats

| Kind | Formats |
| --- | --- |
| Scenes | USD; [glTF](../gltf.md) and [OBJ](../obj.md) (in usdview through plugins, which the Windows package includes); [pbrt-v4 and Mitsuba 3](../scene_plugins.md) through plugins |
| Materials | `.mtlx`; `.mtl` for the [preview](../material_preview.md) |
| Textures | EXR, PNG, JPEG, TIFF, HDR and the others OpenImageIO reads; KTX2 in builds with libktx. The OpenImageIO build of our packages and wheels reads no GIF, JPEG 2000, HEIF or JPEG XL; a source build with those libraries does |
| Output | EXR with every AOV; PNG, JPEG and other formats with the colour, dithered by default in 8 bits. [OpenImageIO attributes](../hydra.md#product-settings) set compression and quality |
