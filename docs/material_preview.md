# Preview a material

Render a material on a built-in shaderball, without a scene of your own.

```
PrismRT --material look.mtlx --width 1280 --height 1280 --output look.png
```

```python
import prismrt as prism

result = prism.preview_material("look.mtlx", width=1280, height=1280)
prism.io.write("look.png", result)
```

Both give the same image.

<figure markdown="span">
  ![A shaderball in white and blue marble on a numbered grid floor](images/guides/quickstart_marble.jpg){ loading=lazy width="320" }
  <figcaption markdown="span">`assets/materials/standard_surface_marble_solid.mtlx` with `--width 1280 --height 1280`: 1280 × 1280, 2048 samples per pixel at most, adaptive, on the CPU. The file is in the repository's `assets/materials`.
    <span data-k="Geometry">[Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), Chris Rydalch, USD Working Group assets, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Material">`standard_surface_marble_solid.mtlx`, [MaterialX project](https://github.com/AcademySoftwareFoundation/MaterialX), Apache License 2.0</span>
  </figcaption>
</figure>

## Options

| Command line | Python | Meaning |
| --- | --- | --- |
| `--material FILE` | first argument | A `.mtlx` file, a Wavefront `.mtl` file or a ShadingLanguageX `.mxsl` file ([below](#shadinglanguagex)). Python also takes MaterialX text or a `MaterialX.Document` |
| `--material-name NAME` | `material_name` | The material to show; default the first in the file |
| `--width`, `--height` | `width`, `height` | Default 512 |
| `--spp`, `--device` and other render options | `samples`, `device`, and the keywords of `create_session` | As for any render |
| `--export-mtlx FILE` | `export_mtlx` | Writes the MaterialX document made from a `.mtl` or `.mxsl` material |
| | `renderer` | A renderer to reuse |
| | `search_path` | Where to look for textures of a document that has no file |
| | `name` | The name of the material in the scene, for `load_material_preview`; default `preview_material` |
| | `aovs`, `progress` | As in [Python sessions](python.md#images-and-aovs) |

`--material` replaces `--scene`. `--camera*`, `--render-settings` and `--output-dir` do not apply.

## ShadingLanguageX

A `.mxsl` file is [ShadingLanguageX](https://github.com/jakethorn/ShadingLanguageX) source. PrismRT compiles it in memory with mxslc to a MaterialX document, which then renders like any `.mtlx` file; only the document's first material, or the one `--material-name` names, is shown. `#include` and `#library` directives are resolved by mxslc, in the directory of the file first. Textures a source names resolve beside the file, then in `search_path`.

```
PrismRT --material checker.mxsl --export-mtlx checker.mtlx --output checker.png
```

```python
result = prism.preview_material("checker.mxsl")
document = prism.slx.compile("checker.mxsl")          # the MaterialX XML text
```

The command line, Python and C++ run the same compiler, so a file gives the same document everywhere. The document is built from the MaterialX libraries PrismRT itself uses: mxslc reads them only from `slx/libraries/<MaterialX version>` beside the `prism` library, where the build puts a copy (`PRISM_SLX_PATH` names another root). mxslc keeps process-wide state, so PrismRT compiles one source at a time.

SLX support is optional (`PRISM_ENABLE_SLX`, on when mxslc is found; [dependencies](dependencies.md)). A build without it stops with "this build of PrismRT has no ShadingLanguageX support", and `prism.slx.available()` is false. Errors: a missing file, an `#include` that cannot be found or an unknown `--material-name` is "not found" (the last lists the file's materials); a source that does not compile or defines no material is an invalid argument, with mxslc's message and line.

## Textures

A relative texture path is resolved from the file that contains the image node, for example an included `.mtlx`. If the texture is not there, PrismRT looks beside the main document, then in `search_path`, then in `MATERIALX_SEARCH_PATH`. `<UDIM>` paths work.

A missing texture is reported with the paths that were tried, and the image node uses its default value. With `--strict`, PrismRT stops before it renders.

<figure markdown="span">
  ![A shaderball in tiled wood](images/guides/preview_wood.jpg){ loading=lazy width="320" }
  <figcaption markdown="span">`standard_surface_wood_tiled.mtlx`: its textures are found relative to the document.
    <span data-k="Device">CPU, 1600 × 1600, 2048 samples per pixel</span>
    <span data-k="Geometry">[Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), Chris Rydalch, USD Working Group assets, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Material">`standard_surface_wood_tiled.mtlx`, from the examples of the [MaterialX project](https://github.com/AcademySoftwareFoundation/MaterialX), Apache License 2.0; not included with PrismRT</span>
  </figcaption>
</figure>

## Errors

| Problem | Command line | Python |
| --- | --- | --- |
| The file or the material name does not exist | Error, exit status 1 | `NotFoundError` |
| The file cannot be read or has no material | Error, exit status 1 | `InvalidArgumentError` |
| The material does not compile | Magenta image, exit status 1 | Magenta image |

<figure markdown="span">
  ![A magenta shaderball](images/guides/preview_error.jpg){ loading=lazy width="320" }
  <figcaption markdown="span">A document with an unknown node: the material renders magenta, and the command exits with status 1.
    <span data-k="Geometry">[Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), Chris Rydalch, USD Working Group assets, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Material">a document with an unknown node, written for this page, PrismRT, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
  </figcaption>
</figure>

## Several materials

To change the material without loading the scene again, add the preview to a scene of your own:

The preview material is named `preview_material` (the `name` keyword of `load_material_preview`):

```python
renderer = prism.Renderer()
scene = renderer.create_scene()
preview = prism.usd.load_material_preview(scene, "look.mtlx")
scene.commit()
session = renderer.create_session(scene, camera=preview.camera, width=512, height=512)
first = session.render()

scene.update_material("preview_material", kind="materialx_file", path="other.mtlx", material_name="")
scene.commit()
second = session.render()
```

`preview.document_materials` lists the materials of the file. [Example 12](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/12_material_preview) is a complete script. In C++, use `prism::usd::LoadMaterialPreview` (`prism/usd.h`), `prism::obj::LoadMtlMaterial` (`prism/obj.h`) for `.mtl` files and `prism::slx::LoadSlxMaterial` (`prism/slx.h`) for `.mxsl` files; both return a `MaterialDesc` for `LoadMaterialPreview` or `Scene::addMaterial`.

## The scene

The scene is the USD Working Group's [Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall) (CC BY 4.0), with its own camera and lights in a closed box. The material goes on a subdivision surface, so displacement works too. The stand keeps its own materials.

The files are in `resources`, beside the `prism_usd` library. `PRISM_MATERIAL_PREVIEW_SCENE` names another scene with the same prims.

<figure markdown="span">
  ![A plain white shaderball on its grey stand, on a numbered grid floor](images/guides/preview_default.jpg){ loading=lazy width="320" }
  <figcaption markdown="span">The scene with `open_pbr_default.mtlx`. The floor grid is numbered in 4 cm squares.
    <span data-k="Geometry">[Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), Chris Rydalch, USD Working Group assets, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Material">`open_pbr_default.mtlx`, from the examples of the [MaterialX project](https://github.com/AcademySoftwareFoundation/MaterialX), Apache License 2.0</span>
  </figcaption>
</figure>
