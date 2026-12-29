# Material support

How PrismRT converts the materials of each scene format, and which material features it renders.

To write and render a first material, follow the [materials tutorial](../../materials_tutorial.md).

## Sources

Scene materials become MaterialX documents, which PrismRT compiles with the NVIDIA MDL SDK for every device. A material looks the same on each device, within the sampling noise (see [Limitations](#limitations)).

| Source | Becomes |
| --- | --- |
| MaterialX materials, in USD or in a `.mtlx` file | The document itself, with only the in-memory [repairs](../../materialx_compatibility.md). It can use the shaders of the MaterialX standard libraries, such as `open_pbr_surface`, `standard_surface`, `gltf_pbr` and `UsdPreviewSurface`, and node graphs of standard nodes |
| USD `UsdPreviewSurface` shaders, when the material has no MaterialX network | MaterialX's `UsdPreviewSurface` node |
| [glTF 2.0](../../gltf.md) materials | MaterialX's `gltf_pbr` node, with the extensions that the [glTF page](../../gltf.md#materials) marks as supported |
| [OBJ and MTL](../../obj.md) materials | MaterialX's `open_pbr_surface` node |
| Materials made in C++ and Python | A MaterialX file or text that you pass, or the built-in diffuse and emissive materials (C++ `MaterialDesc::kind` `Diffuse` or `Emissive`; Python `add_material(diffuse=...)` or `emissive=...`) |
| USD geometry with no material | A diffuse material coloured by the `displayColor` and `displayOpacity` primvars |
| glTF geometry with no material | The glTF default material: white metal with roughness 1 |
| OBJ faces, and C++ or Python geometry, with no material | A grey diffuse material |

A material that fails to load renders magenta, and the log gives the reason. With the command line's `--strict` (C++ `SceneOptions::strict`, Python `strict=True`), PrismRT stops before it renders instead. Hydra hosts have no strict mode.

## Features

| Feature | Notes |
| --- | --- |
| Reflection and transmission | Diffuse, metal, glass, sheen, thin film, coats and mixes |
| Subsurface scattering | Random walk. The `sssFallback` [setting](../../hydra_settings.md#materials-prismmaterials) (`--sss-fallback true`) renders it as diffuse |
| Hair | `chiang_hair_bsdf`, on [curves](../../curves.md) |
| Volumes | Clouds, smoke and fire from OpenVDB files, with a MaterialX `volumematerial`, on every device ([Volumes](../../volumes.md)) |
| Coloured glass and liquids | Absorption along the path inside the object. Nested dielectrics, such as a liquid in a glass, work |
| Emission | Emissive surfaces light the scene, including textured emission |
| Opacity | Cut-outs and fractional opacity, such as leaves, fences and gauze. Opacity does not tint the light that passes: for coloured glass, use transmission |
| Textures | The formats that the OpenImageIO of our packages and wheels reads (see [File formats](../usd_support.md#file-formats)), UDIM, colour spaces, mipmaps |
| Displacement | Applied when the scene loads, and in Hydra again after an edit. Each subset's material displaces its own faces ([USD support](../usd_support.md#geometry)) |
| Primvars | Materials read them with `geompropvalue` nodes |
| Normal maps and bump | Supported. Where a map tilts the normal so far that light would reflect into the surface, PrismRT tilts it back towards the geometry normal |
| Material AOVs | Any material value as an [EXR layer](../../hydra_settings.md#material-aovs), from the command line, C++ and Python, or as an [AOV of a Hydra host](../../hydra.md#material-aovs) |


<figure markdown="span">
  ![Seven shaderballs: brushed aluminium, car paint, glass, honey, pearl, soap bubble and velvet](../../images/guides/material_features.jpg){ loading=lazy }
  <figcaption markdown="span">The OpenPBR examples: brushed aluminium, car paint, glass, honey, pearl, soap bubble and velvet, on the [material preview](../../material_preview.md) shaderball.
    <span data-k="Geometry">[Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), Chris Rydalch, USD Working Group assets, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Material">the OpenPBR examples of MaterialX 1.39.5, [MaterialX project](https://github.com/AcademySoftwareFoundation/MaterialX), Apache License 2.0</span>
    <span data-k="About">`PrismRT --material <file> --device vulkan --spp 512 --denoise replace`</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![Seven shaderballs: jade, tinted glass, thin film, procedural brick, tiled wood, tiled brass and solid marble](../../images/guides/material_features_2.jpg){ loading=lazy }
  <figcaption markdown="span">Standard Surface examples: jade (subsurface scattering), tinted glass (absorption), thin film, procedural brick, tiled wood and tiled brass (textures), and solid marble (3D procedural noise, which needs no 3D texture), on the same material preview shaderball.
    <span data-k="Device">Vulkan, 512 samples per pixel, denoised</span>
    <span data-k="Geometry">[Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), Chris Rydalch, USD Working Group assets, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Material">the Standard Surface examples of MaterialX 1.39.5, [MaterialX project](https://github.com/AcademySoftwareFoundation/MaterialX), Apache License 2.0</span>
  </figcaption>
</figure>

## Limitations

- Inside a surface material, the GPU devices read 2D textures only. A surface material that reads a 3D texture (an MDL `texture_3d`) fails to compile on the GPU devices, and the log gives the reason. Render it with `--device cpu`. This is not about [OpenVDB volumes](../../volumes.md): they render on every device.

## Versions and repairs

Our packages and wheels use MaterialX 1.39.6, the version PrismRT is tested with. PrismRT loads documents written for older MaterialX versions. A source build against MaterialX 1.39.3 or 1.39.4 also works, with repairs for the older generator (see [Older MaterialX](../../materialx_compatibility.md#older-materialx-1393-and-1394)).

When a document loads, PrismRT repairs it in memory if it would hit a known bug in MaterialX's MDL generation or in MDL, or if another tool wrote it incorrectly. Your files never change. [MaterialX compatibility](../../materialx_compatibility.md) lists the repairs and how to turn them off.
