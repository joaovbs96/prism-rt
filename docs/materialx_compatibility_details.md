# MaterialX repair details

How the repairs in [MaterialX compatibility](materialx_compatibility.md) work, for developers. The code is in `src/material/materialx/repairs/`, and `registry.cpp` lists the repairs in the order they run.

`DocumentLoader::load` runs in this order: document repairs, the opt-in SSS fallback, attaching the standard library as the document's data library, library repairs, graph pruning, the last repairs (`layer-split` and the layering repairs), and validation.

The set of enabled repairs is part of the compiled-material cache keys.

## Private graphs

Repairs that change a surface do not edit the library. `ClonePrivateGraph` copies the node's genmdl graph into the document, the repair rewrites the copy, and `PublishPrivateGraph` names it by its content: `ND_prism_<category>_<hash>`.

- Surfaces with the same repair share one graph and one program.
- A repair that finds an unexpected graph keeps the library's graph.
- The graph is not flattened into the material. Flattening would turn its constants into material parameters and make the programs larger.
- The copies drop the source URI. Otherwise MaterialX writes them as an XInclude of the library, and the cache keys miss the change.

## Document repairs

### Document colour space through USD

When a stage references a `.mtlx` file, usdMtlx keeps the document's `colorspace` only as layer metadata, which does not compose. `src/usd/mtlx_color_space.h` reads it from the `.mtlx` layer of the Material prim. Both loaders publish it as `prismMtlxDocument.colorSpace`, and the material service tags the untagged colours and files with it.

Limits: values authored over the reference in another layer also get this space, and a material made of several documents uses the document of its Material prim.

### Input types

Exporters and hdMtlx do not always write the declared types. The repairs:

- insert `extract` or `convert` between outputs and inputs of different types;
- retype values, for example vectors written as strings, and enum names written into integer inputs;
- rename `standard_surface` geometry inputs on `open_pbr_surface` (`normal` becomes `geometry_normal`);
- select the definition that `Node::getNodeDef` would select when a node names none.

### Tagged colours on uniform inputs

MaterialX implements the colour-space conversion of a tagged constant as a varying expression, which MDL rejects on uniform inputs such as `gltf_pbr` `attenuation_color` (error C219). `ConvertUniformColors` converts the value and tags it with the working space. In material templates the input stays part of the program: it is not turned into a parameter. Uniform inputs bound through a node graph interface are not repaired.

### One output colour transform per node

MaterialX 1.39.5 registers one output transform for each tagged file of a node. With several files, it reads freed memory. `KeepOneOutputColorTransform` keeps the tag of the first file and sets the others to `none`.

### Image defaults

MaterialX 1.39.5 converts an image's default value from its own colour space and then again from the file's. For an empty file, the loader tags the filename `none`. For `constant` address mode, it stores the default as a value that the file's transform turns into the correct colour.

### Bump and height to normal

MaterialX's MDL generator samples the height only when a texture or procedural node feeds `heighttonormal` directly. Other heights give a flat normal.

The repair expands `bump` into its graph and computes central differences from four copies of the height nodes, with texture coordinates moved by 2.5e-4. The coordinates pass through `floor(t * 65536) / 65536`, so their derivatives are zero and the texture is read at full resolution.

### splittb axis

The MDL library copies `splitlr` for `splittb` and splits on `texcoord.x`. The repair replaces `splittb` by a `splitlr` that reads the second coordinate.

### Colour4 remap

The MDL library adds `outlow` before it scales. The repair computes the node in `vector4`.

### Layers over mixes

The MDL generator passes the base of a layer to its top, and a `mix` on top loses it. The repair uses two equivalent forms:

```
layer(mix(fg, bg, m), base)      = mix(layer(fg, base), layer(bg, base), m)
layer(layer(top, middle), base)  = layer(top, layer(middle, base))
```

### standard_surface conductor clamp

`standard_surface` passes `specular_color` to `artistic_ior` as the edge colour. Values above 1 give a negative IOR and a wrong metal colour. The repair clamps constants in place, and adds a `clamp` node to connections and to constants in other colour spaces. `base` and `specular` weights above 1 can still cause the problem.

## Thin walls and volumes

### Thin-walled open_pbr_surface

MaterialX does not give the MDL material a back surface, and keeps the `transmission_depth` medium. For a constant `geometry_thin_walled` of `true`, the repair sets `thin_walled` on the surface constructor, binds the same shader as `backsurfaceshader`, and sets `transmission_depth` to 0. `standard_surface` gets the same repair when it transmits or scatters.

A connected `geometry_thin_walled` is not repaired, because MDL's `thin_walled` is uniform.

### Thin-walled subsurface colour

The OpenPBR graph applies `subsurface_color` as the lobe colour and again in the lobe weights. The sheet then scatters the square of the colour. The repair drops the two scale factors and mixes the reflection and transmission lobes, each of colour `subsurface_color`, by `0.5 + g / 2`, where `g` is the anisotropy, as OpenPBR's reference graph does.

