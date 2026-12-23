# Units of media

Subsurface scattering and coloured glass depend on lengths in the material, such as a subsurface radius. The `mediaUnits` setting tells PrismRT in which unit to read them.

| Value | Meaning |
| --- | --- |
| `scene` (default) | In scene units, as authored. The stage's `metersPerUnit` is ignored |
| `auto` | In the unit of the material's specification, converted with the scene's metres per unit |

## Which one to use

- Use **`scene`** when the materials were adjusted by eye, or when you are not sure.
- Use **`auto`** when the materials hold physical values and the stages state their units. It is most useful when assets in different units meet.

In centimetre stages, OpenPBR materials look the same in both modes.

## How to set it

| Where | Media units | Metres per unit |
| --- | --- | --- |
| Command line | `--media-units scene\|auto` | `--meters-per-unit M` |
| Hydra and `RenderSettings` | `prism:materials:mediaUnits` | `prism:materials:metersPerUnit` |
| Environment | `PRISM_MEDIA_UNITS` | |
| C++ | `RendererOptions::materials.mediaUnits` | `SceneOptions::metersPerUnit` |
| Python | `Renderer(media_units=...)` | `create_scene(meters_per_unit=...)` |

Metres per unit is only used in `auto` mode. Its default, 0, takes the scene's own value:

| Scene | Metres per unit |
| --- | --- |
| USD | `metersPerUnit`, or 0.01 if the stage has none |
| glTF, OBJ, and scenes built from C++ or Python | 1 |
| Hydra | 0.01, unless the host sets it |

PrismRT's usdview plugin (`prismUsdview`) and `prism_hydra_render` set the stage's value. Other hosts may not: PrismRT then warns once and assumes centimetres.

## Units in `auto` mode

| Value | Unit |
| --- | --- |
| OpenPBR `subsurface_radius`, `transmission_depth` | Centimetres |
| MaterialX inputs with a `unit` attribute | That unit |
| MaterialX and MDL volume coefficients, and a volume's emission | Per metre |
| Standard Surface `subsurface_radius`, `subsurface_scale`, `transmission_depth` | Metres |
| glTF `attenuationDistance` | Metres |
| Volume `density` (OpenVDB grids, the default volume's extinction) | Per metre |

## Examples

**OpenPBR skin.** A `subsurface_radius` of 0.5 means 0.5 cm in OpenPBR.

| Stage | `scene` | `auto` |
| --- | --- | --- |
| Centimetres | 0.5 cm, correct | 0.5 cm, correct |
| Metres | 0.5 m, far too translucent | 0.5 cm, correct |


<figure class="pr-compare" markdown="span">
  ![A horse statue in wax, almost see-through](../images/guides/media_units_scene.jpg){ loading=lazy data-label="scene" }
  ![The same statue with a waxy look](../images/guides/media_units_auto.jpg){ loading=lazy data-label="auto" }
  <figcaption markdown="span">An OpenPBR wax with a `subsurface_radius` of 0.5 on a statue in a metre stage.
    <span data-k="Device">Vulkan, 256 samples per pixel, denoised</span>
    <span data-k="Author">Poly Haven</span>
    <span data-k="Licence">CC0</span>
    <span data-k="Source">"Horse Statue 01" from [Poly Haven](https://polyhaven.com/a/horse_statue_01)</span>
    <span data-k="About">On a studio backdrop</span>
  </figcaption>
</figure>

**Absorption coefficient.** A MaterialX `absorption_vdf` of 2 means 2 per metre. In this example, a ray crosses 10 cm of the medium in a centimetre stage.

| Mode | Light that passes |
| --- | --- |
| `scene` | Almost none: 2 per centimetre |
| `auto` | 82% |

<figure class="pr-compare" markdown="span">
  ![A 10 cm glass block that renders black](../images/guides/media_units_absorption_scene.jpg){ loading=lazy width="1600" height="1000" data-label="scene" }
  ![The same block, clear with a light grey tint](../images/guides/media_units_absorption_auto.jpg){ loading=lazy width="1600" height="1000" data-label="auto" }
  <figcaption markdown="span">A 10 cm glass block with an `absorption_vdf` of 2 under a `dielectric_bsdf`, in a centimetre stage.
    <span data-k="Device">Vulkan, denoised</span>
    <span data-k="Environment">"Studio Small 09" from [Poly Haven](https://polyhaven.com/a/studio_small_09) (CC0)</span>
  </figcaption>
</figure>

**glTF glass in a centimetre stage.** Referencing a `.gltf` file from a USD stage needs a glTF file format plug-in for USD, such as `usdGltf` from Adobe's [USD-Fileformat-plugins](https://github.com/adobe/USD-Fileformat-plugins). PrismRT's Windows package includes one. The macOS and Linux packages do not, so there this case applies only when such a plug-in is installed. The file has an `attenuationDistance` of 0.05, which means 5 cm. Loaded on its own, the file renders the same in both modes. Referenced into a centimetre stage and scaled by 100:

| Mode | Distance |
| --- | --- |
| `scene` | 0.05 cm: nearly opaque |
| `auto` | 5 cm, correct |

## Limitations

- A stage without `metersPerUnit` counts as centimetres in `auto` mode. Author the value if it is in metres.
- A stage has one unit, so one set of values cannot suit stages of different units. A value tuned by eye for one unit is wrong in the other. `scene` mode reads it in the stage's unit. `auto` mode reads it in the unit of the specification, such as metres for Standard Surface, whatever the stage.
- A `unit` attribute has no effect on colour inputs, such as Standard Surface's `subsurface_radius`, or on the interface inputs of a node graph.
