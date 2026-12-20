#pragma once

// The approximate preview's upsample: a preview traced below the view's
// resolution is brought to the view's.

#include "core/internal_export.h"
#include "device/device.h"
#include "progressive_target.h"

namespace prism::session {

// The view pixel a preview pixel is traced through (PreviewRequest: preview
// pixel p of `previewSize` samples view pixel (2p + 1) * viewSize / (2 *
// previewSize)), on either axis.
inline unsigned PreviewSamplePixel(unsigned p, unsigned previewSize, unsigned viewSize)
{
    const unsigned v = static_cast<unsigned>((static_cast<uint64_t>(2 * p + 1) * viewSize) / (2 * previewSize));
    return v < viewSize ? v : viewSize - 1;
}

// Joint-bilateral upsample of `preview` (RGBA, previewWidth x previewHeight,
// rows bottom first) to `output` (RGBA, width x height, rows bottom first).
// `guides` are the view's primary hits (width x height, rows top first,
// device::PrimaryGuidesRequest); each preview pixel's guide is the one of
// the view pixel it was traced through (PreviewSamplePixel). An output pixel
// whose four nearest preview pixels all show its surface takes them
// bilinearly (shadow edges on a flat receiver stay as sharp as the preview
// has them); else it blends the 4x4 preview pixels around it with a spatial Gaussian
// times its guide's agreement with theirs: the same placement (different
// ones never mix), similar normals, and lying on its tangent plane, so
// silhouettes and depth steps on one object stay sharp. A pixel that no
// nearby preview pixel matches (a detail between them) takes the matching
// ones of a wider window, else the nearest preview pixel.
PRISM_INTERNAL_API void UpsamplePreview(float const *preview, unsigned previewWidth, unsigned previewHeight,
                                        device::PrimaryGuide const *guides, unsigned width, unsigned height,
                                        float *output);

// Edge-aware upsample of `preview` (RGBA, rows bottom first) to `output`
// (RGBA, width x height, rows bottom first) guided only by the preview's
// own primary hits (`guides`, previewWidth x previewHeight, rows bottom
// first, as the approximate filter reads them): no rays are traced. Each
// output pixel lies in the cell of its four nearest preview pixels. Where
// they all show one surface it takes them bilinearly; else the 6x6 preview
// pixels around the cell are sorted into the surfaces of its corners, and
// the output pixel takes the surface with the largest share of a kernel
// that is narrow across their boundary and long along it (the boundary's
// direction and straightness from the structure tensor of the surfaces'
// indicators), blended with the runner-up over one output pixel across the
// boundary. Where the boundary midpoints around the cell fit a straight line
// (a least-squares fit, wide then narrow), the blend follows that line
// instead, so long straight edges do not wave with the preview's grid.
// Its colour is the bilinear blend of the cell's corners that show its
// surface. Silhouettes and depth steps follow the line or curve the preview
// samples instead of its pixel grid.
PRISM_INTERNAL_API void UpsamplePreviewSurfaces(float const *preview, ApproximateGuidePixel const *guides,
                                                unsigned previewWidth, unsigned previewHeight, unsigned width,
                                                unsigned height, float *output);

// PRISM_TMP: the approximate preview's upscale to the view's size
// (PRISM_TMP_PREVIEW_UPSCALE): published at the traced size and magnified
// by the host (bilinear); the guided upsample over the view's primary hits
// (UpsamplePreview); the surface upsample over the preview's own
// (lowres: UpsamplePreviewSurfaces).
enum class PreviewUpscale { Bilinear, Guided, LowRes };

PRISM_INTERNAL_API PreviewUpscale TmpPreviewUpscale();

// The upscale that needs no rays (LowRes) of `preview` to
// `output` (RGBA, width x height, rows bottom first).
PRISM_INTERNAL_API void UpscalePreview(PreviewUpscale method, float const *preview,
                                       ApproximateGuidePixel const *guides, unsigned previewWidth,
                                       unsigned previewHeight, unsigned width, unsigned height, float *output);

} // namespace prism::session
