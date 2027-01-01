# Material service

How PrismRT turns USD materials into compiled materials. For what is supported, see [Material support](site/materials/support.md).

Both USD loaders use one service (`src/usd/material_service/material_service.cpp`), so usdview and the command line compile and cache materials the same way.

1. **Read.** The service takes the material's Hydra network. It prefers the `mtlx` render context. A material without an `mtlx` context is read from the universal context, which is supported only for `UsdPreviewSurface` networks.
2. **Convert.** The network becomes a MaterialX document. `UsdPreviewSurface`, `UsdUVTexture`, `UsdTransform2d` and the primvar readers become their MaterialX definitions.
3. **Repair.** Known problems are [repaired in memory](materialx_compatibility.md).
4. **Compile.** Worker threads compile the document through MDL. Compatible materials share one program.

## Textures and primvars

- USD's resolver finds the textures, also in USDZ packages and from [memory](in_memory_textures.md).
- Outside the image, the wrap mode `black` of `UsdUVTexture` gives black with an alpha of 0, before `scale` and `bias`. The image itself ends sharply at its edges. Where the file is missing or is not an image, the texture is its `fallback` everywhere.
- A `UsdUVTexture` without a wrap mode, or with `useMetadata`, takes the modes that its file names: the attributes `wrapS` and `wrapT` (`black`, `clamp`, `repeat` or `mirror`), or OpenImageIO's `wrapmodes`, as in `.tx` files. Without them, the mode is `black`. Raw pixels from [memory](in_memory_textures.md) cannot name modes. The files of a UDIM set are not asked: a set is black around its tiles.
- A texture node of a MaterialX document keeps MaterialX's default: the image repeats.
- A primvar reader whose `varname` is `st`, `st1` or `uv2` reads that coordinate set. Any other name reads the mesh primvar.

## Failures

| Material | Result |
| --- | --- |
| Missing, without a surface output for PrismRT or with one connected to nothing, or with an unsupported network, such as a shader without an `info:id` on `outputs:surface` | The geometry uses `displayColor` and `displayOpacity` |
| Its surface output leads to a prim without a shader, or to a shader whose `info:id` is unknown or, on `outputs:mtlx:surface`, missing | Magenta, with a warning that names the material and the shader |
| Fails to convert or compile | Magenta, with a warning that names the material |

## Caching

- Converted documents and textures go to the [material cache](caches.md). The key includes the graph, the library paths and the contents of the textures.
- Compiled materials stay in memory for the life of the process.
- A material edit in Hydra prepares only that material again. For a changed image file, see [Textures](hydra_internals.md#textures).

## Opacity

Opacity is coverage: each hit is kept or skipped at random with the authored probability. It is not tinted transmission. Emission is also multiplied by the opacity.

## Classification at load time

PrismRT samples each compiled material at a few points to learn what the integrator can skip: whether it transmits light, and whether it is smooth glass. The points do not see the textures, which has two effects:

- A textured material is treated as transmitting if any value of its parameters could make it transmit. Thin-walled materials whose textures never make them transmit, such as leaves, then cost more shadow-ray work with `prism:materials:compileMode` `class`.
- Glass whose roughness comes from a texture can be taken for smooth or rough glass by mistake. The image stays correct but can have more noise.

`tests/hydra/materials_test.cpp` covers the service.
