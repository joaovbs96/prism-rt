# Author a material

Write a MaterialX material, preview it, bind it in a USD scene and render the scene. In the PrismRT package, run `prism_render.bat` (Windows) or `./prism_render.sh` instead of `PrismRT`.

## 1. Write the material

Save this as `my_glaze.mtlx`. It is a blue surface under a clear coat.

```xml
<?xml version="1.0"?>
<materialx version="1.39" colorspace="lin_rec709">
  <open_pbr_surface name="SR_glaze" type="surfaceshader">
    <input name="base_color" type="color3" value="0.05, 0.25, 0.55" />
    <input name="specular_roughness" type="float" value="0.3" />
    <input name="coat_weight" type="float" value="1.0" />
    <input name="coat_roughness" type="float" value="0.02" />
  </open_pbr_surface>
  <surfacematerial name="Glaze" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="SR_glaze" />
  </surfacematerial>
</materialx>
```

- A `surfacematerial` node points to a surface shader. For example `open_pbr_surface`, `standard_surface` or `gltf_pbr`.
- An input that you do not set has the default value of the shader.
- `colorspace` is the colour space of the values in the file.

## 2. Preview it

```
PrismRT --material my_glaze.mtlx --width 1280 --height 1280 --output look.png
```

This renders the [material preview](material_preview.md) scene, by default at 512 × 512 (here 1280 × 1280, with `--width` and `--height`) with up to 2048 samples per pixel. Add `--spp 64` for a faster, noisier preview. If the file has several materials, select one with `--material-name NAME`.

<figure markdown="span">
  ![The shaderball in the blue glaze of the tutorial](images/guides/tutorial_look.jpg){ loading=lazy }
  <figcaption markdown="span">`look.png`: the glaze on the [material preview](material_preview.md) shaderball.
    <span data-k="Device">CPU, 1280 × 1280, 2048 samples per pixel</span>
    <span data-k="Geometry">[Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), Chris Rydalch, USD Working Group assets, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Material">`my_glaze.mtlx`, written for this tutorial, PrismRT, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
  </figcaption>
</figure>

## 3. Bind it in USD

Save this as `scene.usda` beside the `.mtlx` file:

```usda
#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 1
    upAxis = "Y"
)

def Xform "World"
{
    def Camera "Camera"
    {
        float focalLength = 50
        float horizontalAperture = 36
        float verticalAperture = 24
        double3 xformOp:translate = (0, 0, 4)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Sphere "Ball" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        double radius = 1
        rel material:binding = </World/Looks/Glaze>
    }

    def Scope "Looks" (
        prepend references = @./my_glaze.mtlx@</MaterialX/Materials>
    )
    {
    }
}
```

- `Looks` references `/MaterialX/Materials` in the `.mtlx` file. Each `surfacematerial` becomes a `Material` prim there.
- `material:binding` on the sphere points to that prim.
- The scene has no lights, so PrismRT adds the [default dome](site/usd_support.md#default-dome).

## 4. Render it

```
PrismRT --scene scene.usda --camera /World/Camera --spp 64 --output ball.png
```

The log line `1 MaterialX material(s) for 1 bound USD material(s): 1 compiled` confirms that PrismRT found the material.

<figure markdown="span">
  ![A blue glazed sphere](images/guides/tutorial_ball.jpg){ loading=lazy }
  <figcaption markdown="span">`ball.png`: the sphere of `scene.usda` with the glaze, at 64 samples per pixel on the CPU.</figcaption>
</figure>

In usdview, run `usdview.bat scene.usda` from the Windows package or `./usdview.sh scene.usda` from the others. After you edit the `.mtlx` file, use **File > Reopen Stage**. See [Hydra render delegate](hydra.md).

In Python:

```python
import prismrt as prism

renderer = prism.Renderer()
scene = renderer.create_scene()
prism.usd.load(scene, "scene.usda")
result = prism.render(scene, "/World/Camera", width=512, height=512, samples=64)
prism.io.write("ball.png", result)
```

## If it renders magenta

The material did not load or compile. The log names the material and the reason.

- Look for a misspelled input or node name, a type mismatch, or a texture path that does not exist. Texture paths are relative to the file that contains them.
- Set `PRISM_MDL_VERBOSE=1` to see all MaterialX and MDL messages.
- Use `--strict` to stop with an error instead.

## Next

- `assets/materials/` has two larger examples: `standard_surface_marble_solid.mtlx` and `open_pbr_car_paint.mtlx`.
- [Material support](site/materials/support.md) lists the material sources.
- [MaterialX compatibility](materialx_compatibility.md) explains the repairs PrismRT makes when it loads a document.
