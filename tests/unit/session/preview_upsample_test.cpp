// The approximate preview's guided upsample (UpsamplePreview): edges between
// placements, depth steps on one object and normal creases stay sharp, and a
// smooth surface is interpolated.

#include "session/preview_upsample.h"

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

using prism::device::PrimaryGuide;

PrimaryGuide Surface(uint32_t id, float x, float y, float z, float nx, float ny, float nz)
{
    PrimaryGuide g;
    g.position[0] = x; g.position[1] = y; g.position[2] = z;
    const float sum = std::abs(nx) + std::abs(ny) + std::abs(nz);
    float u = nx / sum, v = ny / sum;
    if (nz < 0.0f) {
        const float fu = (1.0f - std::abs(v)) * (u >= 0.0f ? 1.0f : -1.0f);
        const float fv = (1.0f - std::abs(u)) * (v >= 0.0f ? 1.0f : -1.0f);
        u = fu; v = fv;
    }
    g.normal[0] = int16_t(std::lround(u * 32767.0f));
    g.normal[1] = int16_t(std::lround(v * 32767.0f));
    g.id = id;
    return g;
}

struct Case {
    unsigned width, height, previewWidth, previewHeight;
    std::vector<PrimaryGuide> guides;  // rows top first
    std::vector<float> preview;        // RGBA, rows bottom first
    std::vector<float> output;

    Case(unsigned w, unsigned h, unsigned pw, unsigned ph)
        : width(w), height(h), previewWidth(pw), previewHeight(ph), guides(size_t(w) * h),
          preview(size_t(pw) * ph * 4), output(size_t(w) * h * 4) {}

    // The preview takes each sampled view pixel's value (top-first coordinates).
    template <class F> void Trace(F value)
    {
        for (unsigned py = 0; py < previewHeight; ++py)
            for (unsigned px = 0; px < previewWidth; ++px) {
                const unsigned x = prism::session::PreviewSamplePixel(px, previewWidth, width);
                const unsigned y = prism::session::PreviewSamplePixel(py, previewHeight, height);
                float *dst = preview.data() + (size_t(previewHeight - 1 - py) * previewWidth + px) * 4;
                dst[0] = dst[1] = dst[2] = value(x, y);
                dst[3] = 1.0f;
            }
    }
    void Run()
    {
        prism::session::UpsamplePreview(preview.data(), previewWidth, previewHeight, guides.data(), width,
                                        height, output.data());
    }
    float At(unsigned x, unsigned y) const { return output[(size_t(height - 1 - y) * width + x) * 4]; }
    float Alpha(unsigned x, unsigned y) const { return output[(size_t(height - 1 - y) * width + x) * 4 + 3]; }
};

} // namespace

