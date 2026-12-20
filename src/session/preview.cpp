// The progressive loop's previews: the low-resolution preview render, and
// the device preparation with the CPU preview that covers a GPU device's.

#include "preview.h"

#include "denoise_worker.h"
#include "progressive_engine.h"
#include "preview_upsample.h"

#include "camera/camera_ray_diagnostics.h"
#include "core/load_profile.h"
#include "core/progress.h"
#include "core/render_profile.h"
#include "renderer/renderer_context.h"
#include "scene/scene_manager.h"

#include <tbb/blocked_range2d.h>
#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>

#if defined(_M_X64) || defined(__x86_64__)
#include <xmmintrin.h>
#endif

#include <OpenImageIO/imageio.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>

namespace prism::session {

namespace {

constexpr const char *kGpuPreviewDevice = "cpu (preview while the GPU prepares)";

// Waits for a device job, returning false (and leaving the job running) as
// soon as the target asks the render thread to stop.
template <class T>
bool WaitForDeviceJob(std::future<T> &job, ProgressiveTarget const &target)
{
    while (job.wait_for(std::chrono::milliseconds(2)) != std::future_status::ready)
        if (target.StopRequested()) return false;
    return true;
}

} // namespace

static int PreviewFloorDimension(int viewDimension, int maxDimension, bool gpu)
{
    // A GPU preview keeps at least a quarter of the view (up to 480 pixels):
    // below that the image is blocks, and a smaller preview saves little on
    // a device whose cost is mostly fixed.
    const int floor = gpu ? std::min(480, std::max(viewDimension, 16) / 4) : 48;
    return std::clamp(floor, 16, std::max(maxDimension, 16));
}

// The next long edge from the last preview's cost, between floor and
// maxDimension (AdaptivePreviewDimension).
static int ScaledPreviewDimension(PreviewMeasurement const &last, int targetMilliseconds, int maxDimension,
                                  int floor)
{
    const double target = static_cast<double>(std::clamp(targetMilliseconds, 1, 1000));
    // Publication is not scaled with the preview, but it must not squeeze
    // the tracing's budget to a sliver either: when it alone fills the
    // target (a large viewport), no preview size meets the target and a
    // tiny budget only shrinks the preview to blocks.
    const double budget = std::max(target - last.publicationMilliseconds, target * 0.5);
    const int edge = static_cast<int>(std::max(last.width, last.height));
    const double trace = std::max(last.traceMilliseconds, 0.01);
    // A preview's cost is mostly fixed (dispatch, readback, the host's pass
    // over its pixels) until it is large, so the square-root model
    // overestimates what a larger one costs: growth is gradual and only a
    // preview well within the budget grows. It shrinks only when clearly
    // over the budget, so timing noise does not ratchet it down. Between
    // the two the size holds, so it does not pump between neighbouring
    // sizes from one move to the next.
    double scale = 1.0;
    if (trace > budget * 1.15) scale = std::max(std::sqrt(budget / trace), 0.5);
    else if (trace < budget * 0.7) scale = std::min(std::sqrt(budget / trace), 1.25);
    if (scale == 1.0) return std::clamp(edge, floor, maxDimension);
    // Sizes step in multiples of 16 pixels, except the maximum.
    int next = static_cast<int>(std::lround(edge * scale));
    next = scale > 1.0 ? (next + 15) / 16 * 16 : next / 16 * 16;
    if (next <= edge && scale > 1.0) next = edge + 16;
    return std::clamp(next, floor, maxDimension);
}

int AdaptivePreviewDimension(PreviewMeasurement const &last, int targetMilliseconds, int maxDimension,
                             int viewDimension, bool gpu)
{
    maxDimension = std::max(maxDimension, 16);
    const int floor = PreviewFloorDimension(viewDimension, maxDimension, gpu);
    if (!last.valid || last.gpu != gpu || last.width == 0 || last.height == 0)
        return std::clamp(gpu ? 256 : 96, floor, maxDimension);
    return ScaledPreviewDimension(last, targetMilliseconds, maxDimension, floor);
}

int AdaptiveDirectPreviewDimension(PreviewMeasurement const &last, int targetMilliseconds, int maxDimension,
                                   int floorDimension, bool gpu)
{
    maxDimension = std::max(maxDimension, 16);
    const int floor = std::clamp(floorDimension, 16, maxDimension);
    // A GPU starts at the full size (a direct preview is cheap there) up to
    // kFirstGpuDirectPreview, the CPU at the floor; both then follow the
    // target.
    if (!last.valid || last.gpu != gpu || last.width == 0 || last.height == 0)
        return gpu ? std::min(maxDimension, kFirstGpuDirectPreview) : floor;
    return ScaledPreviewDimension(last, targetMilliseconds, maxDimension, floor);
}

namespace {

// Non-finite guides (a degenerate normal) would weigh nothing, even against
// themselves: they become "no surface" (zero normal) at distance 0.
void SanitizeGuide(ApproximateGuidePixel &guide)
{
    bool finite = std::isfinite(guide.distance);
    for (int c = 0; c < 3; ++c) finite = finite && std::isfinite(guide.normal[c]);
    if (!finite) {
        guide.normal[0] = guide.normal[1] = guide.normal[2] = 0.0f;
        guide.distance = 0.0f;
    }
    bool primary = std::isfinite(guide.primaryDistance);
    for (int c = 0; c < 3; ++c)
        primary = primary && std::isfinite(guide.primaryNormal[c]) && std::isfinite(guide.position[c]);
    if (!primary) {
        for (int c = 0; c < 3; ++c) guide.primaryNormal[c] = guide.position[c] = 0.0f;
        guide.primaryDistance = 0.0f;
    }
    for (int c = 0; c < 3; ++c)
        if (!std::isfinite(guide.direct[c])) guide.direct[c] = 0.0f;
}

// The filter flushes subnormal floats to zero (a zero of the same sign), its
// inputs and the result of every operation, so that every device gives the
// same values bit for bit: GPUs flush subnormals or keep them as their
// drivers choose (shaders/gpu/approximate_filter.hlsl flushes each result by
// its bits). Inputs and the per-pixel steps flush by the bits (FlushBits);
// the neighbourhood loops run with the FPU's flush modes on x86-64 (FTZ and
// DAZ in MXCSR: no cost per operation), set and restored around each loop
// body (SubnormalFlush; a body runs no other task, so TBB's work stealing
// never sees the mode), and flush each result by its bits elsewhere (Flush).
// A sum of non-negative terms that are each normal or zero is normal or zero,
// so those sums go without.
inline float FlushBits(float x)
{
    const uint32_t bits = std::bit_cast<uint32_t>(x);
    return (bits & 0x7F800000u) != 0u ? x : std::bit_cast<float>(bits & 0x80000000u);
}
#if defined(_M_X64) || defined(__x86_64__)
struct SubnormalFlush {
    unsigned saved = _mm_getcsr();
    SubnormalFlush() { _mm_setcsr(saved | 0x8040u); } // FTZ, DAZ
    ~SubnormalFlush() { _mm_setcsr(saved); }
    SubnormalFlush(SubnormalFlush const &) = delete;
    SubnormalFlush &operator=(SubnormalFlush const &) = delete;
};
inline float Flush(float x) { return x; }
#else
struct SubnormalFlush {};
inline float Flush(float x) { return FlushBits(x); }
#endif

// exp(-x) for x >= 0, within a few 1e-7 relative of std::exp: the filter
// takes one per tap, so a polynomial in the fraction (2^f on [0, 1)) and the
// exponent's bits replace the library call. 0 past x = 80 (and for NaN).
inline float NegativeExp(float x)
{
    if (!(x < 80.0f)) return 0.0f;
    const float y = Flush(-x * 1.44269504f);
    int whole = static_cast<int>(y);
    if (static_cast<float>(whole) > y) --whole;
    const float f = Flush(y - static_cast<float>(whole));
    float p = 1.8775767e-3f;
    p = Flush(p * f) + 8.9893397e-3f;
    p = Flush(p * f) + 5.5826318e-2f;
    p = Flush(p * f) + 2.4015361e-1f;
    p = Flush(p * f) + 6.9315308e-1f;
    p = Flush(p * f) + 9.9999994e-1f;
    return Flush(p * std::bit_cast<float>(static_cast<uint32_t>(whole + 127) << 23));
}

inline float Dot(float const *a, float const *b)
{
    return Flush(Flush(Flush(a[0] * b[0]) + Flush(a[1] * b[1])) + Flush(a[2] * b[2]));
}

inline float Cos8(float const *a, float const *b)
{
    const float c = std::max(0.0f, Dot(a, b));
    const float c2 = Flush(c * c), c4 = Flush(c2 * c2);
    return Flush(c4 * c4);
}

// The distance of q's primary hit from p's tangent plane: zero on a plane
// however steeply it is seen, large across a step or an object in front.
inline float PlaneDistance(float const *normal, float const *p, float const *q)
{
    const float d[3] = {Flush(q[0] - p[0]), Flush(q[1] - p[1]), Flush(q[2] - p[2])};
    return std::abs(Dot(normal, d));
}

// The guides' part of a tap's weight between the centre p and q: the
// placement (different ones never mix), the normal (none matches only none),
// cos^8, soft enough that a curved silhouette's pixels find neighbours, and
// the distance from p's tangent plane relative to p's distance, which tells
// an object from what lies behind it: its term is added to `exponent`
// (`step`: the pass's, 1 / (0.02 step)). Past mirrors and glass the path
// length takes the plane's place, and the primary hits' normal and plane stop
// the filter too (the mirror's and the glass's own silhouettes).
inline float GuideTerm(ApproximateFilterGuide const &gp, float step, ApproximateFilterGuide const &gq,
                       float &exponent, ApproximateFilterOptions const &options)
{
    if ((options.placement || options.vertexGuides) && gp.instance != gq.instance) return 0.0f;
    if (gp.none | gq.none) return (gp.none & gq.none) ? 1.0f : 0.0f;
    float weight = Cos8(gp.normal, gq.normal);
    if (!options.vertexGuides) {
        if (options.plane)
            exponent += Flush(Flush(PlaneDistance(gp.normal, gp.position, gq.position) * gp.inverseDistance) * step);
        else // the difference of the distances, relative to p's (0.02 step of it)
            exponent += Flush(std::abs(Flush(gp.distance - gq.distance)) /
                              (Flush(std::max(gp.distance, 1e-6f) / step) + 1e-6f));
        return weight;
    }
    exponent += Flush(Flush(std::abs(Flush(gp.distance - gq.distance)) * gp.inverseDistance) * step);
    if (gp.primaryInstance != gq.primaryInstance) return 0.0f;
    if (gp.primaryNone | gq.primaryNone) return (gp.primaryNone & gq.primaryNone) ? weight : 0.0f;
    exponent += Flush(Flush(PlaneDistance(gp.primaryNormal, gp.position, gq.position) * gp.primaryInverseDistance) *
                      step);
    return Flush(weight * Cos8(gp.primaryNormal, gq.primaryNormal));
}

// One component of the approximate preview (FilterApproximatePreview): RGB
// with 4 floats per pixel in `value` (the 4th takes the variance), filtered
// by `passes` a-trous passes; the result is returned in the same layout.
// `luminanceStops`: luminance differences against the local noise weigh too
// (shadow edges).
void FilterApproximateComponent(std::vector<float> &value, std::vector<float> &other,
                                ApproximateFilterGuide const *guides, int w, int h, int passes,
                                bool luminanceStops, ApproximateFilterOptions const &options)
{
    const size_t count = size_t(w) * h;
    auto luminance = [](float const *c) {
        return Flush(Flush(Flush(0.2126f * c[0]) + Flush(0.7152f * c[1])) + Flush(0.0722f * c[2]));
    };
    other.resize(count * 4);
    // The noise: the luminance variance over each pixel's 3x3 neighbours.
    tbb::parallel_for(0, h, [&](int y) {
        const SubnormalFlush flush;
        for (int x = 0; x < w; ++x) {
            double sum = 0.0, squares = 0.0;
            int n = 0;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    const int sx = x + dx, sy = y + dy;
                    if (sx < 0 || sy < 0 || sx >= w || sy >= h) continue;
                    const double l = luminance(value.data() + (size_t(sy) * w + sx) * 4);
                    sum += l;
                    squares += l * l;
                    ++n;
                }
            const double mean = sum / n;
            other[(size_t(y) * w + x) * 4 + 3] = Flush(float(std::max(0.0, squares / n - mean * mean)));
        }
    });
    tbb::parallel_for(size_t(0), count, [&](size_t i) { value[i * 4 + 3] = other[i * 4 + 3]; });
    static constexpr float kKernel[5] = {1.0f / 16.0f, 1.0f / 4.0f, 3.0f / 8.0f, 1.0f / 4.0f, 1.0f / 16.0f};
    static constexpr float kLuminanceSigma = 4.0f;
    for (int pass = 0; pass < passes; ++pass) {
        const int step = 1 << pass;
        const float stepScale = 1.0f / (0.02f * float(step));
        std::vector<float> const &from = value;
        std::vector<float> &to = other;
        tbb::parallel_for(0, h, [&](int y) {
            const SubnormalFlush flush;
            for (int x = 0; x < w; ++x) {
                const size_t p = size_t(y) * w + x;
                float const *cp = from.data() + p * 4;
                ApproximateFilterGuide const &gp = guides[p];
                const float lp = luminance(cp);
                const float stop = luminanceStops
                    ? Flush(1.0f / Flush(Flush(kLuminanceSigma * Flush(std::sqrt(cp[3]))) + 1e-4f))
                    : 0.0f;
                float sum[3] = {0.0f, 0.0f, 0.0f};
                float variance = 0.0f, total = 0.0f;
                for (int j = -2; j <= 2; ++j) {
                    const int sy = y + j * step;
                    if (sy < 0 || sy >= h) continue;
                    for (int i = -2; i <= 2; ++i) {
                        const int sx = x + i * step;
                        if (sx < 0 || sx >= w) continue;
                        const size_t q = size_t(sy) * w + sx;
                        float const *cq = from.data() + q * 4;
                        float exponent = 0.0f;
                        const float g = GuideTerm(gp, stepScale, guides[q], exponent, options);
                        if (g <= 0.0f) continue;
                        if (luminanceStops)
                            exponent += Flush(std::abs(Flush(lp - luminance(cq))) * stop);
                        const float weight = Flush(Flush(Flush(kKernel[i + 2] * kKernel[j + 2]) * g) *
                                                   (exponent > 0.0f ? NegativeExp(exponent) : 1.0f));
                        // Sums of non-negative terms that are normal or zero
                        // stay so: they need no flush.
                        for (int c = 0; c < 3; ++c) sum[c] += Flush(weight * cq[c]);
                        variance += Flush(Flush(weight * weight) * cq[3]);
                        total += weight;
                    }
                }
                // The centre weighs in (its guides are finite), so total > 0.
                float *dst = to.data() + p * 4;
                if (!(total > 0.0f)) {
                    std::copy_n(cp, 4, dst);
                    continue;
                }
                for (int c = 0; c < 3; ++c) dst[c] = Flush(sum[c] / total);
                dst[3] = Flush(variance / Flush(total * total));
            }
        });
        value.swap(other);
    }
}

// The guides as the weights read them (unit normals, inverse distances).
void PrepareFilterGuides(ApproximateGuidePixel const *guides, size_t count, std::vector<ApproximateFilterGuide> &out)
{
    out.resize(count);
    tbb::parallel_for(size_t(0), count, [&](size_t i) {
        const SubnormalFlush flush;
        ApproximateGuidePixel const &from = guides[i];
        ApproximateFilterGuide &to = out[i];
        auto unit = [](float const *from, float *dst) {
            const float n[3] = {FlushBits(from[0]), FlushBits(from[1]), FlushBits(from[2])};
            const float length = Dot(n, n);
            const bool none = !(length >= 1e-6f);
            const float inverse = none ? 0.0f : Flush(1.0f / Flush(std::sqrt(length)));
            for (int c = 0; c < 3; ++c) dst[c] = Flush(n[c] * inverse);
            return none ? 1u : 0u;
        };
        to.none = unit(from.normal, to.normal);
        to.distance = FlushBits(from.distance);
        to.inverseDistance = Flush(1.0f / std::max(to.distance, 1e-6f));
        to.instance = from.instance;
        for (int c = 0; c < 3; ++c) to.position[c] = FlushBits(from.position[c]);
        to.primaryNone = unit(from.primaryNormal, to.primaryNormal);
        to.primaryInverseDistance = Flush(1.0f / std::max(FlushBits(from.primaryDistance), 1e-6f));
        to.primaryInstance = from.primaryInstance;
    });
}

// The passes of a preview at `scale` of the view's size within
// kApproximateFootprint (the last step's footprint, 2 * step / scale).
int FootprintPasses(int passes, float scale, bool cap)
{
    if (!cap) return passes;
    int allowed = 1;
    while (allowed < passes && 2.0f * float(1 << allowed) <= kApproximateFootprint * scale) ++allowed;
    return std::min(passes, allowed);
}

} // namespace

