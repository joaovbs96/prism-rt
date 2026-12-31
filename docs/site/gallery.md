---
title: Gallery
description: Images rendered with PrismRT, with their devices, authors and licences.
hide:
  - navigation
  - toc
---
# Gallery

<!-- Each image is a figure: a title, then fields (Device, Author, Licence, Source, About).
     The page shows the author and licence under the image and every field in the large view;
     without JavaScript it shows every field. tools/site/hooks.py adds the image sizes, the links
     and the slider labels (data-label), and the ratio of the videos. The images and videos come from the images repository (tools/docs/fetch_images.py). -->

<p class="pr-wide" markdown="span">Select an image for a larger view and its details. All were rendered with PrismRT; some went through the [denoiser](../denoising.md). Third-party scenes are not part of the repository. The pbrt and Mitsuba scenes were loaded through the [scene plugins](../scene_plugins.md).</p>

## Scenes

<div class="pr-gallery pr-gallery--large" markdown>

<figure markdown="span">
  ![Eggs of gold, crystal, marble, lava rock and glass in a tray on an orange tiled countertop](../images/materialeggs_countertop.webp){ loading=lazy }
  <figcaption markdown="span">**MaterialEggs countertop**
    <span data-k="Device">Vulkan</span>
    <span data-k="Author">stehrani3d</span>
    <span data-k="Licence">MIT</span>
    <span data-k="Source">[MaterialEggs](https://github.com/stehrani3d/MaterialEggs)</span>
    <span data-k="Environment">HDRI courtesy of [Poly Haven](https://polyhaven.com/) (CC0; credit to Sergej Majboroda and Greg Zaal, as the MaterialEggs README gives it)</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A kitchen with a window, a pendant lamp and a dining table](../images/gallery/country_kitchen.jpg){ loading=lazy }
  <figcaption markdown="span">**Country Kitchen**
    <span data-k="Device">Vulkan, 1024 samples per pixel, denoised</span>
    <span data-k="Author">Jay-Artist</span>
    <span data-k="Licence">[CC BY 3.0](https://creativecommons.org/licenses/by/3.0/)</span>
    <span data-k="Changes">Converted to USD by the Mitsuba plugin at load time</span>
    <span data-k="Source">[Blend Swap](http://www.blendswap.com/blends/view/42851), via [Benedikt Bitterli's rendering resources](https://benedikt-bitterli.me/resources/), as a Mitsuba scene</span>
  </figcaption>
</figure>

</div>

<div class="pr-gallery" markdown>

<figure markdown="span">
  ![A wooden staircase seen through an arch](../images/gallery/wooden_staircase.jpg){ loading=lazy }
  <figcaption markdown="span">**The Wooden Staircase**
    <span data-k="Device">Vulkan, 1024 samples per pixel, denoised</span>
    <span data-k="Author">Wig42</span>
    <span data-k="Licence">[CC BY 3.0](https://creativecommons.org/licenses/by/3.0/)</span>
    <span data-k="Changes">Converted to USD by the Mitsuba plugin at load time</span>
    <span data-k="Source">[Blend Swap](http://www.blendswap.com/blends/view/77668), via [Benedikt Bitterli's rendering resources](https://benedikt-bitterli.me/resources/), as a Mitsuba scene</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![Olives on a glass dish under a glass cover with thin-film colours, shot close with a shallow depth of field](../images/gallery/iridescent_dish_olives.jpg){ loading=lazy }
  <figcaption markdown="span">**Iridescent Dish with Olives**
    <span data-k="Device">Vulkan, 1024 samples per pixel, denoised</span>
    <span data-k="Author">Wayfair, LLC, artist Eric Chadwick</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Changes">Converted to USD; the olives subdivided (Loop, two levels) after welding their seams</span>
    <span data-k="Source">From the [Khronos glTF Sample Assets](https://github.com/KhronosGroup/glTF-Sample-Assets)</span>
    <span data-k="About">On a studio backdrop; softboxes linked to the cover show its thin-film iridescence, 100 mm lens at f/3.5</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![The shaderball with a blue and white marble](../images/gallery/shaderball_marble.jpg){ loading=lazy }
  <figcaption markdown="span">**Shaderball, marble**
    <span data-k="Device">CPU, 1024 samples per pixel, denoised</span>
    <span data-k="Geometry">[Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), Chris Rydalch, USD Working Group assets, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Material">`standard_surface_marble_solid.mtlx`, [MaterialX project](https://github.com/AcademySoftwareFoundation/MaterialX), Apache License 2.0</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![The Cornell box with a green left wall, a red right wall and two boxes](../images/gallery/cornell.jpg){ loading=lazy }
  <figcaption markdown="span">**Cornell box**
    <span data-k="Device">CPU, 2048 samples per pixel, denoised</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Source">[`CornellBox`](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/CornellBox/README.md) in the samples repository</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A white BMW M6 coupe on a dark floor](../images/gallery/bmw_m6.jpg){ loading=lazy }
  <figcaption markdown="span">**BMW M6 2006**
    <span data-k="Device">Vulkan, 1024 samples per pixel, denoised</span>
    <span data-k="Author">tyrant monkey</span>
    <span data-k="Licence">CC0</span>
    <span data-k="Source">[Blend Swap](http://www.blendswap.com/blends/view/3557), from [pbrt-v4-scenes](https://github.com/mmp/pbrt-v4-scenes), as a pbrt scene</span>
    <span data-k="Environment">"Sunflowers" by Sergej Majboroda ([Poly Haven](https://polyhaven.com/a/sunflowers), CC0), which lights the car but is not visible in the background</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![Water poured into a glass, with ice cubes beside it](../images/gallery/glass_of_water.jpg){ loading=lazy }
  <figcaption markdown="span">**Glass of Water**
    <span data-k="Device">Vulkan, 2048 samples per pixel, denoised</span>
    <span data-k="Author">aXel</span>
    <span data-k="Licence">CC0</span>
    <span data-k="Source">[Benedikt Bitterli's rendering resources](https://benedikt-bitterli.me/resources/), as a Mitsuba scene</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A clear glass mug full of red, orange, amber and smoky glass beads on a dark wooden table](../images/gallery/glass_mug_beads.jpg){ loading=lazy }
  <figcaption markdown="span">**Glass mug of beads**
    <span data-k="Device">CPU, 1024 samples per pixel, denoised</span>
    <span data-k="Author">PrismRT; created with AI assistance and reviewed and edited by the author</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Source">[`GlassMugOfBeads`](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/GlassMugOfBeads/README.md) in the samples repository</span>
    <span data-k="About">A glass mug of coloured absorbing beads in a dark room, with OpenPBR glass, a warm key light, a warm fill and a rim light linked to the mug and the beads only, seen through an 85 mm lens at f/16</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A valley between two walls of cloud in the evening sun](../images/gallery/cloud.jpg){ loading=lazy }
  <figcaption markdown="span">**Clouds in the evening sun**
    <span data-k="Device">CPU, 128 samples per pixel, denoised</span>
    <span data-k="Author">PrismRT; created with AI assistance and reviewed and edited by the author</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/), copyright 2026 João Vítor Silva</span>
    <span data-k="Source">[`Cloud`](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/Cloud/README.md) in the samples repository</span>
    <span data-k="About">[OpenVDB volumes](../volumes.md) with a MaterialX volume material and up to 256 volume bounces, lit by a low sun and an evening sky. The [sample scenes page](samples.md#cloud) has more views</span>
  </figcaption>
</figure>

<figure class="pr-compare" markdown="span">
  ![A ball of striped yarn around a hole, filling the picture](../images/gallery/yarn_spiral.jpg){ loading=lazy data-label="Wide" }
  ![A close view of the hole, with single fibres](../images/gallery/yarn_spiral_closeup.jpg){ loading=lazy data-label="Close-up" }
  <figcaption markdown="span">**Ball of yarn**
    <span data-k="Author">PrismRT; scene created with AI assistance and reviewed and edited by the author. The thread was settled with [YarnBall](https://github.com/jerry060599/YarnBall), a yarn solver by Jerry Hsu</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/), copyright 2026 João Vítor Silva</span>
    <span data-k="Source">In the samples repository, `scenes/YarnSpiral` ([how it was made and credits](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/YarnSpiral/README.md))</span>
    <span data-k="About">Instanced [hair curves](../curves.md) with the MaterialX hair material and depth of field</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![White dandelion seed heads before green grass](../images/samples/Dandelions/Main.jpg){ loading=lazy }
  <figcaption markdown="span">**Dandelions**
    <span data-k="Device">CPU, 512 samples per pixel, denoised</span>
    <span data-k="Author">PrismRT; scene created with AI assistance and reviewed and edited by the author</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/), copyright 2026 João Vítor Silva</span>
    <span data-k="Source">[`Dandelions`](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/Dandelions/README.md) in the samples repository</span>
    <span data-k="Environment">Changed from "Rustig Koppie (Pure Sky)" by Greg Zaal, sky edits by Jarod Guest ([Poly Haven](https://polyhaven.com/a/rustig_koppie_puresky), CC0)</span>
    <span data-k="About">Seed heads made of [hair curves](../curves.md), instanced on a hill, with the MaterialX hair material and depth of field. The [sample scenes page](samples.md#dandelions) has more views</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![Four plates reflecting three spherical lights of different sizes](../images/gallery/veach_mis.jpg){ loading=lazy }
  <figcaption markdown="span">**Veach, MIS**
    <span data-k="Device">Vulkan, 2048 samples per pixel, denoised</span>
    <span data-k="Author">Benedikt Bitterli</span>
    <span data-k="Licence">CC0</span>
    <span data-k="Source">[Benedikt Bitterli's rendering resources](https://benedikt-bitterli.me/resources/), as a Mitsuba scene</span>
    <span data-k="About">After the scene of Veach's thesis</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A field of coloured spheres on a grey ground](../images/gallery/inoneweekend.jpg){ loading=lazy }
  <figcaption markdown="span">**In One Weekend**
    <span data-k="Device">Vulkan, 1024 samples per pixel, denoised</span>
    <span data-k="Author">PrismRT, after Peter Shirley</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Source">[`InOneWeekend`](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/InOneWeekend/README.md) in the samples repository</span>
    <span data-k="About">After the final scene of [_Ray Tracing in One Weekend_](https://raytracing.github.io/) by Peter Shirley, Trevor David Black and Steve Hollasch, with analytic spheres and depth of field</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A ceramic and gold lion statue on a dark backdrop with a warm key light](../images/gallery/lion_dark.jpg){ loading=lazy }
  <figcaption markdown="span">**MaterialX Lion**
    <span data-k="Device">Vulkan, 256 samples per pixel, denoised</span>
    <span data-k="Author">Alex Liu, Zhelong Xu and Andrea Weidlich</span>
    <span data-k="Source">MaterialX Lion by NVIDIA, contributed to the Digital Production Example Library</span>
    <span data-k="Licence">ASWF Digital Assets License v1.1. MaterialX Teapot and Lion Copyright 2026 NVIDIA Corporation.</span>
    <span data-k="Environment">"Brown Photostudio 01" from [Poly Haven](https://polyhaven.com/a/brown_photostudio_01) (CC0)</span>
    <span data-k="About">On a backdrop made with `tools/site/make_backdrop.py`</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![An old oil lantern seen from the front, throwing caustics on the wall and floor](../images/gallery/lantern_front.jpg){ loading=lazy }
  <figcaption markdown="span">**Lantern**
    <span data-k="Device">Vulkan, 4096 samples per pixel, caustic pass, denoised</span>
    <span data-k="Author">[Poly Haven](https://polyhaven.com/)</span>
    <span data-k="Licence">CC0</span>
    <span data-k="Source">[Lantern 01](https://polyhaven.com/a/Lantern_01), from the USD versions of Poly Haven models</span>
    <span data-k="About">The caustics come from the textured glass</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A close-up of a black marble rook with a brass band, beside a knight and a pawn on the Open Chess Set board, with a shallow depth of field](../images/gallery/open_chess_set.jpg){ loading=lazy }
  <figcaption markdown="span">**The Open Chess Set**
    <span data-k="Device">Metal, 3840 × 2160 shown at 1920 × 1080, 1024 samples per pixel, denoised</span>
    <span data-k="Author">[USD Working Group](https://github.com/usd-wg/assets), Academy Software Foundation</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Source">"The Open Chess Set" of the USD Working Group assets</span>
    <span data-k="Environment">"Studio Small 08" from [Poly Haven](https://polyhaven.com/a/studio_small_08) (CC0)</span>
    <span data-k="About">A 100 mm lens at f/2.8 on a studio backdrop made with `tools/site/make_backdrop.py`</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A cluttered children's craft table with a toy plane made from a plastic bottle, a lamp, paint tubes and two wooden chairs](../images/gallery/openpbr_playground.jpg){ loading=lazy }
  <figcaption markdown="span">**OpenPBR Shader Playground**
    <span data-k="Device">Vulkan, 1024 samples per pixel, denoised</span>
    <span data-k="Author">Adobe</span>
    <span data-k="Licence">[ASWF Digital Assets License v1.1](https://github.com/DigitalProductionExampleLibrary/OpenPBRShaderPlayground/blob/main/LICENSE.md). OpenPBR Shader Playground Copyright 2024 Adobe. All rights reserved.</span>
    <span data-k="Source">[OpenPBR Shader Playground](https://github.com/DigitalProductionExampleLibrary/OpenPBRShaderPlayground), Digital Production Example Library</span>
    <span data-k="About">OpenPBR materials, close view of the chair seat</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A red sports car on a grey ground](../images/gallery/sportscar.jpg){ loading=lazy }
  <figcaption markdown="span">**Sportscar**
    <span data-k="Device">Vulkan, 512 samples per pixel, denoised</span>
    <span data-k="Author">Yasutoshi Mori</span>
    <span data-k="Licence">[CC BY 2.0](https://creativecommons.org/licenses/by/2.0/)</span>
    <span data-k="Changes">The body paint changed to `assets/materials/open_pbr_car_paint.mtlx`; converted to USD by the pbrt plugin at load time</span>
    <span data-k="Source">[pbrt-v4-scenes](https://github.com/mmp/pbrt-v4-scenes), as a pbrt scene</span>
    <span data-k="About">The scene's measured materials are approximated by OpenPBR lobes in the pbrt plugin</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A glass dragon with rainbow dispersion in front of a checkered cloth](../images/gallery/dragon.jpg){ loading=lazy }
  <figcaption markdown="span">**Dragon with dispersion**
    <span data-k="Device">Vulkan, 1024 samples per pixel, denoised</span>
    <span data-k="Author">Dragon: Stanford University Computer Graphics Laboratory; converted by Morgan McGuire's Computer Graphics Archive. Cloth backdrop: Adobe (CC0)</span>
    <span data-k="Licence">Stanford 3D Scanning Repository terms: non-commercial use, with this acknowledgement</span>
    <span data-k="Source">DragonDispersion from the [Khronos glTF Sample Assets](https://github.com/KhronosGroup/glTF-Sample-Assets)</span>
    <span data-k="Environment">"Photo Studio Loft Hall" from [Poly Haven](https://polyhaven.com/a/photo_studio_loft_hall) (CC0)</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A painter's attic studio with a skylight, a table and an easel](../images/gallery/watercolor.jpg){ loading=lazy }
  <figcaption markdown="span">**Watercolor**
    <span data-k="Device">Vulkan, 512 samples per pixel, denoised</span>
    <span data-k="Author">[Angelo Ferretti](https://www.lucydreams.it)</span>
    <span data-k="Licence">[CC BY-ND 2.0](https://creativecommons.org/licenses/by-nd/2.0/)</span>
    <span data-k="Changes">None: the unmodified scene, loaded through the pbrt plugin</span>
    <span data-k="Source">[pbrt-v4-scenes](https://github.com/mmp/pbrt-v4-scenes), as a pbrt scene</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![The Austrian Imperial Crown: gold, pearls and gems on a red cushion](../images/gallery/crown.jpg){ loading=lazy }
  <figcaption markdown="span">**Crown**
    <span data-k="Device">Vulkan, 512 samples per pixel, denoised</span>
    <span data-k="Author">Model courtesy of Martin Lubich, [www.loramel.net](http://web.archive.org/web/20260123232839/https://loramel.net/)</span>
    <span data-k="Licence">[CC BY 3.0](http://creativecommons.org/licenses/by/3.0/legalcode)</span>
    <span data-k="Changes">Converted to USD by the pbrt plugin at load time</span>
    <span data-k="Source">[pbrt-v4-scenes](https://github.com/mmp/pbrt-v4-scenes/tree/master/crown), as a pbrt scene; first published with [Intel Embree](https://web.archive.org/web/20200924052406/https://community.intel.com/t5/Intel-Embree-Ray-Tracing-Kernels/Crown-scene-available-for-download/td-p/788825)</span>
  </figcaption>
</figure>

</div>

## Devices

<p class="pr-wide">Every device runs the same path tracer, so the images of one scene agree within sampling noise. Drag a handle to compare two images; where there are three, the labels are menus that choose which two.</p>
<p class="pr-pills"><span>Same settings on every device</span><span>1024 samples per pixel</span><span>No denoiser</span><span>Adaptive sampling off</span></p>

<div class="pr-gallery pr-gallery--compare" markdown>

<figure class="pr-compare" markdown="span">
  ![The shaderball with a red car paint, on the CPU](../images/gallery/device_shaderball_cpu.jpg){ loading=lazy data-label="CPU" }
  ![The shaderball with a red car paint, on Vulkan](../images/gallery/device_shaderball_vulkan.jpg){ loading=lazy data-label="Vulkan" }
  ![The shaderball with a red car paint, on Metal](../images/gallery/device_shaderball_metal.jpg){ loading=lazy data-label="Metal" }
  <figcaption markdown="span">**Shaderball, car paint**
    <span data-k="Geometry">[Standard Shader Ball](https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall), Chris Rydalch, USD Working Group assets, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Material">`assets/materials/open_pbr_car_paint.mtlx`, PrismRT; created with AI assistance and reviewed and edited by the author; [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
  </figcaption>
</figure>

<figure class="pr-compare" markdown="span">
  ![Water poured into a glass, on the CPU](../images/gallery/device_glass_cpu.jpg){ loading=lazy data-label="CPU" }
  ![Water poured into a glass, on Vulkan](../images/gallery/device_glass_vulkan.jpg){ loading=lazy data-label="Vulkan" }
  ![Water poured into a glass, on Metal](../images/gallery/device_glass_metal.jpg){ loading=lazy data-label="Metal" }
  <figcaption markdown="span">**Glass of Water**
    <span data-k="Author">aXel</span>
    <span data-k="Licence">CC0</span>
  </figcaption>
</figure>

<figure class="pr-compare" markdown="span">
  ![The Cornell box, on the CPU](../images/gallery/device_cornell_cpu.jpg){ loading=lazy data-label="CPU" }
  ![The Cornell box, on Vulkan](../images/gallery/device_cornell_vulkan.jpg){ loading=lazy data-label="Vulkan" }
  ![The Cornell box, on Metal](../images/gallery/device_cornell_metal.jpg){ loading=lazy data-label="Metal" }
  <figcaption markdown="span">**Cornell box**
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Source">[`CornellBox`](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/CornellBox/README.md) in the samples repository</span>
  </figcaption>
</figure>

<figure class="pr-compare" markdown="span">
  ![Four plates reflecting three spherical lights, on the CPU](../images/gallery/device_veach_cpu.jpg){ loading=lazy data-label="CPU" }
  ![Four plates reflecting three spherical lights, on Vulkan](../images/gallery/device_veach_vulkan.jpg){ loading=lazy data-label="Vulkan" }
  ![Four plates reflecting three spherical lights, on Metal](../images/gallery/device_veach_metal.jpg){ loading=lazy data-label="Metal" }
  <figcaption markdown="span">**Veach, MIS**
    <span data-k="Author">Benedikt Bitterli</span>
    <span data-k="Licence">CC0</span>
  </figcaption>
</figure>

<figure class="pr-compare" markdown="span">
  ![A field of coloured spheres, on the CPU](../images/InOneWeekend_cpu.jpg){ loading=lazy data-label="CPU" }
  ![A field of coloured spheres, on Metal](../images/InOneWeekend_metal.jpg){ loading=lazy data-label="Metal" }
  <figcaption markdown="span">**In One Weekend**
    <span data-k="Device">CPU and Metal, 1920 × 1080, 1024 samples per pixel, no denoiser</span>
    <span data-k="Author">PrismRT, after Peter Shirley</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Source">[`InOneWeekend`](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/InOneWeekend/README.md) in the samples repository</span>
    <span data-k="About">After [_Ray Tracing in One Weekend_](https://raytracing.github.io/) by Peter Shirley, Trevor David Black and Steve Hollasch</span>
  </figcaption>
</figure>

</div>

## Python examples

Pictures written by the [Python examples](python-examples.md), which render on the CPU by default. Each picture here was rendered on the CPU at the size in its details.

<div class="pr-gallery pr-gallery--small" markdown>

<figure markdown="span">
  ![A ring-shaped surface with a central peak, coloured by height](../images/examples/python/16_data_plots/surface.png){ loading=lazy }
  <figcaption markdown="span">**Surface plot**
    <span data-k="Example">[16_data_plots](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/16_data_plots)</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Device">CPU, 1920 × 1440, not denoised</span>
    <span data-k="About">sin(r) / r as a surface coloured by height</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A patch of thin straw-coloured blades on a grey ground](../images/examples/python/22_procedural_hair/hair.png){ loading=lazy }
  <figcaption markdown="span">**Curves from NumPy**
    <span data-k="Example">[22_procedural_hair](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/22_procedural_hair)</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Device">CPU, 1920 × 1080, not denoised</span>
    <span data-k="About">2000 curves with a diffuse material</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![Three clusters of small spheres around three axes](../images/examples/python/16_data_plots/scatter.png){ loading=lazy }
  <figcaption markdown="span">**Scatter plot**
    <span data-k="Example">[16_data_plots](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/16_data_plots)</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Device">CPU, 1920 × 1440, not denoised</span>
    <span data-k="About">900 points in three classes, drawn as spheres</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![Coloured spheres on a wavy terrain](../images/examples/python/02_scene_from_numpy/procedural.png){ loading=lazy }
  <figcaption markdown="span">**Scene from NumPy**
    <span data-k="Example">[02_scene_from_numpy](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/02_scene_from_numpy)</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Device">CPU, 1920 × 1080, not denoised</span>
    <span data-k="About">A sine-wave terrain and 24 instances of one sphere, built from NumPy arrays</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A marble sphere and a chess pawn on a grey floor](../images/examples/python/07_scene_from_dict/from_dict.png){ loading=lazy }
  <figcaption markdown="span">**Scene from a dictionary**
    <span data-k="Example">[07_scene_from_dict](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/07_scene_from_dict)</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Device">CPU, 1920 × 1200, not denoised</span>
    <span data-k="About">A marble sphere, an emissive bulb and a pawn from a glTF file, all from one dictionary</span>
  </figcaption>
</figure>

<figure markdown="span">
  <video autoplay loop muted playsinline preload="metadata" width="1280" height="426" poster="../images/animations/simulation_motion_blur.jpg" aria-label="Coloured balls bounce above a grey plate: sharp with the shutter closed on the left, blurred along their paths with the shutter open on the right"><source src="../images/animations/simulation_motion_blur.mp4" type="video/mp4"></video>
  <figcaption markdown="span">**Simulation with motion blur**
    <span data-k="Device">Metal</span>
    <span data-k="Example">[20_simulation_motion_blur](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/20_simulation_motion_blur)</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="About">A NumPy simulation, with the shutter closed (left) and open (right): motion blur from sub-step positions</span>
  </figcaption>
</figure>

<figure markdown="span">
  <video autoplay loop muted playsinline preload="metadata" width="1280" height="720" poster="../images/animations/progressive.jpg" aria-label="InOneWeekend converges from a noisy first pass to a clean image, with the sample count in a corner"><source src="../images/animations/progressive.mp4" type="video/mp4"></video>
  <figcaption markdown="span">**Progressive preview, not real time**
    <span data-k="Device">Metal</span>
    <span data-k="Example">[05_progressive_preview](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/05_progressive_preview)</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="About">Sped up: each frame is a separate render of InOneWeekend at a growing sample count, from 1 to 1024 samples per pixel. Not denoised.</span>
  </figcaption>
</figure>

<figure markdown="span">
  <video autoplay loop muted playsinline preload="metadata" width="1280" height="720" poster="../images/animations/turntable.jpg" aria-label="The camera circles InOneWeekend: a glass, a metal and a matte sphere in a field of small coloured spheres"><source src="../images/animations/turntable.mp4" type="video/mp4"></video>
  <figcaption markdown="span">**Turntable**
    <span data-k="Device">Metal</span>
    <span data-k="Example">[03_turntable](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/03_turntable)</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="About">A camera orbit around InOneWeekend</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![Three spheres under white, orange, blue and pink, and grey light](../images/examples/python/13_light_mixer/light_mixer.png){ loading=lazy }
  <figcaption markdown="span">**Light mixer**
    <span data-k="Example">[13_light_mixer](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/13_light_mixer)</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Device">CPU, 1920 × 480, not denoised</span>
    <span data-k="About">Four lighting setups (studio, sunset, neon, overcast) mixed from the same ten renders</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A grid of red, green, blue and white balls at three light intensities](../images/examples/python/04_parameter_sweep/sweep.png){ loading=lazy }
  <figcaption markdown="span">**Parameter sweep**
    <span data-k="Example">[04_parameter_sweep](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/04_parameter_sweep)</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Device">CPU, 1920 × 1440, not denoised</span>
    <span data-k="About">A contact sheet. Rows: light intensity 5, 15, 45. Columns: four ball colours</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![Eight renders of the Cornell box, noisy at the top left](../images/examples/python/19_denoise_budget/denoise_budget.png){ loading=lazy }
  <figcaption markdown="span">**Denoising budget**
    <span data-k="Example">[19_denoise_budget](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/19_denoise_budget)</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Device">CPU, 1920 × 960, the lower row denoised</span>
    <span data-k="About">Columns: 1, 16 and 256 samples per pixel, and the reference. Raw above, denoised below</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![Three renders of a row of balls, each with a different ball in focus](../images/examples/python/18_click_to_focus/rack_focus.png){ loading=lazy }
  <figcaption markdown="span">**Click to focus**
    <span data-k="Example">[18_click_to_focus](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/18_click_to_focus)</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Device">CPU, 1138 × 1920, not denoised</span>
    <span data-k="About">Depth of field: focus on the near, middle and far ball; the cross marks the picked pixel</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![Three renders of boxes with their shadows](../images/examples/python/14_fit_by_rendering/fit.png){ loading=lazy }
  <figcaption markdown="span">**Fit by rendering**
    <span data-k="Example">[14_fit_by_rendering](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/14_fit_by_rendering)</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Device">CPU, 1920 × 640, not denoised</span>
    <span data-k="About">Target, best guess of the coarse scan, and the fitted result of a search for the sun direction</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![The Cornell box with each object in a flat colour](../images/examples/python/06_aovs_masks_picking/masks.png){ loading=lazy }
  <figcaption markdown="span">**Object masks**
    <span data-k="Example">[06_aovs_masks_picking](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/06_aovs_masks_picking)</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Device">CPU, 1920 × 1920, not denoised</span>
    <span data-k="About">Each object in a flat colour, from the `primId` AOV</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![The Cornell box coloured by surface normal](../images/examples/python/06_aovs_masks_picking/normals.png){ loading=lazy }
  <figcaption markdown="span">**Normals**
    <span data-k="Example">[06_aovs_masks_picking](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/06_aovs_masks_picking)</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Device">CPU, 1920 × 1920, not denoised</span>
    <span data-k="About">The surface normals AOV</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![The Cornell box in greyscale by distance](../images/examples/python/06_aovs_masks_picking/depth.png){ loading=lazy }
  <figcaption markdown="span">**Depth**
    <span data-k="Example">[06_aovs_masks_picking](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/06_aovs_masks_picking)</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Device">CPU, 1920 × 1920, not denoised</span>
    <span data-k="About">Distance from the camera, near is bright</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![Coloured boxes and spheres on a grey floor](../images/examples/python/08_synthetic_dataset/dataset/00002.png){ loading=lazy }
  <figcaption markdown="span">**Synthetic dataset**
    <span data-k="Example">[08_synthetic_dataset](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/08_synthetic_dataset)</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Device">CPU, 1920 × 1920, not denoised</span>
    <span data-k="About">A sample of a randomised scene for machine learning: image, instance mask, depth and a JSON record per sample</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A chess pawn on a white background](../images/examples/python/15_nerf_dataset/nerf_dataset/images/0004.png){ loading=lazy }
  <figcaption markdown="span">**Multi-view dataset**
    <span data-k="Example">[15_nerf_dataset](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/15_nerf_dataset)</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Device">CPU, 1920 × 1920, not denoised</span>
    <span data-k="About">One view of a dataset for NeRF and Gaussian splatting</span>
  </figcaption>
</figure>

<figure class="pr-compare" markdown="span">
  ![The Cornell box as it is on disk](../images/examples/python/09_usd_unsaved_edits/usd_before.png){ loading=lazy data-label="On disk" }
  ![The same box with a red sphere and lighter walls](../images/examples/python/09_usd_unsaved_edits/usd_after.png){ loading=lazy data-label="Edited" }
  <figcaption markdown="span">**Unsaved USD edits**
    <span data-k="Example">[09_usd_unsaved_edits](https://github.com/joaovbs96/prism-rt/tree/main/examples/python/09_usd_unsaved_edits)</span>
    <span data-k="Author">PrismRT</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Device">CPU, 1600 × 1600, not denoised</span>
    <span data-k="About">A USD file as it is on disk, and the same stage after in-memory edits, rendered without saving</span>
  </figcaption>
</figure>

</div>
