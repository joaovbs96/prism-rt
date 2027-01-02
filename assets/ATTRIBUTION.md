# Asset attribution

## Third-party assets in this tree

| Asset | Source | Licence |
|---|---|---|
| `materials/standard_surface_marble_solid.mtlx` | The MaterialX repository, `resources/Materials/Examples/StandardSurface`. Copyright Contributors to the MaterialX Project. | Apache License 2.0 |
| The shaderball in `resources/shaderball` | See [resources/shaderball/ATTRIBUTION.md](../resources/shaderball/ATTRIBUTION.md). | CC BY 4.0 |
| `docs/readme/readme_header.jpg` (the README header) | A mosaic of PrismRT renders (see the scenes below; the PrismRT logo tile is the project's own). The scenes are not included. | Per scene, below; the mosaic itself CC BY 4.0 |
| - MaterialEggs countertop | Author stehrani3d, from [MaterialEggs](https://github.com/stehrani3d/MaterialEggs). HDRI courtesy of [Poly Haven](https://polyhaven.com/) (credit to Sergej Majboroda and Greg Zaal, as the MaterialEggs README gives it). | MIT (scene), CC0 (HDRI) |
| - Glass of Water | Author aXel, from [Benedikt Bitterli's rendering resources](https://benedikt-bitterli.me/resources/), as a Mitsuba scene, loaded through the Mitsuba plugin. | CC0 |
| - Sportscar | Author Yasutoshi Mori, from [pbrt-v4-scenes](https://github.com/mmp/pbrt-v4-scenes), as a pbrt scene. Changes: the body paint replaced by `assets/materials/open_pbr_car_paint.mtlx`; converted to USD by the pbrt plugin at load time. | [CC BY 2.0](https://creativecommons.org/licenses/by/2.0/) |
| - OpenPBR Shader Playground | Author Adobe, from the [OpenPBR Shader Playground](https://github.com/DigitalProductionExampleLibrary/OpenPBRShaderPlayground) of the Digital Production Example Library. Copyright 2024 Adobe. All rights reserved. | [ASWF Digital Assets License v1.1](https://github.com/DigitalProductionExampleLibrary/OpenPBRShaderPlayground/blob/main/LICENSE.md) |
| - The Open Chess Set | Author: [USD Working Group](https://github.com/usd-wg/assets), Academy Software Foundation. Environment "Studio Small 08" from [Poly Haven](https://polyhaven.com/a/studio_small_08). | CC BY 4.0 (scene), CC0 (environment) |
| - Glass mug of beads | The project's own scene, created with AI assistance and reviewed and edited by the author. | CC BY 4.0 |
| - Iridescent Dish with Olives | Author Wayfair, LLC, artist Eric Chadwick, from the [Khronos glTF Sample Assets](https://github.com/KhronosGroup/glTF-Sample-Assets). Changes: converted to USD; the olives subdivided (Loop, two levels) after welding their seams. | CC BY 4.0 |
| `examples/python/12_material_preview/preview.png`, `previews.png`; `tests/hydra/fixtures/material_preview/reference_marble.exr` | PrismRT renders of the shaderball above with the example's materials, and with the marble document as a test reference. | CC BY 4.0 (the shaderball) |

The full-size images of the website (the gallery, the guides, the examples and their animations) are in the [prism-rt-images](https://github.com/joaovbs96/prism-rt-images) repository, whose ATTRIBUTION.md credits the third-party scenes, models and materials each one shows.

The marble document is included unmodified.

## The project's own work

| Item | Licence |
|---|---|
| `scenes/CornellBox.usda`, `scenes/InOneWeekend.usda`, `scenes/QuadTest.usda` | USD scenes after the books [*Ray Tracing in One Weekend*](https://raytracing.github.io/books/RayTracingInOneWeekend.html) (InOneWeekend) and [*Ray Tracing: The Next Week*](https://raytracing.github.io/books/RayTracingTheNextWeek.html) (CornellBox, QuadTest) by Peter Shirley, Trevor David Black and Steve Hollasch. [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) (SPDX `CC-BY-4.0`), copyright 2025-2026 João Vítor Silva. |
| `scenes/InOneWeekend_sky.exr`, `scenes/QuadTest_sky.exr` | A computed gradient, after the sky in *Ray Tracing in One Weekend* by Peter Shirley, Trevor David Black and Steve Hollasch. [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) (SPDX `CC-BY-4.0`), copyright 2025-2026 João Vítor Silva. |
| `materials/open_pbr_car_paint.mtlx` | [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) (SPDX `CC-BY-4.0`), copyright 2026 João Vítor Silva. The material was created with AI assistance and reviewed and edited by the author. The legal code is at <https://creativecommons.org/licenses/by/4.0/legalcode>. |
| `examples/python/03_turntable/turntable.webp`, `examples/python/05_progressive_preview/progressive.webp`, `examples/python/20_simulation_motion_blur/simulation_motion_blur.webp` | PrismRT renders of the InOneWeekend scene and of the example's simulation: [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) (SPDX `CC-BY-4.0`), copyright 2025-2026 João Vítor Silva. |
| `tools/package/viewer/artwork/wizard-*.png` | The render `samples/YarnSpiral/Wide.jpg` of the [prism-rt-images](https://github.com/joaovbs96/prism-rt-images) repository, cropped and darkened, with the PrismRT logo: [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) (SPDX `CC-BY-4.0`), copyright 2026 João Vítor Silva. |

The sample scenes and materials are in the [prism-rt-samples](https://github.com/joaovbs96/prism-rt-samples) repository, each in a folder of its own whose `LICENSE.md` has its credits and licence. The files of `scenes` listed here are copies of three of them, and `materials/open_pbr_car_paint.mtlx` is another, for the tests and examples. An installation with the samples has their folders in `scenes` and `materials` instead of the copies.

The source code is licensed under the Apache License 2.0 (see [LICENSE](../LICENSE)).

The images in `docs/readme` and the `.png`, `.jpg` and `.webp` renders in `examples/**` that are PrismRT's own renders are licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/), copyright 2025-2026 João Vítor Silva. Renders of third-party scenes follow the licence given for that scene in the table above.