void FilterApproximatePreview(float *colour, ApproximateGuidePixel const *guides, unsigned width, unsigned height,
                              ApproximateFilterScratch &scratch, ApproximateFilterOptions const &options)
{
    if (width == 0 || height == 0) return;
    const size_t count = static_cast<size_t>(width) * height;
    // The whole radiance in `direct`; or the direct light and the rest
    // (indirect) apart: the indirect light is the noisier and smoother, and
    // takes more passes (a wider filter).
    std::vector<float> &direct = scratch.direct, &indirect = scratch.indirect, &work = scratch.work;
    direct.resize(count * 4);
    if (options.split) indirect.resize(count * 4);
    tbb::parallel_for(size_t(0), count, [&](size_t i) {
        for (int c = 0; c < 3; ++c) {
            const float total = std::isfinite(colour[i * 4 + c]) ? std::max(FlushBits(colour[i * 4 + c]), 0.0f) : 0.0f;
            if (!options.split) {
                direct[i * 4 + c] = total;
                continue;
            }
            const float d =
                std::isfinite(guides[i].direct[c]) ? std::clamp(FlushBits(guides[i].direct[c]), 0.0f, total) : total;
            direct[i * 4 + c] = d;
            indirect[i * 4 + c] = FlushBits(total - d);
        }
    });
    const int w = int(width), h = int(height);
    // PRISM_TMP (FIREFLY): a firefly (a pixel far above its neighbours'
    // mean) is brought down to a multiple of that mean, both components alike.
    if (options.firefly) {
        auto luminance = [&](size_t i) {
            static constexpr float kWeights[3] = {0.2126f, 0.7152f, 0.0722f};
            float l = 0.0f;
            for (int c = 0; c < 3; ++c)
                l = Flush(l + Flush(kWeights[c] *
                                    Flush(direct[i * 4 + c] + (options.split ? indirect[i * 4 + c] : 0.0f))));
            return l;
        };
        work.resize(count);
        tbb::parallel_for(0, h, [&](int y) {
            const SubnormalFlush flush;
            for (int x = 0; x < w; ++x) {
                double sum = 0.0;
                int n = 0;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int sx = x + dx, sy = y + dy;
                        if ((dx == 0 && dy == 0) || sx < 0 || sy < 0 || sx >= w || sy >= h) continue;
                        sum += luminance(size_t(sy) * w + sx);
                        ++n;
                    }
                const size_t i = size_t(y) * w + x;
                const float l = luminance(i);
                const float limit = n > 0 ? Flush(Flush(8.0f * Flush(float(sum / n))) + 1e-3f) : l;
                work[i] = l > limit ? Flush(limit / l) : 1.0f;
            }
        });
        tbb::parallel_for(size_t(0), count, [&](size_t i) {
            for (int c = 0; c < 3; ++c) {
                direct[i * 4 + c] = FlushBits(direct[i * 4 + c] * work[i]);
                if (options.split) indirect[i * 4 + c] = FlushBits(indirect[i * 4 + c] * work[i]);
            }
        });
    }
    PrepareFilterGuides(guides, count, scratch.guides);
    const float scale = std::clamp(options.scale, 1e-3f, 1.0f);
    FilterApproximateComponent(direct, work, scratch.guides.data(), w, h,
                               FootprintPasses(options.split ? options.directPasses : options.passes, scale, options.footprintCap), true,
                               options);
    if (options.split)
        FilterApproximateComponent(indirect, work, scratch.guides.data(), w, h,
                                   FootprintPasses(options.indirectPasses, scale, options.footprintCap), options.indirectStops, options);
    tbb::parallel_for(size_t(0), count, [&](size_t i) {
        for (int c = 0; c < 3; ++c)
            colour[i * 4 + c] = FlushBits(direct[i * 4 + c] + (options.split ? indirect[i * 4 + c] : 0.0f));
    });
}

