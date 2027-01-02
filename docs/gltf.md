# glTF

PrismRT loads glTF 2.0 files (`.gltf`, `.glb`) in the command line, the C++ SDK and Python. usdview and PrismRT Viewer open them only with [a file format plugin of your own](#loaders).

```
PrismRT --scene model.glb --camera-position 0,1,3 --camera-target 0,0.5,0 --output out.png
PrismRT --scene model.glb --camera Camera --output out.png
```

```python
prism.gltf.load(scene, "model.glb")
```

| Option | Use |
| --- | --- |
| `--camera NAME\|INDEX` | Use a camera of the file |
| `--gltf-variant NAME` | Select a material variant (`KHR_materials_variants`) |
| `--gltf-light-scale F` | Multiply the light intensities |
| `--honor-double-sided true` | Hide the back faces of single-sided materials |

## Geometry

- PrismRT renders the nodes of the default scene.
- It supports triangles, strips and fans. It skips points and lines, with a message.
- A primitive without `NORMAL` is flat shaded, as the specification requires.
- `TANGENT` is used when present. Otherwise the tangents come from the UVs, which is not identical to MikkTSpace.
- A mesh used by several nodes is instanced. Mirrored nodes are copied instead.
- Skinning, morph targets and animation are not supported.

## Materials

Each material becomes a MaterialX `gltf_pbr` document. A material that does not compile renders magenta, and the log gives the reason.

| glTF | Support |
| --- | --- |
| Base colour, metallic, roughness, normal, emissive | Yes. `COLOR_0` multiplies the base colour and alpha |
| `occlusionTexture` | Ignored: the path tracer computes occlusion |
| `alphaMode` | `MASK` cuts out, `BLEND` is stochastic coverage |
| `doubleSided` | Used only with `--honor-double-sided true`. Double-sided emitters always emit from both sides |
| No material | White metal with roughness 1, the glTF default |

| Extension | Support |
| --- | --- |
| `KHR_materials_anisotropy`, `_clearcoat`, `_emissive_strength`, `_iridescence`, `_sheen`, `_specular` | Yes |
| `KHR_materials_transmission` | Yes. Thin-walled without a volume or with `thicknessFactor` 0 |
| `KHR_materials_volume` | Absorption over the real path length. `thickness` only selects thin-walled or solid |
| `KHR_materials_ior` | Yes. An IOR of 1 without `KHR_materials_specular` also removes the specular reflection |
| `KHR_materials_dispersion` | Yes ([how it works](materialx_compatibility.md#dispersion)) |
| `KHR_materials_unlit` | Approximated as an emitter, so the surface also lights the scene. Prints a warning |
| `KHR_materials_variants` | Yes, with `--gltf-variant` or `LoadOptions::variant` |
| `KHR_lights_punctual` | Yes ([Lights](#lights)) |
| `KHR_mesh_quantization`, `KHR_texture_transform` | Yes |
| `KHR_texture_basisu` | In builds with libktx (`PRISM_ENABLE_KTX`). Others use the PNG or JPEG source |
| `EXT_texture_webp` | Yes, when the texture has no PNG or JPEG source |
| `KHR_materials_diffuse_transmission` | No: the surface stays opaque |
| `KHR_materials_volume_scatter` | No: the volume only absorbs |
| `KHR_materials_pbrSpecularGlossiness` | No: the metallic-roughness values are used |
| `KHR_draco_mesh_compression`, meshopt, `KHR_animation_pointer` | No |

PrismRT prints one message for each unsupported feature that a material uses.

<figure markdown="span">
  ![A copper barn lamp, an orange velvet chair, a toy car on a red cloth, and a glass dish of olives](images/guides/gltf_extensions.jpg){ loading=lazy width="1280" height="1280" }
  <figcaption markdown="span">Material extensions, each model on `--backdrop light`.
    <span data-k="Device">Vulkan, denoised</span>
    <span data-k="Author">AnisotropyBarnLamp: Wayfair, LLC, artist Eric Chadwick. SheenChair: Eric Chadwick. ToyCar: Guido Odendahl and Eric Chadwick. IridescentDishWithOlives: Wayfair, LLC, artist Eric Chadwick</span>
    <span data-k="Licence">AnisotropyBarnLamp and IridescentDishWithOlives: [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). SheenChair and ToyCar: CC0</span>
    <span data-k="Source">From the [Khronos glTF Sample Assets](https://github.com/KhronosGroup/glTF-Sample-Assets)</span>
    <span data-k="About">AnisotropyBarnLamp (anisotropy, clearcoat, transmission, volume), SheenChair (sheen), ToyCar (clearcoat, sheen, transmission), IridescentDishWithOlives (iridescence, transmission, volume)</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A glass dish cover over olives on a metal plate, with thin-film colours on the glass, on a dark studio backdrop](images/guides/gltf_iridescent_dish.jpg){ loading=lazy width="1920" height="1200" }
  <figcaption markdown="span">IridescentDishWithOlives.
    <span data-k="Device">CPU, 1024 samples per pixel, denoised</span>
    <span data-k="Author">Wayfair, LLC, artist Eric Chadwick</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Source">From the [Khronos glTF Sample Assets](https://github.com/KhronosGroup/glTF-Sample-Assets)</span>
    <span data-k="About">On a dark studio backdrop, lit by softboxes linked away from the backdrop so the lid's thin-film iridescence shows</span>
  </figcaption>
</figure>

<figure class="pr-compare" markdown="span">
  ![A running shoe in blue](images/guides/gltf_variant_midnight.jpg){ loading=lazy width="1280" height="720" data-label="midnight" }
  ![The same shoe in pink](images/guides/gltf_variant_beach.jpg){ loading=lazy width="1280" height="720" data-label="beach" }
  ![The same shoe in black and red](images/guides/gltf_variant_street.jpg){ loading=lazy width="1280" height="720" data-label="street" }
  <figcaption markdown="span">The three `KHR_materials_variants` of one file, chosen with `--gltf-variant`, on `--backdrop light`.
    <span data-k="Device">Vulkan, denoised</span>
    <span data-k="Author">Shopify</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Source">MaterialsVariantsShoe from the [Khronos glTF Sample Assets](https://github.com/KhronosGroup/glTF-Sample-Assets)</span>
  </figcaption>
</figure>

## Textures

- Colour textures are sRGB, other textures are data, and colour factors are linear Rec.709.
- `TEXCOORD_0` to `TEXCOORD_3` are supported. Higher sets use `TEXCOORD_0`, with a warning.
- Wrap modes are supported. Nearest filtering is used only when both `magFilter` and `minFilter` are nearest.
- KTX2 images are read at their largest level, and PrismRT builds the mip levels.
- WebP images (`EXT_texture_webp`) are read when the texture has no PNG or JPEG source.
- The images go to the [material cache](caches.md). PrismRT writes nothing beside the source file.

## Lights

| glTF | PrismRT light |
| --- | --- |
| `directional`, in lux | Distant light with the same irradiance |
| `point`, in candela | Point light with the same radiant intensity |
| `spot`, in candela | A point light with a cone |

- One candela or one lux counts as one unit of intensity or irradiance. `--gltf-light-scale 0.0014641` (1/683) gives Blender's convention.
- `range` is ignored, with a warning.
- The edge of a spot light has a slightly different falloff than in glTF.
- A file with lights does not get the [default dome](site/usd_support.md#default-dome).

## Cameras

`--camera` takes the name of a camera or its node, or the index of the camera. An unknown name lists the cameras of the file. Without `--camera`, set both `--camera-position` and `--camera-target`.

The vertical field of view comes from the file, and the aspect ratio from the image size. In C++, `LoadResult::cameras` returns the cameras, `FindCamera(cameras, nameOrIndex)` picks one as `--camera` does (an unknown name throws `Error(NotFound)` listing them), and `CameraForImage(camera, width, height)` sets the aspect ratio of the image. In Python, `prism.gltf.load(...).cameras` lists them and `prism.gltf.camera(result, name_or_index, width, height)` does both steps.

## Loaders

PrismRT opens glTF and OBJ files with its built-in loaders. You can add an OpenUSD file format plugin of your own, built for the same OpenUSD version. OpenUSD finds it on `PXR_PLUGINPATH_NAME`. The launchers of the release packages clear that variable: there, put the plugin into the package's folder `usd/plugin/usd`.

- usdview and other Hydra hosts, `prism.usd.load`, `prism::usd::Load` and references in USD files then open `.gltf`, `.glb` or `.obj` files.
- The command line, `prism.gltf.load`, `prism.obj.load` and C++ programs that include `prism/usd.h` open them through the plugin too. `PRISM_SCENE_LOADER=native` keeps the built-in loaders. `PRISM_SCENE_LOADER=usd` makes a missing plugin an error.
- The output says which loader opened the file: `glTF: opened with the built-in loader`, or the name and path of the plugin.
- With a plugin that OpenUSD lists but cannot load, the built-in loader opens the file, with a warning. A file that a loaded plugin cannot read is an error.
- The plugin decides how materials, lights, cameras and animations become USD. Images can differ from those of the built-in loader.

## Known gaps

- Materials get darker toward grazing angles on rough dielectrics. This comes from the layering in `gltf_pbr`.
- `thickness` textures are not used, and thin-walled applies to a whole material.
- Features marked "No" above and MikkTSpace tangents are missing.
