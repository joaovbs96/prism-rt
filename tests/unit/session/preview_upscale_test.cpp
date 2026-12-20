// The approximate preview's ray-free upscale: the surface upsample
// (UpsamplePreviewSurfaces) is bilinear on one surface and keeps the edge
// between two surfaces within about an output pixel.

#include "session/preview_upsample.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, char const *message)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

using prism::session::ApproximateGuidePixel;

ApproximateGuidePixel Plane(uint32_t id, float x, float y)
{
    ApproximateGuidePixel g;
    g.position[0] = x;
    g.position[1] = y;
    g.position[2] = 0.0f;
    g.primaryNormal[2] = 1.0f;
    g.primaryDistance = 1.0f;
    g.primaryInstance = id;
    return g;
}

void SurfacesUniform()
{
    // One plane: the surface upsample is bilinear.
    const unsigned w = 6, h = 5, W = 23, H = 17;
    std::vector<float> preview(size_t(w) * h * 4), output(size_t(W) * H * 4), bilinear(size_t(W) * H * 4);
    std::vector<ApproximateGuidePixel> guides(size_t(w) * h);
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 0; x < w; ++x) {
            guides[size_t(y) * w + x] = Plane(1, float(x), float(y));
            float *p = preview.data() + (size_t(y) * w + x) * 4;
            p[0] = float(x); p[1] = float(y); p[2] = float(x * y); p[3] = 1.0f;
        }
    prism::session::UpsamplePreviewSurfaces(preview.data(), guides.data(), w, h, W, H, output.data());
    float worst = 0.0f;
    for (unsigned y = 0; y < H; ++y)
        for (unsigned x = 0; x < W; ++x) {
            const float fx = std::clamp((x + 0.5f) * w / W - 0.5f, 0.0f, float(w - 1));
            const float fy = std::clamp((y + 0.5f) * h / H - 0.5f, 0.0f, float(h - 1));
            const unsigned x0 = std::min(unsigned(fx), w - 2), y0 = std::min(unsigned(fy), h - 2);
            const float tx = fx - x0, ty = fy - y0;
            for (int c = 0; c < 4; ++c) {
                auto at = [&](unsigned px, unsigned py) { return preview[(size_t(py) * w + px) * 4 + c]; };
                const float expected = (1 - ty) * ((1 - tx) * at(x0, y0) + tx * at(x0 + 1, y0)) +
                                       ty * ((1 - tx) * at(x0, y0 + 1) + tx * at(x0 + 1, y0 + 1));
                worst = std::max(worst, std::abs(output[(size_t(y) * W + x) * 4 + c] - expected));
            }
        }
    check(worst < 1e-4f, "the surface upsample is bilinear on one surface");
}

void SurfacesEdge()
{
    // Two placements meet along a slanted line; output pixels away from it
    // take only their own placement's colour, and at most two per row mix.
    const unsigned w = 10, h = 10, W = 80, H = 80;
    std::vector<float> preview(size_t(w) * h * 4), output(size_t(W) * H * 4);
    std::vector<ApproximateGuidePixel> guides(size_t(w) * h);
    auto left = [](float x, float y) { return x < 0.3f * y + 3.0f; };
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 0; x < w; ++x) {
            const bool l = left(float(x), float(y));
            guides[size_t(y) * w + x] = Plane(l ? 1 : 2, float(x), float(y));
            float *p = preview.data() + (size_t(y) * w + x) * 4;
            p[0] = l ? 1.0f : 0.0f; p[1] = 0.0f; p[2] = l ? 0.0f : 1.0f; p[3] = 1.0f;
        }
    prism::session::UpsamplePreviewSurfaces(preview.data(), guides.data(), w, h, W, H, output.data());
    int worstMixed = 0;
    bool clean = true;
    for (unsigned y = 0; y < H; ++y) {
        int mixed = 0;
        for (unsigned x = 0; x < W; ++x) {
            const float r = output[(size_t(y) * W + x) * 4];
            const float b = output[(size_t(y) * W + x) * 4 + 2];
            clean = clean && std::abs(r + b - 1.0f) < 1e-4f;
            if (r > 0.02f && r < 0.98f) ++mixed;
        }
        worstMixed = std::max(worstMixed, mixed);
    }
    check(clean, "the surface upsample blends only the two placements");
    check(worstMixed <= 2, "the surface upsample keeps the edge within about an output pixel");
}

} // namespace

int main()
{
    SurfacesUniform();
    SurfacesEdge();
    if (failures) return 1;
    std::printf("preview upscale tests passed\n");
    return 0;
}