// PRISM_TMP: the approximate preview denoised by OIDN instead of the a-trous
// filter (PRISM_TMP_PREVIEW_DENOISER 1: guided by the primary hits' normals
// with a white albedo, as OIDN takes a normal only with an albedo; 2: with
// the albedo, filtered by the guides first). The auxiliary images are never
// declared clean (prefilter off). Returns false when no denoiser runs.
static bool DenoiseApproximatePreview(device::RenderDevice &renderDevice, float *colour,
                                      ApproximateGuidePixel const *guides, std::vector<float> const *albedo,
                                      unsigned width, unsigned height, ApproximateFilterScratch &scratch,
                                      ApproximateFilterOptions const &options)
{
    std::string error;
    auto denoiser = renderDevice.CreateDenoiser(&error);
    if (!denoiser || width == 0 || height == 0) return false;
    const size_t count = size_t(width) * height;
    // All the images in the preview's row order (rows bottom first).
    std::vector<float> color(count * 3), normals(count * 3), albedos(count * 3, 1.0f);
    if (albedo && albedo->size() >= count * 4) {
        PrepareFilterGuides(guides, count, scratch.guides);
        std::vector<float> &value = scratch.direct;
        value.assign(albedo->begin(), albedo->begin() + count * 4);
        FilterApproximateComponent(value, scratch.work, scratch.guides.data(), int(width), int(height),
                                   FootprintPasses(2, options.scale, options.footprintCap), false, options);
        tbb::parallel_for(size_t(0), count, [&](size_t i) {
            for (int c = 0; c < 3; ++c) albedos[i * 3 + c] = std::clamp(value[i * 4 + c], 0.0f, 1.0f);
        });
    }
    tbb::parallel_for(size_t(0), count, [&](size_t i) {
        ApproximateGuidePixel const &g = guides[i];
        float const *n = options.vertexGuides ? g.primaryNormal : g.normal;
        for (int c = 0; c < 3; ++c) {
            color[i * 3 + c] = std::isfinite(colour[i * 4 + c]) ? std::max(colour[i * 4 + c], 0.0f) : 0.0f;
            normals[i * 3 + c] = n[c];
        }
    });
    device::DenoiseRequest request;
    request.width = width;
    request.height = height;
    request.color = {color.data(), 3u};
    request.albedo = {albedos.data(), 3u};
    request.normal = {normals.data(), 3u};
    request.output = color.data();
    request.outputStride = 3;
    request.settings.quality = device::DenoiseQuality::Fast;
    request.settings.prefilter = false;
    try {
        denoiser->Denoise(request);
    } catch (std::exception const &) {
        return false;
    }
    tbb::parallel_for(size_t(0), count, [&](size_t i) { std::copy_n(color.data() + i * 3, 3, colour + i * 4); });
    return true;
}