### gltf_pbr

`repairs/gltf_pbr.cpp` has one entry for each glTF extension.

| Extension | Upstream problem | Repair |
| --- | --- | --- |
| Volume | The graph builds the medium but does not connect it | Layer the transmission over the medium |
| Thin wall | The graph ignores `thickness` | Make a thin-walled surface (`UsesThinWall`) |
| IOR 1 | The reflection lobe sets the material IOR to at least 1.22 | Set the weight of the reflection lobes to 0 |

### Dispersion

MDL has one IOR per material. The repair makes every input that reads the IOR evaluate:

```
n(l) = ior + (ior - 1) * (1/l^2 - 1/l_d^2) / (V * (1/l_F^2 - 1/l_C^2))
```

`V` is the Abbe number: `20 / dispersion` for glTF, and `abbe_number / scale` for OpenPBR. The wavelength `l` is the scene data `prism:dispersion_wavelength`. `shaders/integrator/dispersion.h` selects it from the three channel bands and weights the channels with one-sample MIS. The bands are the colour matching functions of ACEScg from 400 to 700 nm, without their negative parts, on a grid of 5 nm with linear interpolation (`tools/dispersion_bands.py`), so the spectrum behind a prism has no steps.

## Energy loss of layered dielectric transmission

The surface graphs build glass as a reflection lobe over a transmission lobe. libbsdf weights the base of such a layer by `1 - max(curve(k1), curve(k2))`. Light that leaves the glass is therefore reduced, and the difference is never reflected.

`CoupleSurfaceTransmissionFresnel` (`transmission-fresnel`) rewrites the graph to use one lobe that reflects and transmits (`RT`):

```
layer(R, mix(T, opaque, transmission))  ->  mix(RT, layer(R, opaque), transmission)
```

| Case | Handling |
| --- | --- |
| Thin film | The `RT` lobe gets the film. Exact |
| Different reflection and transmission tints | The `prism_dielectric_split` helper: an `RT` lobe with a tint for each side; the multiple scattering of rough glass takes both |
| Smooth coat with the IOR of smooth glass | The `prism_fresnel_layer` helper. A partial OpenPBR coat is approximate at grazing angles |
| Rough coat, coat with another IOR, fuzz, sheen, film over tinted glass | Not repaired, logged |
| Rough thin walls | Coupled in the same way |

Related repairs:

- **`UsdPreviewSurface`** is repaired when it is transparent and has `roughness` 0, `metallic` 0 and no clearcoat. Its transmission is always smooth, so a rough one has no exact form.
- **`LamaDielectric`** is repaired when both tints are equal.
- **`LamaGeneralizedSchlick`** loses its transmission in MDL. It becomes an `RT` lobe when its curve is Schlick's approximation, and otherwise gets its tint inside the reflection lobe.

## Opaque layers

libbsdf uses the same weight for opaque layers, so a white base under a dielectric reflects less than 1. The following repairs replace it.

### Layer split

`SplitCurveLayers` writes a layer as the sum of its lobe and its attenuated base, in a `df::unbounded_mix`. The BSDF stays the same. The probability of the lobe is:

```
r = pc / 2 + pc aL / (2 (pc aL + (1 - pc) aB)),   pc = weight * curve(|n.k1|)
```

`aL` is the tint of the layer and `aB` an estimate of the albedo of the base. The renderer provides the outgoing direction as the scene data `prism:outgoing_direction`. Layers over a VDF are not split.

### Rough dielectric reflection

The MDL library gives a rough dielectric the head-on reflectance of a smooth one. The repair gives the lobe this curve, with `a` the average roughness (alpha):

| Parameter | Value |
| --- | --- |
| Normal reflectivity | `F0 (1 - 1.34 a^2 + 0.72 a^3)` |
| Grazing reflectivity | 1 |
| Exponent | `5 - a` |

The curve is a fit to a random walk on the interface (Heitz et al. 2016). Lobes with a thin film, transmitting lobes, `generalized_schlick_bsdf` and layers over a VDF keep the library's curve.

### Coat layering

OpenPBR attenuates the base once, by the albedo `E` of the coat in the outgoing direction: `f = f_coat + T^2 (1 - E(wo)) f_base`. libbsdf attenuates it on the way in and on the way out.

The repair writes the layer as two parts and tints the base by `1 - weight * E`. For a smooth coat, `E` is the curve of the lobe. For a rough coat, `E` comes from the measured tables in `coat_albedo_table.h`. The exponent of the curve is fitted to the Fresnel reflectance of the coat's IOR.

The result depends on the outgoing direction, as in the specification, so the BSDF is not reciprocal. Coats with a thin film keep the library's layering.

### Coat darkening

OpenPBR recommends the internal reflection coefficient `K = lerp(K_s, K_r, r_b)`, where `r_b` is the roughness estimate of the base. MaterialX always uses the rough value `K_r`, which makes smooth metals under a coat too dark. The repair computes `K`, with `K_s` the albedo of the coat.

