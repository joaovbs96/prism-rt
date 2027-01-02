# Sample scenes

Each zip has a scene or a [material](#materials) with all its files, a `README.md` that says how it was made and how to render it, and its licence. Unpack it, open a terminal in its folder and render. For a scene, for example:

```
prismrt --scene YarnSpiral.usda --camera /World/Wide --output yarn.png
```

`prismrt` comes with `pip install prismrt`; the [Quickstart](quickstart.md#sample-scenes) has the command for a package. The packages already contain all of them. Select a picture to see it full screen.

<!-- sample: all -->

<!-- Each scene is a .pr-scene: the title with the download, the picture of its main camera, the
     other cameras as small pictures, then the text. The pictures of one scene are a group in the
     large view (prism.js). A small picture has a width, so the page loads its thumbnail. -->

<div class="pr-scene" markdown>
<div class="pr-scene__head" markdown>
## YarnSpiral
<div class="pr-scene__get" markdown>
CC BY 4.0<br>Scene created with AI assistance
{ .pr-scene__facts }

<!-- sample: yarn-spiral -->
</div>
</div>
<figure class="pr-scene__main" markdown="span">
  ![A ball of striped yarn around a hole, filling the picture](../images/samples/YarnSpiral/Wide.jpg){ loading=lazy }
  <figcaption markdown="span">**YarnSpiral: Wide** <span data-k="Camera">`/World/Wide`</span></figcaption>
</figure>
<div class="pr-scene__more" markdown>
<figure markdown="span">![The hole of the ball from close by](../images/samples/YarnSpiral/CloseUp.jpg){ width="400" loading=lazy }<figcaption markdown="span">**CloseUp** <span data-k="Scene">YarnSpiral</span> <span data-k="Camera">`/World/CloseUp`</span></figcaption></figure>
<figure markdown="span">![Plies, fibres and stray hairs of the yarn](../images/samples/YarnSpiral/Macro.jpg){ width="400" loading=lazy }<figcaption markdown="span">**Macro** <span data-k="Scene">YarnSpiral</span> <span data-k="Camera">`/World/Macro`</span></figcaption></figure>
<figure markdown="span">![Yellow strands seen from low above them](../images/samples/YarnSpiral/LowYellow.jpg){ width="400" loading=lazy }<figcaption markdown="span">**LowYellow** <span data-k="Scene">YarnSpiral</span> <span data-k="Camera">`/World/LowYellow`</span></figcaption></figure>
<figure markdown="span">![The ball of yarn, upright](../images/samples/YarnSpiral/Portrait.jpg){ width="400" loading=lazy }<figcaption markdown="span">**Portrait** <span data-k="Scene">YarnSpiral</span> <span data-k="Camera">`/World/Portrait`</span></figcaption></figure>
<figure markdown="span">![Hairs lit at the edge of the strands](../images/samples/YarnSpiral/EdgeLight.jpg){ width="400" loading=lazy }<figcaption markdown="span">**EdgeLight** <span data-k="Scene">YarnSpiral</span> <span data-k="Camera">`/World/EdgeLight`</span></figcaption></figure>
<figure markdown="span">![The ring of yarn from the side](../images/samples/YarnSpiral/Side.jpg){ width="400" loading=lazy }<figcaption markdown="span">**Side** <span data-k="Scene">YarnSpiral</span> <span data-k="Camera">`/World/Side`</span></figcaption></figure>
</div>

A ball of self-striping yarn, about 9.5 cm across, seen into its centre.

- **Geometry:** hair curves (USD `BasisCurves`): about 52,000 short pieces of plied yarn, all instances of 22 different ones, and about 1,500 stray hairs.
- **Material:** the MaterialX hair shader `chiang_hair_bsdf`. A node graph works out the stripes and the pale flecks along the thread; there are no textures.
- **Light and camera:** five area lights, a soft dome light, and depth of field.
- **How it was made:** a program winds the thread like a ball winder. The yarn solver [YarnBall](https://github.com/jerry060599/YarnBall) then lets it settle, so that the loops lie against each other as real yarn does, and the line is covered with fibres ([step by step](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/YarnSpiral/README.md)).
- **Rendering:** slow, because of the many fine fibres.

Guide: [Curves and hair](../curves.md).
</div>

<div class="pr-scene" markdown>
<div class="pr-scene__head" markdown>
## Cloud
<div class="pr-scene__get" markdown>
CC BY 4.0<br>Scene created with AI assistance
{ .pr-scene__facts }

<!-- sample: cloud -->
</div>
</div>
<figure class="pr-scene__main" markdown="span">
  ![A valley between two walls of cloud, lit pink by the evening sun](../images/samples/Cloud/Inside.jpg)
  <figcaption markdown="span">**Cloud: Inside** <span data-k="Camera">`/World/Inside`</span></figcaption>
</figure>
<div class="pr-scene__more" markdown>
<figure markdown="span">![The valley of clouds from above](../images/samples/Cloud/High.jpg){ width="400" loading=lazy }<figcaption markdown="span">**High** <span data-k="Scene">Cloud</span> <span data-k="Camera">`/World/High`</span></figcaption></figure>
<figure markdown="span">![Two towers of cloud from close above the deck](../images/samples/Cloud/Low.jpg){ width="400" loading=lazy }<figcaption markdown="span">**Low** <span data-k="Scene">Cloud</span> <span data-k="Camera">`/World/Low`</span></figcaption></figure>
<figure markdown="span">![A tower of cloud behind the top of a cloud wall](../images/samples/Cloud/Crest.jpg){ width="400" loading=lazy }<figcaption markdown="span">**Crest** <span data-k="Scene">Cloud</span> <span data-k="Camera">`/World/Crest`</span></figcaption></figure>
<figure markdown="span">![Lit rims of cloud against the sky](../images/samples/Cloud/Rims.jpg){ width="400" loading=lazy }<figcaption markdown="span">**Rims** <span data-k="Scene">Cloud</span> <span data-k="Camera">`/World/Rims`</span></figcaption></figure>
<figure markdown="span">![The edge of a cloud wall through a long lens](../images/samples/Cloud/Edge.jpg){ width="400" loading=lazy }<figcaption markdown="span">**Edge** <span data-k="Scene">Cloud</span> <span data-k="Camera">`/World/Edge`</span></figcaption></figure>
<figure markdown="span">![The whole valley of clouds](../images/samples/Cloud/UltraWide.jpg){ width="400" loading=lazy }<figcaption markdown="span">**UltraWide** <span data-k="Scene">Cloud</span> <span data-k="Camera">`/World/UltraWide`</span></figcaption></figure>
</div>

A valley between two walls of cloud in the evening sun.

- **Volumes:** seven USD `Volume` prims that read OpenVDB files (`OpenVDBAsset`). One unit is one kilometre.
- **Material:** a MaterialX volume, `volume` with `anisotropic_vdf`. It scatters all light and absorbs none, mostly forwards; `geompropvalue` reads the density.
- **Light and camera:** a distant light for the sun, a painted sky on a dome light, and depth of field.
- **How it was made:** a small C++ program writes the clouds as voxels, from big bubbles of rising air down to small billows. It is part of the download ([step by step](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/Cloud/README.md)).
- **Rendering:** the slowest of the scenes, because light scatters many times in a cloud. For a quick look, add `--width 640 --height 360 --spp 32`.

Guide: [Volumes](../volumes.md).
</div>

<div class="pr-scene" markdown>
<div class="pr-scene__head" markdown>
## GlassMugOfBeads
<div class="pr-scene__get" markdown>
CC BY 4.0<br>Scene created with AI assistance
{ .pr-scene__facts }

<!-- sample: glass-mug-of-beads -->
</div>
</div>
<figure class="pr-scene__main" markdown="span">
  ![A glass mug full of coloured beads on a dark table](../images/samples/GlassMugOfBeads/Camera.jpg){ loading=lazy }
  <figcaption markdown="span">**GlassMugOfBeads** <span data-k="Camera">`/World/Camera`</span></figcaption>
</figure>

A glass mug of gel beads on a dark table.

- **Geometry:** a mesh mug, and USD `Sphere` prims for the beads, which PrismRT renders as exact spheres.
- **Material:** OpenPBR glass and gel. The beads get their colour from absorption inside them, so thick parts are darker.
- **Light and camera:** three area lights, one of them linked to the mug alone (USD light linking), and depth of field.
- **Rendering:** light passes many surfaces here, so it takes longer than the simple scenes.
</div>

<div class="pr-scene" markdown>
<div class="pr-scene__head" markdown>
## Dandelions
<div class="pr-scene__get" markdown>
CC BY 4.0, sky CC0<br>Scene created with AI assistance
{ .pr-scene__facts }

<!-- sample: dandelions -->
</div>
</div>
<figure class="pr-scene__main" markdown="span">
  ![White dandelion seed heads before green grass](../images/samples/Dandelions/Main.jpg){ loading=lazy }
  <figcaption markdown="span">**Dandelions: Main** <span data-k="Camera">`/World/Main`</span></figcaption>
</figure>
<div class="pr-scene__more" markdown>
<figure markdown="span">![A green hill full of dandelions under a blue sky](../images/samples/Dandelions/Wide.jpg){ width="400" loading=lazy }<figcaption markdown="span">**Wide** <span data-k="Scene">Dandelions</span> <span data-k="Camera">`/World/Wide`</span></figcaption></figure>
<figure markdown="span">![Dandelions seen from the grass against the blue sky](../images/samples/Dandelions/Low.jpg){ width="400" loading=lazy }<figcaption markdown="span">**Low** <span data-k="Scene">Dandelions</span> <span data-k="Camera">`/World/Low`</span></figcaption></figure>
<figure markdown="span">![One seed head from close by, with single hairs](../images/samples/Dandelions/Macro.jpg){ width="400" loading=lazy }<figcaption markdown="span">**Macro** <span data-k="Scene">Dandelions</span> <span data-k="Camera">`/World/Macro`</span></figcaption></figure>
<figure markdown="span">![A thick corner of the meadow from above](../images/samples/Dandelions/Above.jpg){ width="400" loading=lazy }<figcaption markdown="span">**Above** <span data-k="Scene">Dandelions</span> <span data-k="Camera">`/World/Above`</span></figcaption></figure>
<figure markdown="span">![Dandelions in the grass, upright](../images/samples/Dandelions/Portrait.jpg){ width="400" loading=lazy }<figcaption markdown="span">**Portrait** <span data-k="Scene">Dandelions</span> <span data-k="Camera">`/World/Portrait`</span></figcaption></figure>
</div>

A hill full of dandelion seed heads in low sun.

- **Geometry:** each seed has its own parasol of fine hairs, made of USD curves. Seeds are instances in the heads, and plants and tufts of grass are instances on the hill (`PointInstancer`).
- **Material:** the MaterialX hair shader for the hairs, OpenPBR for the rest. Stems and grass are thin, so some light goes through them.
- **Light and camera:** a distant light for the sun, a dome light for the sky, and depth of field.
- **How it was made:** a small Python program grows the plants. It is part of the download ([step by step](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/Dandelions/README.md)).
- **Sky:** changed from Poly Haven's [Rustig Koppie (Pure Sky)](https://polyhaven.com/a/rustig_koppie_puresky) by Greg Zaal, sky edits by Jarod Guest, under CC0 1.0.
- **Rendering:** the hairs are much thinner than a pixel, so it needs many samples.

Guide: [Curves and hair](../curves.md).
</div>

<div class="pr-scene" markdown>
<div class="pr-scene__head" markdown>
## InOneWeekend
<div class="pr-scene__get" markdown>
CC BY 4.0
{ .pr-scene__facts }

<!-- sample: in-one-weekend -->
</div>
</div>
<figure class="pr-scene__main" markdown="span">
  ![Many small coloured spheres around three large ones](../images/samples/InOneWeekend/Camera.jpg){ loading=lazy }
  <figcaption markdown="span">**InOneWeekend** <span data-k="Camera">`/World/Camera`</span></figcaption>
</figure>

The last picture of the book [*Ray Tracing in One Weekend*](https://raytracing.github.io/books/RayTracingInOneWeekend.html) by Peter Shirley, Trevor David Black and Steve Hollasch as a USD scene. The sky is a gradient after the one in the book.

- **Geometry:** 485 USD `Sphere` prims, which PrismRT renders as exact spheres.
- **Material:** OpenPBR glass, metal and matte surfaces.
- **Light and camera:** the sky on a dome light, and a little depth of field.
- **Rendering:** quick.
</div>

<div class="pr-scene" markdown>
<div class="pr-scene__head" markdown>
## CornellBox
<div class="pr-scene__get" markdown>
CC BY 4.0
{ .pr-scene__facts }

<!-- sample: cornell-box -->
</div>
</div>
<figure class="pr-scene__main" markdown="span">
  ![A box with a green and a red wall, two grey blocks and a ceiling light](../images/samples/CornellBox/Camera.jpg){ loading=lazy }
  <figcaption markdown="span">**CornellBox** <span data-k="Camera">`/World/Camera`</span></figcaption>
</figure>

The Cornell box, a classic test of light that bounces between walls, with the measures and colours of the book [*Ray Tracing: The Next Week*](https://raytracing.github.io/books/RayTracingTheNextWeek.html) by Peter Shirley, Trevor David Black and Steve Hollasch.

- **Geometry:** eight small meshes.
- **Material:** four OpenPBR surfaces (MaterialX): matte green, red and white, and one that emits light for the lamp.
- **Rendering:** quick.
</div>

<div class="pr-scene" markdown>
<div class="pr-scene__head" markdown>
## BackdropToys
<div class="pr-scene__get" markdown>
CC BY 4.0<br>Scene created with AI assistance
{ .pr-scene__facts }

<!-- sample: backdrop-toys -->
</div>
</div>
<figure class="pr-scene__main" markdown="span">
  ![A red ball, a yellow ball and a blue cube on a white backdrop](../images/samples/BackdropToys/Camera.jpg){ loading=lazy }
  <figcaption markdown="span">**BackdropToys** <span data-k="Camera">`/World/Camera`</span></figcaption>
</figure>

Three toys on the studio backdrop.

- **Geometry:** two USD `Sphere` prims and a `Cube`.
- **Material:** three `UsdPreviewSurface` materials, red, yellow and blue, with a soft gloss.
- **Light:** the scene has none of its own. Its render settings turn on PrismRT's [studio backdrop](../backdrop.md), which brings floor and lights.
- **Rendering:** quick.
</div>

<div class="pr-scene" markdown>
<div class="pr-scene__head" markdown>
## BackdropWalls
<div class="pr-scene__get" markdown>
CC BY 4.0<br>Scene created with AI assistance
{ .pr-scene__facts }

<!-- sample: backdrop-walls -->
</div>
</div>
<figure class="pr-scene__main" markdown="span">
  ![A yellow, a red and a green wall on a grey backdrop](../images/samples/BackdropWalls/Camera.jpg){ loading=lazy }
  <figcaption markdown="span">**BackdropWalls** <span data-k="Camera">`/World/Camera`</span></figcaption>
</figure>

Three coloured walls on the studio backdrop, and the light they throw onto it.

- **Geometry:** three USD `Cube` prims.
- **Material:** three `UsdPreviewSurface` materials, red, yellow and green, almost matte.
- **Light:** from PrismRT's [studio backdrop](../backdrop.md), which the scene's render settings turn on.
- **Rendering:** quick.
</div>

<div class="pr-scene" markdown>
<div class="pr-scene__head" markdown>
## QuadTest
<div class="pr-scene__get" markdown>
CC BY 4.0
{ .pr-scene__facts }

<!-- sample: quad-test -->
</div>
</div>
<figure class="pr-scene__main" markdown="span">
  ![Five green squares under a pale sky](../images/samples/QuadTest/Camera.jpg){ loading=lazy }
  <figcaption markdown="span">**QuadTest** <span data-k="Camera">`/World/Camera`</span></figcaption>
</figure>

Five green quads under a sky: a very small scene for a first try. They stand as in the book [*Ray Tracing: The Next Week*](https://raytracing.github.io/books/RayTracingTheNextWeek.html) by Peter Shirley, Trevor David Black and Steve Hollasch.

- **Geometry:** five meshes of one quad each.
- **Material:** OpenPBR surfaces (MaterialX), all the same matte green.
- **Light:** a gradient sky on a dome light.
- **Rendering:** quick.
</div>

## Materials

A material is a MaterialX file without a scene. In its folder, render it on PrismRT's own [shaderball](../material_preview.md):

```
prismrt --material open_pbr_car_paint.mtlx --output paint.png
```

[PrismRT Viewer](../viewer.md) opens the file too.

<div class="pr-scene" markdown>
<div class="pr-scene__head" markdown>
### open_pbr_car_paint
<div class="pr-scene__get" markdown>
CC BY 4.0<br>Material created with AI assistance
{ .pr-scene__facts }

<!-- sample: open-pbr-car-paint -->
</div>
</div>
<figure class="pr-scene__main" markdown="span">
  ![A shaderball with a red metallic paint](../images/samples/materials/open_pbr_car_paint.jpg){ loading=lazy }
  <figcaption markdown="span">**open_pbr_car_paint** <span data-k="Geometry">[Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), Chris Rydalch, USD Working Group assets, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span></figcaption>
</figure>

A red car paint with metallic flakes under a smooth clear coat.

- **Material:** an OpenPBR surface. The flakes come from MaterialX noise nodes; there are no textures.
- **Settings:** the colours and the roughness of the paint and the flakes, and the size, number and tilt of the flakes, are inputs of its node graph.
- **Rendering:** quick.

Guides: [Author a material](../materials_tutorial.md), [Preview a material](../material_preview.md).
</div>