// Test hook: PRISM_TEST_PREVIEW_DELAY_MS="trace,publication[,trace per
// megapixel]" adds those delays to every preview, as a slower device or a
// larger viewport would, to exercise the adaptive sizing.
struct PreviewDelay {
    double trace = 0.0, publication = 0.0, tracePerMegapixel = 0.0;
};

static PreviewDelay const &TestPreviewDelay()
{
    static PreviewDelay const delay = [] {
        PreviewDelay d;
        if (const char *value = std::getenv("PRISM_TEST_PREVIEW_DELAY_MS"); value && *value)
            std::sscanf(value, "%lf,%lf,%lf", &d.trace, &d.publication, &d.tracePerMegapixel);
        for (double *v : {&d.trace, &d.publication, &d.tracePerMegapixel})
            *v = std::isfinite(*v) ? std::clamp(*v, 0.0, 10000.0) : 0.0;
        return d;
    }();
    return delay;
}

static void SleepMilliseconds(double milliseconds)
{
    if (milliseconds > 0.0)
        std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(milliseconds));
}

// PRISM_TMP: the approximate preview's parts, switchable for comparisons
// (PRISM_TMP_PREVIEW_<name>, an integer; unset: the fallback).
static int TmpPreviewSwitch(char const *name, int fallback)
{
    char variable[64];
    std::snprintf(variable, sizeof(variable), "PRISM_TMP_PREVIEW_%s", name);
    char const *value = std::getenv(variable);
    return value && *value ? std::atoi(value) : fallback;
}

static_assert(sizeof(ApproximateGuidePixel) == 64, "the device filters read the guides as 16 words");

// PRISM_TMP: writes an RGBA float image (the device filter's check).
static void WriteTmpFilterImage(std::string const &path, float const *pixels, unsigned width, unsigned height)
{
    auto out = OIIO::ImageOutput::create(path);
    if (!out) return;
    OIIO::ImageSpec spec(int(width), int(height), 4, OIIO::TypeDesc::FLOAT);
    if (!out->open(path, spec)) return;
    out->write_image(OIIO::TypeDesc::FLOAT, pixels);
    out->close();
}

// The approximate preview's a-trous filter on the render device
// (RenderDevice::FilterPreview), which gives the host filter's values bit for
// bit; false when the device has none, and the host filters.
static bool FilterPreviewOnDevice(device::RenderDevice &renderDevice, float *colour,
                                  ApproximateGuidePixel const *guides, unsigned width, unsigned height,
                                  ApproximateFilterScratch &scratch, ApproximateFilterOptions const &options)
{
    // PRISM_TMP: GPU_FILTER=0 keeps the host filter.
    if (TmpPreviewSwitch("GPU_FILTER", 1) == 0) return false;
    device::PreviewFilterRequest request;
    request.colour = colour;
    request.guides = guides;
    request.width = width;
    request.height = height;
    request.split = options.split;
    request.firefly = options.firefly;
    request.vertexGuides = options.vertexGuides;
    request.plane = options.plane;
    request.placement = options.placement;
    request.indirectStops = options.indirectStops;
    const float scale = std::clamp(options.scale, 1e-3f, 1.0f);
    request.directPasses = FootprintPasses(options.split ? options.directPasses : options.passes, scale,
                                           options.footprintCap);
    request.indirectPasses = FootprintPasses(options.indirectPasses, scale, options.footprintCap);
    // PRISM_TMP: GPU_FILTER_CHECK=1 filters on the host too and counts the
    // pixels whose bits differ; PRISM_TMP_PREVIEW_GPU_FILTER_DUMP=<prefix>
    // writes both results (<prefix>_<n>_cpu.exr, _gpu.exr).
    const bool check = TmpPreviewSwitch("GPU_FILTER_CHECK", 0) != 0;
    std::vector<float> host, input;
    if (check) host.assign(colour, colour + size_t(width) * height * 4);
    if (check) input = host;
    if (!renderDevice.FilterPreview(request)) return false;
    if (check) {
        FilterApproximatePreview(host.data(), guides, width, height, scratch, options);
        size_t mismatches = 0;
        float maxDifference = 0.0f;
        for (size_t i = 0; i < host.size(); ++i) {
            if (std::bit_cast<uint32_t>(host[i]) == std::bit_cast<uint32_t>(colour[i])) continue;
            if (mismatches++ < 4)
                std::fprintf(stderr, "TMPFILTERDIFF pixel %zu channel %zu host %.9g (%08x) device %.9g (%08x)\n", i / 4,
                             i % 4, host[i], std::bit_cast<uint32_t>(host[i]), colour[i],
                             std::bit_cast<uint32_t>(colour[i]));
            const float difference = std::abs(host[i] - colour[i]);
            if (!(difference <= maxDifference)) maxDifference = difference;
        }
        std::cerr << "TMPFILTERCHECK " << width << 'x' << height << " split=" << options.split
                  << " vertex=" << options.vertexGuides << " passes=" << request.directPasses << '/'
                  << request.indirectPasses << " mismatches=" << mismatches << " max=" << maxDifference << '\n';
        if (char const *prefix = std::getenv("PRISM_TMP_PREVIEW_GPU_FILTER_DUMP"); prefix && *prefix) {
            static std::atomic<int> dumps{0};
            const int n = dumps++;
            WriteTmpFilterImage(std::string(prefix) + "_" + std::to_string(n) + "_cpu.exr", host.data(), width, height);
            WriteTmpFilterImage(std::string(prefix) + "_" + std::to_string(n) + "_gpu.exr", colour, width, height);
            // The filter's input: width, height, the colour (RGBA) and the guides.
            if (FILE *file = std::fopen((std::string(prefix) + "_" + std::to_string(n) + "_input.bin").c_str(), "wb")) {
                const uint32_t size[2] = {width, height};
                std::fwrite(size, sizeof(size), 1, file);
                std::fwrite(input.data(), sizeof(float), input.size(), file);
                std::fwrite(guides, sizeof(ApproximateGuidePixel), size_t(width) * height, file);
                std::fclose(file);
            }
        }
    }
    return true;
}

