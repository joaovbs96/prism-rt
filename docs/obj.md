# OBJ

PrismRT loads Wavefront OBJ files and their `.mtl` materials in the command line, the C++ SDK and Python. The usdview of the packages opens them too: each package includes an OpenUSD file format plugin for OBJ. Any OpenUSD build with such a plugin opens them, and PrismRT's Hydra delegate (hdPrism) renders them.

```
PrismRT --scene model.obj --camera-position 0,1,3 --camera-target 0,0.5,0 --output out.png
PrismRT --material model.mtl --output look.png
```

```python
prism.obj.load(scene, "model.obj")
```

The second command shows one MTL material on the [material preview](material_preview.md) scene.

OBJ files open through PrismRT's built-in loader or through a file format plugin of OpenUSD. [Loaders](gltf.md#loaders) says which program uses which, and how to choose: by default it is the plugin where OpenUSD finds one. The sections below describe the built-in loader. The plugin gives the same images, with these differences:

- Maps and `mtllib` files outside the folder of the `.obj` file are skipped as a protection, with a warning. The built-in loader reads them. [Files that the plugins skip](gltf.md#files-that-the-plugins-skip) gives the ways to load them.
- If the OBJ file lies in a `.usdz`, its geometry and materials load, but its textures do not show yet. To see them, open the OBJ file itself, or reference it from a `.usda` file beside it.
- `-colorspace` is ignored, with a warning.
- `map_Ks`, `map_Ns` and bump maps are converted to roughness and normal maps when they are first read.
- All files of an `mtllib` line are read. The built-in loader reads the first one that it finds.
- A displaced quad is refined as one face. The built-in loader splits it into two triangles first.
- The edge between faces with and without displacement stays closed. The built-in loader leaves a gap.
- Bump maps, normal maps and `aniso` read one averaged tangent per vertex. The built-in loader gives each triangle its own tangents, as `--shared-tangents off` does with the plugin.

<figure markdown="span">
  ![The Sponza atrium with coloured curtains, banners and plants, lit by a sunny sky](images/guides/obj_sponza.jpg){ loading=lazy }
  <figcaption markdown="span">An OBJ with its MTL materials: diffuse, bump and alpha-mask maps.
    <span data-k="Device">Vulkan, denoised</span>
    <span data-k="Author">&copy; 2010 Frank Meinl, Crytek</span>
    <span data-k="Licence">[CC BY 3.0](https://creativecommons.org/licenses/by/3.0/)</span>
    <span data-k="Source">"Crytek Sponza", via [Morgan McGuire's Computer Graphics Archive](https://casual-effects.com/data/)</span>
    <span data-k="Environment">"Kloofendal 48d Partly Cloudy (Pure Sky)" from [Poly Haven](https://polyhaven.com/) (CC0), as a sky HDRI with `--env`</span>
  </figcaption>
</figure>

## Materials

Each MTL material becomes a MaterialX `open_pbr_surface` document. There are two models:

- **PBR**, if the material has `Pr`, `Pm` or their maps. `Ks` and `Ns` are not used.
- **Phong**, otherwise. The material is a dielectric, with `roughness = sqrt(2 / (Ns * luminance(Ks) + 2))`. Values below 0.08 become 0.

| MTL | `open_pbr_surface` input | Notes |
| --- | --- | --- |
| `Kd`, `map_Kd` | `base_color` | 0.8 if both are missing |
| `Ks`, `Ns`, `map_Ks`, `map_Ns` | `specular_roughness` | Phong only |
| `Pr`, `map_Pr` | `specular_roughness` | 0.3 if missing |
| `Pm`, `map_Pm` | `base_metalness` | |
| `Ps`, `map_Ps` | `fuzz_weight` | |
| `Pc`, `map_Pc` | `coat_weight` | |
| `Pcr`, `map_Pcr` | `coat_roughness` | |
| `aniso`, `map_aniso` | `specular_roughness_anisotropy` | `anisor` is not supported |
| `Ni` | `specular_ior` | 1 or less becomes 1.5, because exporters write `Ni 1` by default |
| `d`, `Tr`, `map_d` | `geometry_opacity` | `map_d` reads alpha if the image has it, else red |
| `illum` 0, 1 | `specular_weight` 0 | |
| `illum` 4, 9 | `transmission_weight` = 1 - `d` | Glass |
| `illum` 6, 7 | `transmission_weight` 1 | Refracting glass. `d` still cuts out |
| `Tf` | `transmission_color` | Glass only |
| `Ke`, `map_Ke` | `emission_color` | The emitted radiance |
| `norm` | `geometry_normal` | Normal map, +Y up. Takes precedence over `bump` |
| `bump`, `map_bump` | `geometry_normal` | Height map |
| `disp` | Displacement | `-mm base gain` sets the offset and scale |

- A map multiplies its value. A value equal to the default beside a map is ignored, because some exporters write `Kd 0 0 0` next to `map_Kd`.
- Values are linear Rec.709, colour maps sRGB, and other maps data.
- A material that does not compile renders magenta. Faces without a material are grey.

To check one MTL material, render it on the [material preview](material_preview.md) shaderball: `PrismRT --material sponza.mtl --material-name fabric_a`.

<div class="pr-gallery pr-gallery--small" markdown>

<figure markdown="span">
  ![A shaderball in red woven fabric with a gold pattern](images/guides/obj_mtl_fabric.jpg){ loading=lazy }
  <figcaption markdown="span">**`fabric_a`**
    <span data-k="About">A diffuse map</span>
    <span data-k="Geometry">[Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), Chris Rydalch, USD Working Group assets, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Material">`fabric_a` of [Crytek Sponza](https://casual-effects.com/data/), &copy; 2010 Frank Meinl, Crytek, via Morgan McGuire's Computer Graphics Archive, [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/)</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A shaderball in weathered stone](images/guides/obj_mtl_column.jpg){ loading=lazy }
  <figcaption markdown="span">**`column_a`**
    <span data-k="About">Diffuse and bump maps</span>
    <span data-k="Geometry">[Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), Chris Rydalch, USD Working Group assets, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Material">`column_a` of [Crytek Sponza](https://casual-effects.com/data/), &copy; 2010 Frank Meinl, Crytek, via Morgan McGuire's Computer Graphics Archive, [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/)</span>
  </figcaption>
</figure>

</div>

Two materials of "Crytek Sponza", &copy; 2010 Frank Meinl, Crytek ([CC BY 3.0](https://creativecommons.org/licenses/by/3.0/)), via [Morgan McGuire's Computer Graphics Archive](https://casual-effects.com/data/). Rendered with `PrismRT --material sponza.mtl --material-name fabric_a` (and `column_a`), on the CPU, 256 samples per pixel, denoised.

### Map options

| Option | Support |
| --- | --- |
| `-o`, `-s` | Yes, for u and v |
| `-clamp on` | Yes |
| `-imfchan` | Yes. Scalar maps read red by default |
| `-bm` | On `bump` and `norm` |
| `-mm` | On `disp` |
| `-colorspace sRGB\|linear` | Yes (an extension) |
| `-t`, `-boost`, `-blendu`, `-blendv`, `-texres` | No: one warning |

PrismRT looks for maps in the folder of the MTL file, then in the folder of the OBJ file. It warns about a missing map and renders the material without it.

### Bump and displacement

The slope of a `bump` map is per texel: the same `-bm` gives weaker bumps with a higher-resolution map.

`disp` moves the vertices along the normal at load time. `--displacement-level` (default 4, `PRISM_DISPLACEMENT_LEVEL`) and `--displacement-max-faces` control the refinement.

## Known gaps

- `anisor`, `map_Ka`, `refl`, `decal`, `sharpness` and `illum` 10 are not supported. Each gives one warning. `Ka` is ignored.
- Vertex colours are not used.
- An OBJ mesh has one set of texture coordinates.

## Differences from the Adobe plugin

The mapping follows the OBJ plugin of [adobe/USD-Fileformat-plugins](https://github.com/adobe/USD-Fileformat-plugins) (Apache 2.0). No code was copied. PrismRT differs in these points: it reads `illum`, `Tf`, `Ps`, `Pc`, `Pcr` and `aniso`, replaces `Ni` values of 1 or less, reads the alpha channel for `map_d`, and evaluates `bump` as a height map.
