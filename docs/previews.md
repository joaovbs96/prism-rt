# Previews while moving

While you move the camera in a viewport, PrismRT shows a quick preview of each view. When the camera stops, the last preview stays for a moment, then the full render takes its place and refines until it has all its samples. The preview is never mixed into the render: the final image is the same in every mode.

There are three kinds of preview, chosen with `prism:preview:mode`:

<figure markdown="span">
  <video autoplay loop muted playsinline preload="metadata" width="1552" height="560" poster="../images/animations/preview_modes.jpg" aria-label="The same camera move over coloured, metal and glass spheres in three windows: path traced on the left, with noise; direct in the middle, with black glass and black reflections; approximate on the right, smooth and with soft reflections. At the end the camera rests and all three show the same render"><source src="../images/animations/preview_modes.mp4" type="video/mp4"></video>
  <figcaption markdown="span">`assets/scenes/InOneWeekend.usda` with the same camera move in each mode, recorded one after the other and played in real time. At the end the camera rests and the full render takes over.
    <span data-k="Device">Metal, 512 × 512 pixels per window, default settings except the mode</span>
    <span data-k="Scene">After [Ray Tracing in One Weekend](https://raytracing.github.io/) by Peter Shirley</span>
  </figcaption>
</figure>

| | Approximate (default) | Direct | Path traced |
| --- | --- | --- | --- |
| `prism:preview:mode` | `approximate` | `direct` | `pathTraced` |
| Light | Direct light and the first bounces, up to five | Lights and emitters seen by the camera, and the light that reaches the first surface directly | All of it, as in the full render |
| Noise | Filtered; soft patches can remain | Visible | The most, above all in indirect light |
| Resolution | Up to the full view | Up to the full view; the cheapest, so the closest to it | Reduced as needed; at most 96 pixels on the CPU by default |
| Missing or changed | Fine detail is smoothed | No bounced light: glass, and mirrors that reflect lit objects, look dark or black | Nothing but resolution |
| Good for | Most work: framing, lights and materials | Placing lights, and heavy scenes | Checking the light in glass and mirrors, on a fast GPU |

## How the approximate preview works

1. **Pick a size.** The preview is sized to fit a time budget (`prism:preview:targetMs`), from the time the last one took. A smaller preview is enlarged to fill the view.
2. **Trace one path per pixel.** Each path follows the light for up to five bounces, or `prism:paths:maxDepth` when that is lower.
3. **Filter the noise.** Each pixel is averaged with its neighbours on the same surface. The surface's normal and its distance from the camera tell the filter where to stop, so outlines and creases stay sharp.

The noise pattern is the same for every frame, so a still view does not flicker.

## What the approximate preview does not show exactly

- Fine shading detail, such as small textures, is smoothed.
- Reflections in mirrors and the view through glass are softened: the filter knows the surface of the mirror or the glass, not what is seen in it.
- Light that needs more bounces than the limit is missing, so glass behind glass can look too dark.

All of this is gone when the full render takes over.

## Choose a mode

- **usdview**: **Prism > Render Settings...**, then `prism:preview:mode`. The change applies at the next camera move.
- **PrismRT Viewer**: **Render settings > Preview while moving**.
- **A scene**: set `prism:preview:mode` on its `RenderSettings` prim.
- **Other Hydra hosts**: set the render setting `prism:preview:mode`.

[Render settings](hydra_settings.md#preview-prismpreview) lists the other preview settings: the time budget, the smallest size, the wait before the full render, and how to turn previews off.
