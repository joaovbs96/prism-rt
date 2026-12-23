# MaterialX compatibility

PrismRT repairs known MaterialX and MDL problems in memory when it loads a document. Your files never change.

To render without a repair, name it with a minus sign:

```
PrismRT --material look.mtlx --materialx-repairs=-black-bases --output look.png
```

[MaterialX repair details](materialx_compatibility_details.md) explains how the repairs work.

## Switching repairs off

Set the repairs with `--materialx-repairs`, `prism:materials:materialxRepairs`, `PRISM_MATERIALX_REPAIRS`, or, in Python, `materials.materialx_repairs` on a `prism.RendererOptions` that you pass to `Renderer` ([Renderer options](python.md#renderer-options)).

| Value | Result |
| --- | --- |
| `all` (default) | All repairs |
| `none` | No repairs |
| `-thin-walled,-black-bases` | All repairs except these |
| `none,+connection-types` | Only this repair |

An unknown name gives a warning. The setting applies to the whole process. A change compiles the materials again.

## Repairs

A * marks a repair without which the affected documents do not compile.

<figure class="pr-compare" markdown="span">
  ![A glass sphere in a uniform grey environment, visible as a darker disc](images/guides/repair_transmission_fresnel_off.jpg){ loading=lazy data-label="transmission-fresnel off" }
  ![The same sphere with the repair: it disappears into the grey](images/guides/repair_transmission_fresnel_on.jpg){ loading=lazy data-label="Repaired" }
  <figcaption markdown="span">A white-furnace test: the `open_pbr_glass` example of MaterialX under a uniform grey dome. Glass that keeps its energy disappears. Without the `transmission-fresnel` repair (`--materialx-repairs -transmission-fresnel`) the sphere shows as a darker disc. Vulkan, 512 samples per pixel, denoised.
    <span data-k="Geometry">a sphere generated for this test, PrismRT, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Material">`open_pbr_glass.mtlx`, from the examples of the [MaterialX project](https://github.com/AcademySoftwareFoundation/MaterialX), Apache License 2.0</span>
  </figcaption>
</figure>

### Documents and nodes

| Name | Repair |
| --- | --- |
| `color-space-names` | Colour space aliases such as `srgb_tx`, `ACEScg` and `Raw` become MaterialX names. See [Colour space names](#colour-space-names) |
| `unique-graph-node-names` * | Nodes with the same name in different graphs get unique names |
| `multi-output-node-names` * | Nodes with several outputs, such as `UsdUVTexture`, can have names like `_MainTex` or `2nd` |
| `one-output-color-transform` * | A node with several tagged images, such as `triplanarprojection`, uses the colour space of the first |
| `matrix-primvar-readers` * | `UsdPrimvarReader_matrix` returns its fallback value. Matrix primvars are not supported |
| `declared-input-types` * | Inputs get the type and name that the node definition declares. Unknown inputs are removed, with a warning |
| `connection-types` * | Connections between different types get a conversion node |
| `uniform-colors` * | Tagged colours on uniform inputs are converted when the document loads |
| `empty-image-color-space` | The default colour of a missing image is converted once |
| `constant-address-defaults` | The default colour outside an image in `constant` mode is converted once |
| `geomprop-values` | A value on an input such as `position` or `normal` is used instead of the geometric default |
| `remap-color4` | `remap` and `range` of `color4` follow the specification |
| `height-gradients` | `bump` and `heighttonormal` work with any height input, at the full texture resolution |
| `splittb-axis` | `splittb` splits from top to bottom, not from left to right |
| `openpbr-length-units` | With `auto` [media units](site/media_units.md), OpenPBR lengths without a unit are centimetres |

### Surfaces

| Name | Repair |
| --- | --- |
| `layers-over-mixes` | A layer over a mix keeps its base. Coated materials otherwise render black |
| `standard-surface-conductor-clamp` | `standard_surface` `base_color` and `specular_color` are limited to 0.9999. Higher values give metals a wrong colour |
| `oren-nayar-energy` | The energy compensation of rough diffuse surfaces uses the surface colour |
| `black-bases` | A dielectric over a black base keeps only its reflection, which has less noise |
| `layer-split` | PrismRT chooses between the reflected and the transmitted part of a dielectric layer in proportion to their reflectance. The image has less noise and the same result. `PRISM_LAYER_SPLIT=0` also turns it off |
| `rough-dielectric-reflection` | Rough dielectrics reflect less head-on and more at grazing angles, as a rough interface does |
| `specular-layering` | Diffuse surfaces under a specular layer no longer lose energy. For `open_pbr_surface` and `standard_surface` |
| `coat-layering` | The same for coats. For `open_pbr_surface` and `standard_surface` |
| `coat-darkening` | Coat darkening depends on the roughness of the base, as OpenPBR specifies. For `open_pbr_surface` |
| `hair-slot` | `chiang_hair_bsdf` reaches the material. MaterialX's MDL library otherwise drops it, and hair renders black |
| `hair-cuticle-angle` | `chiang_hair_bsdf` `cuticle_angle` is read in [0, 1], 0.5 for no tilt, as the specification defines it |
| `volume-shader` | `volume` shaders keep the anisotropy of their VDF, and emit the radiance per distance of their EDF, as the specification defines it. `volumematerial` compiles |
| `volume-vdf-multiply` | A VDF multiplied by a weight under a `volume` shader scales its absorption by the weight |

### Glass and thin walls

| Name | Repair |
| --- | --- |
| `thin-walled` | Thin-walled `open_pbr_surface` and `standard_surface` transmit without refraction |
| `thin-walled-subsurface-color` | Thin-walled OpenPBR subsurface applies `subsurface_color` once |
| `transmission-fresnel` | Glass in `open_pbr_surface`, `standard_surface` and `gltf_pbr` no longer loses energy |
| `usd-preview-transmission`, `lama-dielectric`, `lama-generalized-schlick` | The same for `UsdPreviewSurface`, `LamaDielectric` and `LamaGeneralizedSchlick` |
| `gltf-pbr-volume` | `gltf_pbr` absorbs light inside volumes |
| `gltf-pbr-thin-walled` | Transmissive `gltf_pbr` with `thickness` 0 is thin-walled. See [gltf_pbr thin walls](#gltf_pbr-thin-walls) |
| `gltf-pbr-unit-ior` | Solid `gltf_pbr` glass with IOR 1 does not refract |
| `gltf-pbr-unit-ior-specular` | `gltf_pbr` with IOR 1 and no `specular` input reflects nothing. See [gltf_pbr at IOR 1](#gltf_pbr-at-ior-1) |
| `dispersion` | `gltf_pbr` and `open_pbr_surface` render [dispersion](#dispersion) |

<figure class="pr-compare" markdown="span">
  ![A clear thin glass shell over the shaderball's core](images/guides/repair_thin_walled_on.jpg){ loading=lazy data-label="thin-walled on" }
  ![The same shell rendered black](images/guides/repair_thin_walled_off.jpg){ loading=lazy data-label="off" }
  <figcaption markdown="span">A thin-walled `open_pbr_surface` with full transmission, with the `thin-walled` repair (the default) and with `--materialx-repairs -thin-walled`. On the [material preview](material_preview.md), on the CPU, denoised.
    <span data-k="Geometry">[Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), Chris Rydalch, USD Working Group assets, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Material">a thin-walled glass document written for this page, PrismRT, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
  </figcaption>
</figure>

### Older MaterialX versions

`old-mdl-layers-over-mixes` and `old-mdl-unit-ior-reflections` apply only when PrismRT runs with MaterialX 1.39.3 or 1.39.4. See [Older MaterialX](#older-materialx-1393-and-1394).

## Colour space names

MaterialX converts `lin_rec709`, `acescg`, `lin_adobergb`, `lin_displayp3` and the gamma-encoded Rec.709 spaces (`srgb_texture`, `g22_rec709`, `g18_rec709`). PrismRT adds `lin_rec2020` and `lin_ap0`, and accepts common aliases such as `lin_p3d65`, `lin_rec2020_scene` and `ACES2065-1`.

An unknown name gives a warning, and the values are not converted: they are read as values of the working space, as MaterialX 1.39.5 read them. MaterialX 1.39.6 fails to generate a material with a colour space it cannot convert, so the loader marks such values as data (`none`).

## gltf_pbr thin walls

A transmissive `gltf_pbr` is thin-walled if `thickness` is the constant 0. Any other value, or a connection, makes it solid. The value has no other effect.

A `gltf_pbr` that is also the `backsurfaceshader` of its material is thin-walled too, so that its back faces emit light.

The glTF loader names the shader as the `backsurfaceshader` of a double-sided material that emits light and is not a solid. USD has no back-surface terminal, so the USD loaders (the CLI and the Hydra delegate) do the same from the geometry: a mesh with `doubleSided = 1` (or a face subset of one) bound to a material whose surface is a `gltf_pbr` that emits (`emissive` connected or not black) and is not a solid (`thickness` unconnected and 0) gets a variant of the material with that back surface. The same material on single-sided geometry is unchanged, and so are other surface shaders and analytic spheres.

## gltf_pbr at IOR 1

`gltf_pbr` keeps the Schlick reflectance of its dielectric layer at `specular` (1 by default) whatever the IOR. At IOR 1, an interface between equal media, it still adds a white reflection toward grazing angles and darkens the base under it. A `gltf_pbr` whose `ior` is a constant of at most 1 and that has no `specular` input gets `specular` 0. This covers `KHR_materials_ior` 1 without `KHR_materials_specular` in the glTF loader's documents and the same materials written to USD.

Not repaired: a connected `ior`, and an authored `specular` (connected or of any value), which states its own strength.

## Dispersion

`gltf_pbr` uses `dispersion`, and `open_pbr_surface` uses `transmission_dispersion_scale` and `transmission_dispersion_abbe_number`. The surface must transmit and must not be thin-walled.

At the first dispersive surface, each path selects one wavelength and refracts with the IOR of that wavelength. Glass with dispersion therefore has more colour noise.

## Volumes and subsurface

PrismRT traces subsurface scattering and volumes as random walks. These limits apply:

- The medium is homogeneous. Coefficients that vary with the position use their value at the entry point, with a warning.
- A mix uses the two strongest volume lobes.
- A path scatters at most 16,384 times in media. Very dense media that absorb nothing lose the light of longer paths.
- The GPU devices do not support `texture_3d`.

### SSS-to-diffuse fallback

`--sss-fallback true`, `prism:materials:sssFallback` or `PRISM_SSS_FALLBACK=1` renders subsurface as diffuse. It sets `subsurface` (`standard_surface`) and `subsurface_weight` (`open_pbr_surface`) to 0. Use it for fast previews.

## Graph pruning

PrismRT removes the lobes that constant inputs turn off in `open_pbr_surface`, `standard_surface` and `gltf_pbr`, for example a coat with weight 0. The programs get smaller and the result stays the same.

`PRISM_MATERIALX_PRUNE` selects the rules:

| Value | Rules |
| --- | --- |
| unset, `1`, `on`, `default` | `mix`, `sheen`, `multiply`, `unit-ior` |
| `0`, `off`, `none` | None |
| `all` | All rules, also `layer` |
| `+layer`, `-mix`, `none,sheen` | Add, remove or select rules |
| `...,log` | Also print a line for each pruned surface |

[Pruning rules](materialx_compatibility_details.md#pruning-rules) describes each rule.

## Deliberate non-repairs

- **Connected inputs.** In USD, a connection takes precedence over a value. If a scene overrides an input that is connected to the material interface, the override has no effect.
- **Coat darkening on glass.** MaterialX also darkens transmitted light under a coat. Coated glass with the default `base_color` is therefore darker.
- **Rough metals.** MDL adds the energy that single scattering loses. Rough metals are brighter than in renderers without this compensation, mostly at grazing angles.
- **Hair tints and curve direction.** MDL's hair BSDF has no per-lobe tints, so `chiang_hair_bsdf` ignores `tint_R`, `tint_TT`, `tint_TRT` and `curve_direction`. It applies only on curves; on other geometry a hair material renders black, with a warning.

These cases still lose some energy or differ from the specification:

- Glass with rough coats, with coats of another IOR, or with fuzz or sheen.
- Rough glass with a tinted transmission, and rough transparent `UsdPreviewSurface`.
- The clearcoat of `gltf_pbr`, and layers that a document defines itself.
- `heighttonormal` of a height from another node graph, which returns the unbumped normal with a warning.
- Missing UDIM tiles, which are black instead of the default colour.

## MaterialX 1.39.6

PrismRT is tested with MaterialX 1.39.5 and 1.39.6. MaterialX 1.39.6 fixes some library graphs that PrismRT repairs, so those repairs find nothing to change there and leave the material as it is: `oren-nayar-energy`, `thin-walled-subsurface-color`, `one-output-color-transform`, `uniform-colors` and `standard-surface-conductor-clamp`. They stay for 1.39.3 to 1.39.5.

Other differences from 1.39.5:

- A colour space that MaterialX cannot convert stops material generation instead of being skipped; the loader marks such values as data (see [Colour space names](#colour-space-names)).
- The `gltf_pbr` sheen weight is a `maxcomponent` node; graph pruning folds it like the older form, so a black sheen still drops its lobe.
- The MDL conductor BSDFs are layered over the rest of the material instead of mixed with it. Metals render with the same expectation, but a render draws different samples, so images of metallic `standard_surface` materials differ from 1.39.5 by noise at a fixed sample count.

## Older MaterialX: 1.39.3 and 1.39.4

An OpenUSD build can bring an older MaterialX. PrismRT detects it and applies the two `old-mdl-` repairs. The materials then match 1.39.5, with one exception: glass with a `coat_ior` different from its `specular_ior` refracts with `coat_ior`.

## What the log shows

PrismRT prints one line for each material with type repairs or clamps:

```
[MaterialX] countertop: 7 type repairs, 2 clamps
```

- `PRISM_MDL_VERBOSE=1` prints every repair and every MaterialX and MDL message.
- The loader prints warnings for problems that change the look and cannot be repaired.
- `reflects 0.000 at normal incidence although its base colour is (...)` means that a material lost its diffuse part.