`K_r` keeps MaterialX's `F0` instead of the specification's average Fresnel reflectance, so the darkening of rough bases is slightly weak.

### Specular layering

The repair treats the specular layer as coat layering treats the coat. It changes only the diffuse and sheen part of the base. Transmission and subsurface keep the library's layering.

`E` comes from `specular_albedo_table.h`. `specular_anisotropy_table.h` has the correction for anisotropic lobes.

### Regenerate the albedo tables

Regenerate the tables after a change of MaterialX, of the MDL SDK or of the `rough-dielectric-reflection` repair. Run these commands in this order, in the environment of `prism_env`:

```
cd src/material/materialx/repairs
prism_specular_albedo_table -o specular_albedo_table.h
prism_specular_albedo_table --anisotropic -o specular_anisotropy_table.h
prism_specular_albedo_table --coat -o coat_albedo_table.h
```

`-c` compares the lookup with measured lobes. The cache keys include the tables.

### Black bases under a dielectric

libbsdf sends most samples to the base, even if the base is black. `DropBlackBases` removes a base that is black by constants. Dark bases and connected inputs do not change.

## EON energy compensation

The MDL library passes a white tint for the multiple-scattering lobe of `oren_nayar_diffuse_bsdf`. `CompensateOrenNayarEnergy` uses the helper `prism_oren_nayar_diffuse_bsdf`, which passes the EON tint. Surfaces with a constant roughness of 0 keep the library's graph.

## Rough diffuse NaN near normal incidence

libbsdf's `oren_nayar_albedo` returns NaN when the cosine of a direction is slightly above 1. No document repair can prevent this. `MDLMaterial` and the GPU kernels discard a non-finite BSDF result when the inputs are finite.

## Pruning rules

| Rule | Removes |
| --- | --- |
| `mix` | One side of a `mix` with the constant weight 0 or 1 |
| `sheen` | A sheen layer with weight 0 or a black colour |
| `multiply` | A multiplication by white |
| `unit-ior` | A reflection-only dielectric layer with IOR 1 and no thin film |
| `layer` | Any other layer whose top has weight 0. Off by default: it changes the noise |

- Only unconnected inputs count as constants.
- An input that a program keeps as a runtime argument is not a constant. USD materials with `PRISM_MDL_COMPILE_MODE=class` are therefore not pruned.
- In class-compiled programs, pruning changes the last bits of the result. In other programs, the images are identical.
- Pruning is not a repair: `PRISM_MATERIALX_REPAIRS=none` does not turn it off.

## Older MaterialX versions

| Problem in 1.39.3 and 1.39.4 | Detection | Repair |
| --- | --- | --- |
| The generator drops the base of a layer whose top is a mix (1.39.3) | `MDLGenerator::dropsLayerBaseUnderMix` | `setDistributeLibraryLayers` |
| A reflection with IOR 1 still reflects | `MDLGenerator::reflectsAtUnitIor` | `setZeroUnitIorReflections` |
| The dielectric is a mix of two layers over the same base | Graph shape | Factored before `transmission-fresnel` |

## Reuse and naming of materials

- The MaterialX standard library loads once per process. Each worker thread that generates materials takes its own `MDLGenerator` from a shared pool, so materials generate in parallel; one generator serialises its own generations.
- Within one USD load, a referenced `.mtlx` material compiles once for each file and material name.
- `MaterialCompiler` adds a hash of the document path and material name to the MDL module name. Otherwise two documents with the same material name would share one module.

## Regression checks

`prism_repair_probe_<repair name>` compiles a material with all repairs except one, and checks that the upstream problem still exists. If a dependency update fixes the problem, the probe fails: remove the repair then. `prism_repair_probe_library_pin` checks the digest of the MaterialX libraries against `materialx.library_digest` in `tools/deps.json`.

| Test | Covers |
| --- | --- |
| `materialx_loader_*` | The document changes of each repair |
| `prism_material_albedo_test`, `prism_eon_albedo_test` | Albedo of the main surfaces |
| `prism_dielectric_albedo_test` | Reflection plus transmission of glass. `-v` prints the table, `-s` surveys all models, `-f FILE` checks a document |
| `prism_coat_albedo_test`, `prism_specular_albedo_test` | The layering repairs |
| `prism_openpbr_transmission_test` | Thin walls, refraction and media |
| `prism_rough_diffuse_finite_test` | NaN handling |
| `prism_scene_features_glass_furnace_*` | A glass sphere in a uniform white environment |
| `prism_mtlx_colorspace_test`, `prism_parity_*` | Both loaders |

The loader tests also build without USD, MDL and Embree:

```
cmake -S tests -B build/sss_tests -DMaterialX_DIR=<install>/lib/cmake/MaterialX
cmake --build build/sss_tests --config Release
ctest --test-dir build/sss_tests -C Release --output-on-failure
```