PreviewResult RenderPreview(SceneManager &scene, ProgressiveView const &view, ProgressiveSettings const &settings,
                            int previewMaxDimension, std::vector<ProgressiveOutput> const &outputs,
                            ProgressiveTarget &target, Frame const &frame, std::atomic<uint64_t> &colorTracedPixels,
                            device::RenderDevice &renderDevice, PreviewOptions const &options,
                            PreviewScratch *scratch)
{
    PreviewResult result;
    const unsigned width = view.width, height = view.height;
    if (width == 0 || height == 0) return result;
    // The host's share of the cost (the per-preview buffers, which grow
    // with the preview) counts with the device's tracing.
    auto const setupStart = std::chrono::steady_clock::now();

    const unsigned int maxPreviewEdge = static_cast<unsigned int>(std::max(previewMaxDimension, 16));
    if (width >= height) {
        result.width = std::min(width, maxPreviewEdge);
        result.height = std::max(1u, static_cast<unsigned int>(
            (static_cast<uint64_t>(height) * result.width + width / 2) / width));
    } else {
        result.height = std::min(height, maxPreviewEdge);
        result.width = std::max(1u, static_cast<unsigned int>(
            (static_cast<uint64_t>(width) * result.height + height / 2) / height));
    }

    struct Target {
        size_t output = 0;
        AovKind kind = AovKind::Unknown;
        size_t components = 0;
        std::vector<float> floats;
        std::vector<int> ints;
    };
    std::vector<Target> targets;
    bool needPrimary = false, needLight = false;
    const size_t pixels = static_cast<size_t>(result.width) * result.height;
    // Storage from the previous preview (its capacity; the values are reset).
    if (scratch && scratch->floats.size() < outputs.size()) scratch->floats.resize(outputs.size());
    if (scratch && scratch->ints.size() < outputs.size()) scratch->ints.resize(outputs.size());
    auto floatsOf = [&](size_t index, size_t count) {
        std::vector<float> v;
        if (scratch) v.swap(scratch->floats[index]);
        v.assign(count, 0.0f);
        return v;
    };
    auto intsOf = [&](size_t index, size_t count) {
        std::vector<int> v;
        if (scratch) v.swap(scratch->ints[index]);
        v.assign(count, -1);
        return v;
    };
    for (size_t index = 0; index < outputs.size(); ++index) {
        if (!outputs[index].bound) continue;
        Target t;
        t.output = index;
        t.kind = outputs[index].kind;
        // The denoised AOV shows the raw preview until the first denoise.
        if (output::ColorAov(t.kind)) {
            t.components = 4; t.floats = floatsOf(index, pixels * 4);
        } else if (output::LightAov(t.kind)) {
            t.components = 3; t.floats = floatsOf(index, pixels * 3);
            needLight = true;
        } else if (t.kind == AovKind::Normal || t.kind == AovKind::Neye || t.kind == AovKind::Peye ||
                   t.kind == AovKind::Pworld || t.kind == AovKind::St) {
            t.components = t.kind == AovKind::St ? 2 : 3;
            t.floats = floatsOf(index, pixels * t.components);
            needPrimary = true;
        } else if (t.kind == AovKind::Depth || t.kind == AovKind::CameraDepth) {
            t.components = 1; t.floats = floatsOf(index, pixels);
            needPrimary = true;
        } else if (t.kind == AovKind::PrimId || t.kind == AovKind::ElementId || t.kind == AovKind::InstanceId) {
            t.components = 1; t.ints = intsOf(index, pixels);
            needPrimary = true;
        } else {
            target.WarnUnsupported(index);
            continue;
        }
        targets.push_back(std::move(t));
    }
    // Hands the storage back for the next preview.
    struct ReturnStorage {
        std::vector<Target> &targets;
        PreviewScratch *scratch;
        ~ReturnStorage()
        {
            if (!scratch) return;
            for (Target &t : targets) {
                if (!t.floats.empty()) t.floats.swap(scratch->floats[t.output]);
                if (!t.ints.empty()) t.ints.swap(scratch->ints[t.output]);
            }
        }
    } returnStorage{targets, scratch};
    if (targets.empty()) return result;
    const bool hasColor = std::any_of(targets.begin(), targets.end(),
                                      [](Target const &t) { return output::ColorAov(t.kind); });
    // Denoising reads the albedo and normal guides of the light AOVs.
    std::vector<float> localDenoise;
    std::vector<float> &denoiseInput = scratch ? scratch->denoise : localDenoise;
    // An approximate preview is never denoised: it is filtered
    // (FilterApproximatePreview), guided by its guide vertices.
    const bool denoise = options.denoise && hasColor && !options.approximate;
    if (denoise) denoiseInput.assign(pixels * kDenoiseFloats, 0.0f);
    const bool filter = options.approximate && hasColor;
    std::vector<ApproximateGuidePixel> localGuides;
    std::vector<ApproximateGuidePixel> &guides = scratch ? scratch->guides : localGuides;
    if (filter) guides.assign(pixels, ApproximateGuidePixel{});
    // The guides: the primary hits (the pinhole ray through each pixel's
    // centre). PRISM_TMP: GUIDES=1 takes the guide vertices past mirrors and
    // glass, with the primary hits as a second stop; not with a lens, whose
    // camera rays (and guide vertices) jitter across the aperture: there the
    // filter blends the jittered silhouettes as the defocus would.
    const bool vertexGuides = filter && TmpPreviewSwitch("GUIDES", 0) != 0 &&
                              !(view.rays.apertureRadius > 0.0 && !view.rays.orthographic);
    // PRISM_TMP: DENOISER=1 or 2 denoises the approximate preview with OIDN
    // instead of the a-trous filter (DenoiseApproximatePreview); 2 reads the
    // albedo of the light AOVs.
    const int approximateDenoiser = filter ? TmpPreviewSwitch("DENOISER", 0) : 0;
    std::vector<float> approximateAlbedo;
    if (approximateDenoiser == 2) approximateAlbedo.assign(pixels * 4, 0.0f);
    result.tracedPixels = pixels;
    result.boundAovCount = targets.size();
    for (Target const &t : targets) result.publishedBytes += target.PublishedBytes(t.output);

    const double setupMilliseconds = 1000.0 * std::chrono::duration<double>(
        std::chrono::steady_clock::now() - setupStart).count();
    device::PreviewRequest request;
    request.camera = view.rays;
    request.width = width;
    request.height = height;
    request.previewWidth = result.width;
    request.previewHeight = result.height;
    // An approximate preview's noise is the same for every seed (its
    // filtered image is a fixed function of the view).
    request.seed = options.approximate ? 0u : static_cast<unsigned int>(settings.seed);
    request.shading.sampleClamp = settings.sampleClamp;
    request.shading.directClamp = settings.directClamp;
    request.shading.indirectClamp = settings.indirectClamp;
    // An approximate preview's camera rays leave through the pixel centres:
    // jittered single samples would leave noisy silhouettes, which its
    // filter keeps (it does not mix across edges).
    request.shading.pixelCenters = settings.pixelCenters || options.approximate;
    request.shading.nee = settings.nee;
    request.shading.exposureScale = view.exposureScale;
    request.shading.transparentEscapes = settings.transparentEscapes;
    request.directOnly = options.direct && !options.approximate;
    request.approximate = options.approximate;
    request.tracePrimary = needPrimary || filter;
    // Geometric outputs alone need no path: the primary rays only.
    request.traceColor = hasColor || needLight;
    request.colorPixels = &colorTracedPixels;
    // A direct-light or approximate preview is finished rather than
    // abandoned when the camera moves: it is no smaller than its floor, and a
    // camera that keeps moving would otherwise never show one. A path-traced
    // preview stops at once (the next, at most 96 pixels on the CPU, follows).
    if (!options.direct) request.stopRequested = [&target] { return target.StopRequested(); };
    request.traceMilliseconds = &result.traceMilliseconds;
    request.writePixel = [&](unsigned int px, unsigned int py, Color3 const &color, float coverage,
                             RayHit const *primary) {
        const size_t pixel = (static_cast<size_t>(result.height - 1 - py) * result.width + px);
        if (filter && primary && primary->geomid != RTC_INVALID_GEOMETRY_ID) {
            ApproximateGuidePixel &dst = guides[pixel];
            dst.primaryNormal[0] = primary->n.x(); dst.primaryNormal[1] = primary->n.y();
            dst.primaryNormal[2] = primary->n.z();
            dst.primaryDistance = primary->t;
            dst.primaryInstance = primary->instid != RTC_INVALID_GEOMETRY_ID ? primary->instid : primary->geomid;
            dst.position[0] = primary->p.x(); dst.position[1] = primary->p.y(); dst.position[2] = primary->p.z();
            if (!vertexGuides) {
                for (int c = 0; c < 3; ++c) dst.normal[c] = dst.primaryNormal[c];
                dst.distance = dst.primaryDistance;
                dst.instance = dst.primaryInstance;
            }
            SanitizeGuide(dst);
        }
        if (denoise) {
            float *dst = denoiseInput.data() + pixel * kDenoiseFloats;
            dst[0] = color.x(); dst[1] = color.y();
            dst[2] = color.z(); dst[3] = coverage;
        }
        for (Target &t : targets) {
            if (output::ColorAov(t.kind)) {
                float *dst = t.floats.data() + pixel * 4;
                dst[0] = color.x(); dst[1] = color.y();
                dst[2] = color.z(); dst[3] = coverage;
                continue;
            }
            if (!primary || output::LightAov(t.kind)) continue;
            target.ResolvePrimary(t.kind, *primary,
                t.floats.empty() ? nullptr : t.floats.data() + pixel * t.components,
                t.ints.empty() ? nullptr : t.ints.data() + pixel);
        }
    };
    // The traced guide (the direct light and the guide vertex) is read only
    // by the split filter and the vertex guides; without them the trace
    // skips it.
    if (filter && (vertexGuides || TmpPreviewSwitch("SPLIT", 0) != 0))
        request.writeApproximate = [&](unsigned int px, unsigned int py, device::ApproximatePixel const &guide) {
            ApproximateGuidePixel &dst = guides[static_cast<size_t>(result.height - 1 - py) * result.width + px];
            for (int c = 0; c < 3; ++c) dst.direct[c] = guide.direct[c];
            if (!vertexGuides) return;
            for (int c = 0; c < 3; ++c) dst.normal[c] = guide.normal[c];
            dst.distance = guide.distance;
            dst.instance = guide.instance;
            SanitizeGuide(dst);
        };
    if (needLight || denoise || approximateDenoiser == 2)
        request.writeLightAovs = [&](unsigned int px, unsigned int py, device::LightAovPixel const &aovs) {
            const size_t pixel = (static_cast<size_t>(result.height - 1 - py) * result.width + px);
            if (!approximateAlbedo.empty())
                for (int c = 0; c < 3; ++c) approximateAlbedo[pixel * 4 + c] = aovs.albedo[c];
            if (denoise) {
                float *dst = denoiseInput.data() + pixel * kDenoiseFloats;
                for (int c = 0; c < 3; ++c) {
                    dst[4 + c] = aovs.albedo[c];
                    dst[7 + c] = aovs.normal[c];
                }
            }
            for (Target &t : targets) {
                if (!output::LightAov(t.kind)) continue;
                Color3 const &value = LightAovValue(aovs, t.kind);
                float *dst = t.floats.data() + pixel * 3;
                dst[0] = value.x(); dst[1] = value.y(); dst[2] = value.z();
            }
        };
    if (!renderDevice.RenderPreview(scene, request)) return result;
    if (filter) {
        auto const filterStart = std::chrono::steady_clock::now();
        // Each colour output shows the filtered RGB and the raw coverage.
        ApproximateFilterScratch localWork;
        ApproximateFilterScratch &work = scratch ? scratch->filter : localWork;
        float const *filtered = nullptr;
        for (Target &t : targets) {
            if (!output::ColorAov(t.kind) || t.floats.size() < pixels * 4) continue;
            if (filtered) {
                for (size_t i = 0; i < pixels; ++i) std::copy_n(filtered + i * 4, 3, t.floats.data() + i * 4);
                continue;
            }
            ApproximateFilterOptions filterOptions;
            filterOptions.vertexGuides = vertexGuides;
            filterOptions.scale = float(std::max(result.width, result.height)) /
                                  float(std::max(std::max(width, height), 1u));
            // PRISM_TMP: comparison switches.
            filterOptions.split = TmpPreviewSwitch("SPLIT", 0) != 0;
            filterOptions.passes = TmpPreviewSwitch("PASSES", kApproximatePasses);
            filterOptions.directPasses = TmpPreviewSwitch("DIRECT_PASSES", kApproximateDirectPasses);
            filterOptions.indirectPasses = TmpPreviewSwitch("INDIRECT_PASSES", kApproximateIndirectPasses);
            filterOptions.indirectStops = TmpPreviewSwitch("INDIRECT_STOPS", 0) != 0;
            filterOptions.footprintCap = TmpPreviewSwitch("CAP", 0) != 0;
            filterOptions.firefly = TmpPreviewSwitch("FIREFLY", 1) != 0;
            filterOptions.plane = TmpPreviewSwitch("PLANE", 0) != 0;
            filterOptions.placement = TmpPreviewSwitch("PLACEMENT", 0) != 0;
            const bool denoised = approximateDenoiser != 0 &&
                DenoiseApproximatePreview(renderDevice, t.floats.data(), guides.data(),
                                          approximateDenoiser == 2 ? &approximateAlbedo : nullptr, result.width,
                                          result.height, work, filterOptions);
            const bool deviceFiltered =
                !denoised && FilterPreviewOnDevice(renderDevice, t.floats.data(), guides.data(), result.width,
                                                   result.height, work, filterOptions);
            if (!denoised && !deviceFiltered)
                FilterApproximatePreview(t.floats.data(), guides.data(), result.width, result.height, work,
                                         filterOptions);
            result.filterPath = denoised ? (approximateDenoiser == 2 ? "oidn2" : "oidn1")
                                         : (deviceFiltered ? "atrous-gpu" : "atrous");
            filtered = t.floats.data();
        }
        result.filterMilliseconds = 1000.0 * std::chrono::duration<double>(
            std::chrono::steady_clock::now() - filterStart).count();
        // PRISM_TMP: COST_FILTER=1 counts the filter in the preview's cost.
        if (TmpPreviewSwitch("COST_FILTER", 0) != 0) result.traceMilliseconds += result.filterMilliseconds;
        if (std::getenv("PRISM_TMP_FILTER_MS")) std::cerr << "TMPFILTER " << result.width << 'x' << result.height << ' ' << result.filterMilliseconds << '\n'; // PRISM_TMP
    }
    // An approximate preview traced below the view's size is upsampled to
    // it, guided by the view's primary hits (UpsamplePreview), unless the
    // options leave that off (PreviewOptions::guidedUpsample).
    std::vector<float> localUpsampled;
    std::vector<float> &upsampled = scratch ? scratch->upsampled : localUpsampled;
    // PRISM_TMP: UPSCALE=bilinear|guided|lowres picks the upscale
    // (TmpPreviewUpscale; UPSAMPLE=1 is guided) on CPU devices.
    const PreviewUpscale upscale = filter && options.guidedUpsample ? TmpPreviewUpscale() : PreviewUpscale::Bilinear;
    if (upscale != PreviewUpscale::Bilinear && (result.width < width || result.height < height)) {
        auto const upsampleStart = std::chrono::steady_clock::now();
        float const *colour = nullptr;
        for (Target const &t : targets)
            if (output::ColorAov(t.kind) && t.floats.size() >= pixels * 4) { colour = t.floats.data(); break; }
        if (colour && upscale != PreviewUpscale::Guided) {
            upsampled.resize(size_t(width) * height * 4);
            UpscalePreview(upscale, colour, guides.data(), result.width, result.height, width, height,
                           upsampled.data());
            result.upsampled = true;
        } else if (colour) {
            std::vector<device::PrimaryGuide> localViewGuides;
            std::vector<device::PrimaryGuide> &viewGuides = scratch ? scratch->viewGuides : localViewGuides;
            viewGuides.resize(size_t(width) * height);
            upsampled.resize(size_t(width) * height * 4);
            device::PrimaryGuidesRequest guidesRequest;
            guidesRequest.camera = view.rays;
            guidesRequest.width = width;
            guidesRequest.height = height;
            guidesRequest.guides = viewGuides.data();
            renderDevice.RenderPrimaryGuides(scene, guidesRequest);
            auto const guidesEnd = std::chrono::steady_clock::now();
            UpsamplePreview(colour, result.width, result.height, viewGuides.data(), width, height,
                            upsampled.data());
            result.upsampled = true;
            // PRISM_TMP: PRISM_TMP_UPSCALE_TIMING=1 prints each upscale's cost.
            if (char const *timing = std::getenv("PRISM_TMP_UPSCALE_TIMING"); timing && *timing && *timing != '0')
                std::fprintf(stderr, "TMPUPSCALE %d %ux%u guides %.2f total %.2f ms\n", int(upscale), result.width,
                             result.height,
                             1000.0 * std::chrono::duration<double>(guidesEnd - upsampleStart).count(),
                             1000.0 * std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                                                    upsampleStart).count());
        }
        result.upsampleMilliseconds = 1000.0 * std::chrono::duration<double>(
            std::chrono::steady_clock::now() - upsampleStart).count();
    }
    PreviewDelay const &delay = TestPreviewDelay();
    if (delay.trace > 0.0 || delay.tracePerMegapixel > 0.0) {
        const double extra = delay.trace + delay.tracePerMegapixel * static_cast<double>(pixels) * 1e-6;
        SleepMilliseconds(extra);
        result.traceMilliseconds += extra;
    }
    result.traceMilliseconds += setupMilliseconds;
    if (denoise) {
        // The device's denoiser (a GPU device's own, else OIDN on the CPU), at
        // fast quality without the guides' prefilter: a preview has a frame's
        // time. Each colour output shows the denoised RGB and the raw coverage.
        auto const denoiseStart = std::chrono::steady_clock::now();
        std::string error;
        if (auto denoiser = renderDevice.CreateDenoiser(&error)) {
            std::vector<float> localDenoised;
            std::vector<float> &denoised = scratch ? scratch->denoised : localDenoised;
            denoised.resize(pixels * 4);
            device::DenoiseRequest denoiseRequest;
            denoiseRequest.width = result.width;
            denoiseRequest.height = result.height;
            denoiseRequest.color = {denoiseInput.data(), unsigned(kDenoiseFloats)};
            denoiseRequest.albedo = {denoiseInput.data() + 4, unsigned(kDenoiseFloats)};
            denoiseRequest.normal = {denoiseInput.data() + 7, unsigned(kDenoiseFloats)};
            denoiseRequest.output = denoised.data();
            denoiseRequest.outputStride = 4;
            denoiseRequest.settings.quality = device::DenoiseQuality::Fast;
            denoiseRequest.settings.prefilter = false;
            try {
                denoiser->Denoise(denoiseRequest);
                device::LimitDenoisedToCoverage(denoiseInput.data(), kDenoiseFloats, denoised.data(), 4, pixels);
                for (Target &t : targets) {
                    if (!output::ColorAov(t.kind)) continue;
                    tbb::parallel_for(size_t(0), pixels, [&](size_t pixel) {
                        std::copy_n(denoised.data() + pixel * 4, 3, t.floats.data() + pixel * 4);
                    });
                }
                result.denoised = true;
            } catch (std::exception const &) {
                // The raw preview is shown.
            }
        }
        result.denoiseMilliseconds = 1000.0 * std::chrono::duration<double>(
            std::chrono::steady_clock::now() - denoiseStart).count();
        result.traceMilliseconds += result.denoiseMilliseconds;
    }
    auto const publicationStart = std::chrono::steady_clock::now();
    SleepMilliseconds(delay.publication);
    // PRISM_TMP: PRISM_TMP_PREVIEW_LIGHT_UPSCALE=blocks shows the light AOVs'
    // preview pixels as blocks, as the geometric outputs; smooth (the
    // default) magnifies them bilinearly.
    char const *lightUpscale = std::getenv("PRISM_TMP_PREVIEW_LIGHT_UPSCALE");
    const bool smoothLight = !(lightUpscale && std::string_view(lightUpscale) == "blocks");
    for (size_t index : PublicationOrder(targets.size(), [&](size_t i) { return targets[i].kind; })) {
        Target const &t = targets[index];
        if (!t.ints.empty())
            target.PublishPreviewInt(t.output, result.width, result.height, t.ints, t.components, frame);
        else if (result.upsampled && output::ColorAov(t.kind))
            target.PublishPreviewFloat(t.output, width, height, upsampled, 4, frame, true);
        else
            // The colour and the light AOVs magnify bilinearly; the geometric
            // outputs keep each preview pixel's exact value in its block (an
            // interpolated depth or normal across a silhouette is no surface's).
            target.PublishPreviewFloat(t.output, result.width, result.height, t.floats, t.components, frame,
                                       output::ColorAov(t.kind) || (output::LightAov(t.kind) && smoothLight));
    }
    result.publicationMilliseconds = 1000.0 * std::chrono::duration<double>(
        std::chrono::steady_clock::now() - publicationStart).count();
    result.publicationMilliseconds += result.upsampleMilliseconds;
    result.published = true;
    return result;
}

