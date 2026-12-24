# glTF

PrismRT loads glTF 2.0 files (`.gltf`, `.glb`) in the command line, the C++ SDK and Python. The usdview of the packages opens them too: each package includes an OpenUSD file format plugin for glTF. Any OpenUSD build with such a plugin (for example a usdview you build yourself) opens them, and PrismRT's Hydra delegate (hdPrism) renders them.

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

## Loaders

PrismRT has a built-in loader for glTF files and one for OBJ files. OpenUSD opens these files through file format plugins, which write them as USD. It finds plugins in its own folders and on `PXR_PLUGINPATH_NAME`.

| Program | Loader |
| --- | --- |
| usdview and other Hydra hosts, `prism::usd::Load`, `prism.usd.load`, references in USD files | The plugin, always |
| Command line; Python: `prism.gltf.load`, `prism.obj.load`, `prism.render_backdrop`; C++: `prism::gltf::Load`, `prism::obj::Load` | The plugin where OpenUSD finds one, else the built-in loader |

- `PRISM_SCENE_LOADER=native` always takes the built-in loader. `PRISM_SCENE_LOADER=usd` always takes the plugin, and is an error where there is none.
- One line of the output says which loader opens the file: `glTF: opened with OpenUSD's plugin usdGltf_plugin (<path of the plugin>)` or `glTF: opened with the built-in loader`. OpenUSD takes the first plugin that it finds for an extension, so a plugin on `PXR_PLUGINPATH_NAME` comes before a packaged one.
- In C++, only a program that includes `prism/usd.h` and links `prism_usd` finds plugins. Without OpenUSD the built-in loaders read the files.
- A plugin that OpenUSD lists but cannot load, for example one built for another OpenUSD version, gives a warning, and the built-in loader opens the file. A file that a loaded plugin cannot read is an error, as in every OpenUSD program: PrismRT does not try the other loader, which could give another image.
- The options in the table above, the [default dome](site/usd_support.md#default-dome) and the results of the Python functions are the same with both loaders. [`--strict`](hydra_settings.md#strict-mode) also fails when the plugin drops or replaces data of the file.

With a plugin you gain skinning, node animations and lines, and every program shows the same scene as usdview. You lose authored tangents and [files that the plugins skip](#files-that-the-plugins-skip). The sections below describe the built-in loader. The [plugins that PrismRT is tested with](https://github.com/joaovbs96/USD-Fileformat-plugins) give the same images, with these differences:

| File | Through the plugin | Built-in loader |
| --- | --- | --- |
| Node animations, skinned meshes | As in any USD file: `--time` chooses the time code, and without it the nodes are at rest | Ignored: meshes are not skinned |
| Lines | Thin tubes, a thousandth of the primitive's size wide | Skipped |
| `TANGENT` | Not used: tangents come from the UVs | Used |
| Several scenes and no `scene` entry | All scenes | The first scene |
| Images and buffers with `..` in their path | [Skipped](#files-that-the-plugins-skip) | Loaded |
| An external image or `.bin` larger than 512 MiB | [Skipped](#files-that-the-plugins-skip) | Loaded, up to 2 GiB |
| Images and buffers with an absolute path, a network path or a URL | [Skipped](#files-that-the-plugins-skip) | Not loaded |

Other plugins, for example the original ones from Adobe, write other materials and lights.

### glTF and OBJ files in a `.usdz`

If a glTF, GLB or OBJ file lies in a `.usdz`, its geometry and materials load, but its textures do not show yet, not even the ones embedded in the glTF file. To see the textures, open the glTF or OBJ file itself, or reference it from a `.usda` file beside it.

### Files that the plugins skip

A scene from an unknown source can name any file of your computer or network. As a protection, the plugins do not open these files:

- glTF: images and buffers with `..` in their path, with an absolute or network path or a URL, and external images and buffers larger than 512 MiB. In a `.usdz`, all files that are not embedded in the glTF file.
- OBJ: maps and `mtllib` files with an absolute or network path, or with a path that leads out of the folder of the `.obj` file.

The scene renders without a skipped image, map or material library. A glTF file with a skipped buffer does not open. The plugin warns about it. The command line, Python and C++ pass its warnings on; usdview and other Hydra hosts print them where OpenUSD's warnings go, usually the console or the log.

There are two ways to load such a file:

- Move it into the scene's folder or below it, and correct its path in the scene. This does not help with a file that is too large.
- If you trust the scene, open the `.gltf`, `.glb` or `.obj` file in PrismRT's command line, Python or C++ with `PRISM_SCENE_LOADER=native`. The built-in loader has fewer limits, as the table above says. The setting does not change Hydra hosts, or files that a USD file references.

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

## Known gaps

- Materials get darker toward grazing angles on rough dielectrics. This comes from the layering in `gltf_pbr`.
- `thickness` textures are not used, and thin-walled applies to a whole material.
- Features marked "No" above and MikkTSpace tangents are missing.
