# Previews while moving

While you move the camera in a viewport, PrismRT shows a quick preview of each view. When the camera stops, the last preview stays for a moment, then the full render takes its place and refines until it is finished. The preview is never mixed into the render: the final image is the same in every mode.

There are two kinds of preview, chosen with `prism:preview:mode`. Filtered is the default in usdview, PrismRT Viewer and other interactive hosts:

<figure markdown="span">
  <video autoplay loop muted playsinline preload="metadata" width="1368" height="740" poster="../images/animations/preview_modes.jpg" aria-label="The same camera move over coloured, metal and glass spheres in two windows: filtered on the left, smooth, with blurred reflections; path traced on the right, coarse and grainy, with every reflection. At the end the camera rests and both show the same render"><source src="../images/animations/preview_modes.mp4" type="video/mp4"></video>
  <figcaption markdown="span">The same camera move in each mode, recorded one after the other and played in real time. At the end the camera rests and the full render takes over.
    <span data-k="Device">CPU, 2048 × 2048 pixels per window, shown smaller here. Default settings except the mode</span>
    <span data-k="Source">[`InOneWeekend`](https://github.com/joaovbs96/prism-rt-samples/blob/main/scenes/InOneWeekend/README.md) in the samples repository (CC BY 4.0)</span>
    <span data-k="About">After [_Ray Tracing in One Weekend_](https://raytracing.github.io/) by Peter Shirley, Trevor David Black and Steve Hollasch</span>
  </figcaption>
</figure>

The windows are large for a CPU, so each preview is coarser than the view to keep up with the camera. The path-traced one is the coarser of the two, because on the CPU it has at most 96 pixels by default. On a GPU the previews are sharper. In a heavy scene the filtered preview gets coarser there too, but the path-traced one cannot get that small, so it starts to stutter.

| | Filtered (default) | Path traced |
| --- | --- | --- |
| `prism:preview:mode` | `filtered` | `pathTraced` |
| Light | Direct light and up to three more bounces | All of it, as in the full render |
| Noise | Filtered; soft patches can remain | Grainy, most of all in indirect light |
| Resolution | Fitted to the time budget, between the full view and a tenth of it (`prism:preview:minScale`) | Fitted to the time budget. On a GPU never below a quarter of the view (or 480 pixels, if that is less). On the CPU at most 96 pixels by default |
| Missing or changed | Fine detail and reflections are smoothed; light after many bounces is missing | Nothing; only the resolution is lower |
| Good for | Most work: framing, lights and materials, also in heavy scenes | Checking the light in glass and mirrors, in light scenes on a fast GPU |

## How the filtered preview works

1. **Pick a size.** The preview is sized to fit a time budget (`prism:preview:targetMs`), from the time the last one took. A smaller preview is enlarged to fill the view.
2. **Trace one path per pixel.** Each path brings direct light and up to three more bounces: a length of 5 as `prism:paths:maxDepth` counts it, or that setting when it is lower.
3. **Filter the noise.** Each pixel is averaged with its neighbours on the same surface. The surface's normal and its distance from the camera tell the filter where to stop, so outlines and creases stay sharp. A step in brightness larger than the noise stops it too, so shadow edges stay in place.

The noise pattern is the same for every frame, so a still view does not flicker.

## What the filtered preview does not show exactly

- Fine shading detail, such as small textures, is smoothed.
- Reflections in mirrors and the view through glass are softened: the filter knows the surface of the mirror or the glass, not what is seen in it.
- Light that needs more bounces than the limit is missing, so glass behind glass can look too dark.
- Small lights seen through solid glass (`prism:paths:mnee`) can be missing or dark.

All of this is gone when the full render takes over.

## Choose a mode

- **usdview**: **Prism > Render Settings...**, tab **Preview**, **Preview shading**. It is also in **Renderer > Hydra Settings > More...**.
- **PrismRT Viewer**: **Render settings > Preview while moving**.
- **A scene**: set `prism:preview:mode` on its `RenderSettings` prim, for example `token prism:preview:mode = "pathTraced"`. A value set in the host wins over it.
- **Other Hydra hosts**: set the render setting `prism:preview:mode`.

A change does not restart the render: it applies at the next camera move or edit.

[Render settings](hydra_settings.md#preview-prismpreview) lists the other preview settings: the time budget, the smallest size, the wait before the full render, and how to turn previews off.