// Advances the device's per-scene preparation for the displayed scene
// without blocking: finishes a completed job and, once no job is running,
// starts the one for the current epoch. Render thread only. True when the
// device is prepared for the scene.
bool ProgressiveEngine::AdvanceDevicePreparation(std::shared_ptr<device::RenderDevice> const &device,
                                                 std::shared_ptr<SceneManager> const &prepared)
{
    uint64_t epoch;
    {
        std::lock_guard lock(m_mutex);
        epoch = m_deviceSceneEpoch;
        if (m_devicePreparedEpoch == epoch) return true;
    }
    if (m_devicePreparation.valid()) {
        // A superseded job still owns the device; it cannot be cancelled.
        if (m_devicePreparation.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return false;
        try {
            m_devicePreparation.get();
        } catch (std::exception const &e) {
            m_renderer->logger().warning("device", std::string("render device preparation failed: ") + e.what());
        } catch (...) {}
        ++devicePreparations;
        std::lock_guard lock(m_mutex);
        epoch = m_deviceSceneEpoch;
        if (m_deviceSceneEpoch == m_devicePreparationEpoch) {
            m_devicePreparedEpoch = m_devicePreparationEpoch;
            return true;
        }
    }
    m_devicePreparationEpoch = epoch;
    m_devicePreparationStart = std::chrono::steady_clock::now();
    {
        std::lock_guard lock(m_mutex);
        m_preparingDevice = device;
    }
    // The job owns the scene (its holder's snapshot), so a published
    // replacement cannot free or edit the scene it is reading.
    m_devicePreparation = std::async(std::launch::async, [this, device, prepared] {
        logging::Bind logBinding(&m_renderer->logger());
        progress::Bind progressBinding(&m_renderer->progress());
        const auto start = std::chrono::steady_clock::now();
        load_profile::Scope profile("device.prepare");
        // Test hook: stretches the preparation to exercise the CPU preview
        // that covers it.
        if (const char *delay = std::getenv("PRISM_TEST_GPU_PREPARATION_DELAY_MS"); delay && *delay)
            std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(delay)));
        device->Prepare(*prepared);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::lock_guard lock(m_mutex);
        m_stats.devicePreparationSeconds = seconds;
    });
    return false;
}

