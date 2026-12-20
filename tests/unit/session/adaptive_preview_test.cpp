// Adaptive preview sizing (session/progressive_target.h): the next preview's
// long edge from the last one's tracing and publication times. Publication
// copies a preview to the full-size buffers, so a cost that does not scale
// with the preview must not shrink it away, and a measurement taken on the
// CPU preview that covers a GPU's preparation must not size the GPU's. A
// slow device behind a large viewport (publication alone over the target)
// must settle at a usable size, never collapse to blocks.
//   prism_adaptive_preview_test
#include "session/progressive_target.h"

#include <algorithm>
#include <cmath>
#include <iostream>

namespace {

int failures = 0;
void check(bool condition, char const *message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

prism::session::PreviewMeasurement Measured(bool gpu, double trace, double publication, unsigned width)
{
    return {true, gpu, trace, publication, width, width * 9 / 16};
}

// A GPU whose preview costs a fixed part plus a part per pixel, with a
// deterministic noise of up to +-`noise` (relative) on every measurement.
struct GpuModel {
    double fixed = 0.0, perPixel = 0.0, publication = 0.0, noise = 0.0;
    unsigned state = 12345;
    double Noise()
    {
        state = state * 1664525u + 1013904223u;
        return 1.0 + noise * (2.0 * (state >> 8) / double(1u << 24) - 1.0);
    }
    prism::session::PreviewMeasurement Measure(int edge)
    {
        const double pixels = double(edge) * edge * 9 / 16;
        return Measured(true, (fixed + perPixel * pixels) * Noise(), publication * Noise(), unsigned(edge));
    }
};

struct Settled {
    int first = 0, low = 1 << 30, high = 0;
};

// Runs `moves` previews from an unmeasured start; low/high cover the last
// `tail` sizes.
Settled Run(GpuModel model, int view, int moves, int tail)
{
    using namespace prism::session;
    Settled result;
    int edge = AdaptivePreviewDimension({}, 33, view, view, true);
    result.first = edge;
    for (int move = 0; move < moves; ++move) {
        edge = AdaptivePreviewDimension(model.Measure(edge), 33, view, view, true);
        if (move >= moves - tail) {
            result.low = std::min(result.low, edge);
            result.high = std::max(result.high, edge);
        }
    }
    return result;
}

} // namespace

int main()
{
    using namespace prism::session;
    constexpr int target = 33;

    check(AdaptivePreviewDimension({}, target, 96, 1920, false) == 96, "unmeasured CPU preview starts at 96");
    check(AdaptivePreviewDimension({}, target, 512, 512, true) == 256, "unmeasured GPU preview starts at 256");
    check(AdaptivePreviewDimension({}, target, 2536, 2536, true) == 480,
          "an unmeasured GPU preview over a large view starts at the floor");
    check(AdaptivePreviewDimension({}, target, 64, 2536, true) == 64, "the start respects a lower maximum");

    // A publication floor above the target (a large viewport) must not shrink
    // the preview: the tracing alone is well inside the budget.
    {
        PreviewMeasurement last = Measured(false, 2.0, 40.0, 96);
        int edge = 96;
        for (int move = 0; move < 12; ++move) {
            last = Measured(false, 2.0 * edge * edge / (96.0 * 96.0), 40.0, unsigned(edge));
            edge = AdaptivePreviewDimension(last, target, 96, 1920, false);
        }
        check(edge >= 48, "a publication floor over the target does not shrink the preview to nothing");
    }

    // Tracing over budget shrinks it, and cheap tracing grows it back.
    check(AdaptivePreviewDimension(Measured(false, 132.0, 1.0, 96), target, 96, 1920, false) == 48,
          "tracing far over budget halves the preview");
    check(AdaptivePreviewDimension(Measured(true, 1.0, 1.0, 128), target, 512, 512, true) == 160,
          "cheap tracing grows the preview by a quarter");
    check(AdaptivePreviewDimension(Measured(true, 1.0, 1.0, 480), target, 512, 512, true) == 512,
          "growth stops at the maximum");
    check(AdaptivePreviewDimension(Measured(true, 20.0, 10.0, 640), target, 2560, 2560, true) == 640,
          "a preview near the budget keeps its size");
    check(AdaptivePreviewDimension(Measured(true, 25.0, 10.0, 640), target, 2560, 2560, true) == 640,
          "a preview slightly over the budget keeps its size");
    check(AdaptivePreviewDimension(Measured(true, 50.0, 10.0, 1280), target, 2560, 2560, true) == 864,
          "a preview clearly over the budget shrinks at once");
    {
        // A fast device reaches the full resolution: the preview is then a
        // one-sample first pass. The cost here is mostly fixed.
        int edge = 256;
        for (int move = 0; move < 40; ++move) {
            const double pixels = double(edge) * edge * 9 / 16;
            edge = AdaptivePreviewDimension(Measured(true, 4.0 + pixels * 2e-6, 12.0, unsigned(edge)), target,
                                            2536, 2536, true);
        }
        check(edge == 2536, "cheap tracing grows the preview to the full resolution");
    }
    {
        // A slow device settles below it and stays there.
        int edge = 256, previous = 0, changes = 0;
        for (int move = 0; move < 60; ++move) {
            const double pixels = double(edge) * edge * 9 / 16;
            previous = edge;
            edge = AdaptivePreviewDimension(Measured(true, 2.0 + pixels * 2e-5, 12.0, unsigned(edge)), target,
                                            2536, 2536, true);
            if (move >= 40 && edge != previous) ++changes;
        }
        check(edge < 2536 && edge > 480, "a slower device settles between the floor and the full resolution");
        check(changes == 0, "the settled size holds");
    }

    // A mid-range GPU behind a 3200x1800 viewport: publication alone fills
    // the target and the tracing has a fixed part. The preview must settle
    // at a large size, not shrink to blocks.
    {
        Settled const settled = Run({6.0, 2e-6, 40.0, 0.0}, 3200, 80, 20);
        check(settled.low >= 1600, "a large viewport with a slow publication settles at a large preview");
        check(settled.low == settled.high, "the large viewport's preview size holds");
    }
    {
        // The same with noisy timings: the size stays large and bounded.
        Settled const settled = Run({6.0, 2e-6, 40.0, 0.3}, 3200, 200, 150);
        check(settled.low >= 1280, "noisy timings do not ratchet the preview down");
        check(settled.high <= 3200, "noisy timings keep the preview within the view");
    }
    {
        // A fixed tracing cost over the budget on its own holds the preview
        // at the floor rather than shrinking it further.
        Settled const settled = Run({20.0, 0.0, 40.0, 0.2}, 3200, 80, 40);
        check(settled.low == 480 && settled.high == 480, "a fixed cost over the budget sits at the floor");
    }
    {
        // Even a hopelessly slow device keeps the floor.
        Settled const settled = Run({500.0, 1e-4, 40.0, 0.0}, 3200, 40, 20);
        check(settled.low == 480, "the GPU preview never goes below a quarter of the view, up to 480");
        Settled const small = Run({500.0, 1e-4, 40.0, 0.0}, 800, 40, 20);
        check(small.low == 200, "a small view's floor is a quarter of it");
    }
    check(AdaptivePreviewDimension(Measured(false, 1e6, 1.0, 96), target, 96, 1920, false) == 48,
          "the CPU preview never goes below 48");
    check(AdaptivePreviewDimension(Measured(true, 1e6, 1.0, 64), target, 64, 2536, true) == 64,
          "the floor respects a lower maximum");

    // A CPU measurement does not size a GPU preview, nor the reverse.
    check(AdaptivePreviewDimension(Measured(false, 500.0, 30.0, 96), target, 512, 512, true) == 256,
          "a CPU measurement is ignored by the GPU");
    check(AdaptivePreviewDimension(Measured(true, 1.0, 1.0, 512), target, 96, 1920, false) == 96,
          "a GPU measurement is ignored by the CPU");

    // Direct-light previews (PreviewMode::Direct): sessions keep path-traced
    // previews by default; a direct preview starts at the full view on a GPU
    // and at its floor on the CPU, then follows the target between the floor
    // (previewMinScale of the view) and the view.
    check(prism::session::ProgressiveSettings{}.previewMode == prism::session::PreviewMode::PathTraced,
          "sessions preview path traced by default");
    check(prism::session::ProgressiveSettings{}.previewHoldSamples == 0, "no hold by default");
    check(prism::session::ProgressiveSettings{}.previewMinScale == 0.5f, "the direct floor is half the view");
    using prism::session::AdaptiveDirectPreviewDimension;
    check(AdaptiveDirectPreviewDimension({}, target, 1920, 960, true) == prism::session::kFirstGpuDirectPreview,
          "a GPU direct preview starts at most at kFirstGpuDirectPreview");
    check(AdaptiveDirectPreviewDimension({}, target, 800, 400, true) == 800, "a GPU direct preview starts full");
    check(AdaptiveDirectPreviewDimension({}, target, 1920, 960, false) == 960, "a CPU direct preview starts at the floor");
    check(AdaptiveDirectPreviewDimension(Measured(false, 1e6, 1.0, 1920), target, 1920, 960, false) == 960,
          "a slow direct preview stays at the floor");
    check(AdaptiveDirectPreviewDimension(Measured(true, 1.0, 1.0, 1600), target, 1920, 960, true) == 1920,
          "a fast direct preview grows to the full view");
    check(AdaptiveDirectPreviewDimension(Measured(true, 1.0, 1.0, 1920), target, 1920, 960, true) == 1920,
          "a fast direct preview stays at the full view");
    check(AdaptiveDirectPreviewDimension(Measured(false, 1.0, 1.0, 960), target, 1920, 1920, false) == 1920,
          "a floor of the full view is the full view");
    check(AdaptiveDirectPreviewDimension(Measured(false, 1.0, 1.0, 64), target, 64, 960, false) == 64,
          "a maximum below the floor wins");
    {
        // A CPU direct preview whose cost is per pixel settles within the
        // target, between the floor and the view.
        int edge = AdaptiveDirectPreviewDimension({}, target, 1920, 960, false);
        for (int i = 0; i < 40; ++i) {
            const double trace = 2.0 + 25.0 * double(edge) * edge * 9 / 16 / 1e6;
            edge = AdaptiveDirectPreviewDimension(Measured(false, trace, 2.0, unsigned(edge)), target, 1920, 960,
                                                  false);
            check(edge >= 960 && edge <= 1920, "a direct preview leaves its range");
        }
        const double trace = 2.0 + 25.0 * double(edge) * edge * 9 / 16 / 1e6;
        check(trace <= target * 1.15, "a direct preview settles over the target");
        check(edge > 960, "a direct preview within the target does not grow");
    }

    {
        // The approximate preview's filter: a constant stays (split in direct
        // and indirect light or not); noise on a flat surface is smoothed; a
        // crease (different normals), a silhouette (different distances) and
        // two placements side by side are not blurred.
        using prism::session::ApproximateGuidePixel;
        using prism::session::FilterApproximatePreview;
        constexpr unsigned w = 32, h = 24;
        std::vector<float> colour(size_t(w) * h * 4);
        std::vector<ApproximateGuidePixel> guides(size_t(w) * h);
        prism::session::ApproximateFilterScratch scratch;
        auto set = [&](unsigned x, unsigned y, float value, float nx, float nz, float distance,
                       float direct = 0.0f, uint32_t instance = 0u) {
            float *c = colour.data() + (size_t(y) * w + x) * 4;
            c[0] = c[1] = c[2] = value;
            c[3] = 1.0f;
            ApproximateGuidePixel &g = guides[size_t(y) * w + x];
            g.normal[0] = nx; g.normal[1] = 0.0f; g.normal[2] = nz;
            g.distance = distance;
            // A camera looking down -z from the origin: the hit's position.
            g.position[0] = (float(x) - 0.5f * w) * 0.01f * distance;
            g.position[1] = (float(y) - 0.5f * h) * 0.01f * distance;
            g.position[2] = -distance;
            g.direct[0] = g.direct[1] = g.direct[2] = direct;
            g.instance = instance;
        };
        auto at = [&](unsigned x, unsigned y) { return colour[(size_t(y) * w + x) * 4]; };
        auto constantImage = [&](float direct) {
            for (unsigned y = 0; y < h; ++y)
                for (unsigned x = 0; x < w; ++x) set(x, y, 0.25f, 0.0f, 1.0f, 10.0f, direct);
            FilterApproximatePreview(colour.data(), guides.data(), w, h, scratch);
            bool constant = true;
            for (unsigned y = 0; y < h; ++y)
                for (unsigned x = 0; x < w; ++x) constant = constant && std::abs(at(x, y) - 0.25f) < 1e-5f;
            return constant;
        };
        check(constantImage(0.0f), "the filter changes a constant image");
        check(constantImage(0.1f), "the filter changes a constant image split in direct and indirect light");

        unsigned state = 1u;
        auto noise = [&] { state = state * 1664525u + 1013904223u; return float(state >> 8) / float(1u << 24); };
        for (float share : {0.0f, 0.5f}) {
            double before = 0.0, after = 0.0;
            for (unsigned y = 0; y < h; ++y)
                for (unsigned x = 0; x < w; ++x) {
                    const float v = 0.5f * noise();
                    set(x, y, v, 0.0f, 1.0f, 10.0f, share * v);
                    before += (v - 0.25f) * (v - 0.25f);
                }
            FilterApproximatePreview(colour.data(), guides.data(), w, h, scratch);
            for (unsigned y = 0; y < h; ++y)
                for (unsigned x = 0; x < w; ++x) after += (at(x, y) - 0.25f) * (at(x, y) - 0.25f);
            check(after < 0.1 * before, "the filter leaves most of the noise on a flat surface");
        }

        auto split = [&](auto setHalf, char const *what, ApproximateFilterOptions const &options = {}) {
            for (unsigned y = 0; y < h; ++y)
                for (unsigned x = 0; x < w; ++x) setHalf(x, y, x < w / 2);
            FilterApproximatePreview(colour.data(), guides.data(), w, h, scratch, options);
            check(std::abs(at(w / 2 - 1, h / 2) - 1.0f) < 1e-3f && at(w / 2, h / 2) < 1e-3f, what);
        };
        split([&](unsigned x, unsigned y, bool left) {
            if (left) set(x, y, 1.0f, 0.0f, 1.0f, 10.0f, 0.5f);
            else set(x, y, 0.0f, 1.0f, 0.0f, 10.0f);
        }, "the filter blurs across a crease");
        split([&](unsigned x, unsigned y, bool left) {
            if (left) set(x, y, 1.0f, 0.0f, 1.0f, 5.0f, 0.5f);
            else set(x, y, 0.0f, 0.0f, 1.0f, 20.0f);
        }, "the filter blurs across a silhouette");
        split([&](unsigned x, unsigned y, bool left) {
            set(x, y, left ? 1.0f : 0.0f, 0.0f, 1.0f, 10.0f, left ? 0.5f : 0.0f, left ? 1u : 2u);
        }, "the filter blurs across placements", [] {
            ApproximateFilterOptions options;
            options.placement = true; // PRISM_TMP_PREVIEW_PLACEMENT=1
            return options;
        }());

        // A non-finite guide leaves the image finite.
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 0; x < w; ++x) set(x, y, 0.5f * noise(), 0.0f, 1.0f, 10.0f);
        guides[size_t(h / 2) * w + w / 2].normal[0] = std::nanf("");
        guides[size_t(h / 2) * w + w / 2 + 1].distance = std::nanf("");
        FilterApproximatePreview(colour.data(), guides.data(), w, h, scratch);
        bool finite = true;
        for (float v : colour) finite = finite && std::isfinite(v);
        check(finite, "a non-finite guide made the filtered preview non-finite");
    }

    if (failures == 0) std::cout << "adaptive preview sizing: all checks passed\n";
    return failures == 0 ? 0 : 1;
}