int main()
{
    const unsigned W = 160, H = 100;
    // An object (id 1, value 1) in front of a wall (id 2, value 0), split at
    // a vertical edge that falls between preview samples: at 10% and 25%.
    for (unsigned scale : {10u, 4u}) {
        Case c(W, H, W / scale, H / scale);
        const unsigned edge = 63;
        for (unsigned y = 0; y < H; ++y)
            for (unsigned x = 0; x < W; ++x)
                c.guides[size_t(y) * W + x] = x < edge ? Surface(1, float(x), float(y), 5.0f, 0, 0, 1)
                                                       : Surface(2, float(x), float(y), 50.0f, 0, 0, 1);
        c.Trace([&](unsigned x, unsigned) { return x < edge ? 1.0f : 0.0f; });
        c.Run();
        bool sharp = true;
        for (unsigned y = 0; y < H; ++y)
            for (unsigned x = 0; x < W; ++x) {
                const float expected = x < edge ? 1.0f : 0.0f;
                if (std::abs(c.At(x, y) - expected) > 1e-5f) sharp = false;
            }
        check(sharp, "an edge between placements bleeds");
        check(std::abs(c.Alpha(10, 10) - 1.0f) < 1e-5f, "the coverage is not upsampled");
    }
    // One object folded on itself: two layers with the same id and normal,
    // the near one at depth 5, the far one at depth 9 (an overlap).
    {
        Case c(W, H, W / 8, H / 8);
        const unsigned edge = 77;
        for (unsigned y = 0; y < H; ++y)
            for (unsigned x = 0; x < W; ++x)
                c.guides[size_t(y) * W + x] = Surface(7, float(x) * 0.1f, float(y) * 0.1f, x < edge ? 5.0f : 9.0f,
                                                      0, 0, 1);
        c.Trace([&](unsigned x, unsigned) { return x < edge ? 1.0f : 0.0f; });
        c.Run();
        bool sharp = true;
        for (unsigned y = 0; y < H; ++y)
            for (unsigned x = 0; x < W; ++x)
                if (std::abs(c.At(x, y) - (x < edge ? 1.0f : 0.0f)) > 1e-3f) sharp = false;
        check(sharp, "a depth step on one object bleeds");
    }
    // A crease: one object, two faces at a right angle meeting at x = 70.
    {
        Case c(W, H, W / 8, H / 8);
        const unsigned edge = 70;
        for (unsigned y = 0; y < H; ++y)
            for (unsigned x = 0; x < W; ++x)
                c.guides[size_t(y) * W + x] = x < edge
                    ? Surface(3, float(x) * 0.1f, float(y) * 0.1f, 5.0f + float(edge - x) * 0.1f, 0.7071f, 0, 0.7071f)
                    : Surface(3, float(x) * 0.1f, float(y) * 0.1f, 5.0f + float(x - edge) * 0.1f, -0.7071f, 0, 0.7071f);
        c.Trace([&](unsigned x, unsigned) { return x < edge ? 1.0f : 0.25f; });
        c.Run();
        bool sharp = true;
        for (unsigned y = 0; y < H; ++y)
            for (unsigned x = 0; x < W; ++x)
                if (std::abs(c.At(x, y) - (x < edge ? 1.0f : 0.25f)) > 1e-3f) sharp = false;
        check(sharp, "a crease bleeds");
    }
    // A thin object (two pixels wide, one preview column) keeps its value and
    // the background beside it its own.
    {
        Case c(W, H, W / 4, H / 4);
        for (unsigned y = 0; y < H; ++y)
            for (unsigned x = 0; x < W; ++x)
                c.guides[size_t(y) * W + x] = (x == 41 || x == 42) && y >= 40 && y < 60
                    ? Surface(5, float(x), float(y), 2.0f, 0, 0, 1)
                    : PrimaryGuide{};
        // Column 42 is a sample column, 41 is not.
        check(prism::session::PreviewSamplePixel(10, W / 4, W) == 42, "the sample columns moved");
        c.Trace([&](unsigned x, unsigned y) { return (x == 42 && y >= 40 && y < 60) ? 3.0f : 0.5f; });
        c.Run();
        check(std::abs(c.At(41, 50) - 3.0f) < 1e-4f, "a thin object takes the background");
        check(std::abs(c.At(40, 50) - 0.5f) < 1e-4f && std::abs(c.At(43, 50) - 0.5f) < 1e-4f,
              "the background takes a thin object");
    }
    // A smooth gradient on one plane is interpolated (no blocks).
    {
        Case c(W, H, W / 4, H / 4);
        for (unsigned y = 0; y < H; ++y)
            for (unsigned x = 0; x < W; ++x)
                c.guides[size_t(y) * W + x] = Surface(1, float(x), float(y), 10.0f, 0, 0, 1);
        c.Trace([&](unsigned x, unsigned) { return float(x) / float(W); });
        c.Run();
        bool smooth = true;
        for (unsigned x = 8; x + 8 < W; ++x)
            if (std::abs(c.At(x, 50) - float(x) / float(W)) > 0.01f) smooth = false;
        check(smooth, "a gradient is not interpolated");
        check(c.At(21, 50) > c.At(20, 50) && c.At(22, 50) > c.At(21, 50), "the gradient is blocky");
    }
    if (failures) return EXIT_FAILURE;
    std::printf("preview upsample test passed\n");
    return EXIT_SUCCESS;
}
