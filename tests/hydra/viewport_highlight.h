#pragma once

#include <pxr/base/gf/frustum.h>
#include <pxr/imaging/cameraUtil/conformWindow.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hgi/blitCmds.h>
#include <pxr/imaging/hgi/blitCmdsOps.h>
#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/texture.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include <algorithm>
#include <cmath>
#include <vector>

// What a viewport shows, by rows from the bottom; empty without a float colour of this size.
inline std::vector<float> ShownPicture(PXR_NS::UsdImagingGLEngine& engine, int width, int height)
{
    PXR_NAMESPACE_USING_DIRECTIVE
    HgiTextureGpuToCpuOp copy;
    copy.gpuSourceTexture = engine.GetAovTexture(HdAovTokens->color);
    if (!copy.gpuSourceTexture ||
        copy.gpuSourceTexture->GetDescriptor().format != HgiFormatFloat32Vec4 ||
        copy.gpuSourceTexture->GetDescriptor().dimensions != GfVec3i(width, height, 1)) return {};
    std::vector<float> picture(size_t(width) * size_t(height) * 4);
    copy.cpuDestinationBuffer = picture.data();
    copy.destinationBufferByteSize = picture.size() * sizeof(float);
    HgiBlitCmdsUniquePtr commands = engine.GetHgi()->CreateBlitCmds();
    commands->CopyTextureGpuToCpu(copy);
    engine.GetHgi()->SubmitCmds(commands.get(), HgiSubmitWaitTypeWaitUntilCompleted);
    return picture;
}

// Of a grid of pixels: those on which a click selects the prim, and those with another highlight.
struct HighlightedPixels {
    int selected = 0, wrong = 0;
};

// Compares `shown`, a view with a filled highlight of `prim` in (1, 1, 0) at half strength, with `plain`,
// the view without it, and with what clicks on its pixels select.
inline HighlightedPixels CompareHighlight(PXR_NS::UsdImagingGLEngine& engine, PXR_NS::UsdPrim const& root,
                                          PXR_NS::UsdImagingGLRenderParams const& params,
                                          PXR_NS::GfFrustum camera, int width, int height,
                                          PXR_NS::SdfPath const& prim, std::vector<float> const& plain,
                                          std::vector<float> const& shown)
{
    PXR_NAMESPACE_USING_DIRECTIVE
    constexpr float kHalf = 127.0f / 255.0f; // in the 8 bits of the highlight's colour
    CameraUtilConformWindow(&camera, CameraUtilFit, double(width) / double(height));
    const GfVec2d pixel(1.0 / width, 1.0 / height);
    HighlightedPixels result;
    for (int y = 4; y < height; y += 8)
        for (int x = 4; x < width; x += 8) {
            const GfFrustum click = camera.ComputeNarrowedFrustum(
                GfVec2d((2 * x + 1) * pixel[0] - 1, (2 * y + 1) * pixel[1] - 1), pixel);
            GfVec3d point, normal;
            SdfPath found;
            engine.TestIntersection(click.ComputeViewMatrix(), click.ComputeProjectionMatrix(), root, params,
                                    &point, &normal, &found);
            const bool selected = found == prim;
            bool right = true;
            for (size_t i = 0; i < 4; ++i) {
                const size_t at = (size_t(y) * size_t(width) + size_t(x)) * 4 + i;
                float expected = plain[at];
                if (selected && i < 3) expected = expected * kHalf + (i < 2 ? kHalf : 0.0f);
                right = right && std::abs(shown[at] - expected) <= 1e-4f * std::max(1.0f, std::abs(expected));
            }
            result.selected += selected;
            result.wrong += !right;
        }
    return result;
}