// Runs the device's per-scene preparation as a job and waits for it. Render
// thread only; false if a stop was requested first.
bool ProgressiveEngine::PrepareRenderDevice(std::shared_ptr<device::RenderDevice> const &device,
                                            std::shared_ptr<SceneManager> const &prepared,
                                            ProgressiveTarget const &target)
{
    while (!AdvanceDevicePreparation(device, prepared)) {
        if (m_devicePreparation.valid() && !WaitForDeviceJob(m_devicePreparation, target)) {
            ++devicePreparationsInterrupted;
            return false;
        }
    }
    return true;
}

// Like PrepareRenderDevice, but a GPU device that is still preparing after
// the preview delay yields Preview: the caller renders on m_previewDevice
// and polls AdvanceDevicePreparation to hand over.
ProgressiveEngine::PreparationOutcome ProgressiveEngine::PrepareOrPreview(
    std::shared_ptr<device::RenderDevice> const &device, std::shared_ptr<SceneManager> const &prepared,
    ProgressiveSettings const &settings, ProgressiveTarget const &target)
{
    if (AdvanceDevicePreparation(device, prepared)) return PreparationOutcome::Ready;
    const auto kind = device->Info().kind;
    const int64_t limit = int64_t(settings.gpuPreparationPreviewMaxMiB) << 20;
    const int64_t live = embreeLiveBytes ? embreeLiveBytes->load(std::memory_order_relaxed) : 0;
    // Offline renders (the texture streaming prepass: prism_hydra_render, a
    // batch host's RenderSettings) wait for the GPU instead: a preview hands
    // over at a sample that depends on timing, so its images would differ
    // from run to run.
    const bool eligible = settings.gpuPreparationPreview && !settings.textureStreamingPrepass &&
        (kind == device::DeviceKind::Vulkan || kind == device::DeviceKind::Metal) &&
        (limit <= 0 || live <= limit);
    if (!eligible)
        return PrepareRenderDevice(device, prepared, target) ? PreparationOutcome::Ready
                                                             : PreparationOutcome::Stopped;
    // Fast (cached) preparations never start the CPU preview: the first
    // frame waits a little for the GPU rather than build the CPU device's
    // scene for an image the GPU replaces at once. Once the host interacts
    // (a stop ended that wait, such as a camera move), the user is waiting
    // for an image: the frames after it preview at once.
    const bool interacted = m_previewWaitStoppedEpoch == m_devicePreparationEpoch;
    const auto deadline = m_devicePreparationStart + std::chrono::milliseconds(m_gpuPreviewDelayMs);
    while (!interacted && std::chrono::steady_clock::now() < deadline) {
        if (target.StopRequested()) {
            ++devicePreparationsInterrupted;
            m_previewWaitStoppedEpoch = m_devicePreparationEpoch;
            return PreparationOutcome::Stopped;
        }
        if (AdvanceDevicePreparation(device, prepared)) return PreparationOutcome::Ready;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (AdvanceDevicePreparation(device, prepared)) return PreparationOutcome::Ready;
    if (!m_previewDevice)
        m_previewDevice = device::CreateDevice(device::DevicePreference::Cpu, m_renderer->deviceOptions());
    return PreparationOutcome::Preview;
}

// Marks the CPU preview as the displayed device.
void ProgressiveEngine::BeginGpuPreview()
{
    if (gpuPreviewActive.exchange(true)) return;
    m_renderer->progress().SetDevice(kGpuPreviewDevice);
}

// Restores the GPU's device line after a handover (unless the device
// reported something more specific, such as a CPU fallback).
void ProgressiveEngine::EndGpuPreview(device::RenderDevice const &gpu, device::DevicePreference preference)
{
    if (!gpuPreviewActive.exchange(false)) return;
    if (m_renderer->progress().Read().device == kGpuPreviewDevice)
        m_renderer->progress().SetDevice(DescribeDevice(gpu, preference, {}));
}

} // namespace prism::session
