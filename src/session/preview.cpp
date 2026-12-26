// The progressive loop's previews: the low-resolution preview render, and
// the device preparation with the CPU preview that covers a GPU device's.

#include "preview.h"

#include "background_tint.h"
#include "denoise_worker.h"
#include "progressive_engine.h"

#include "camera/camera_ray_diagnostics.h"
#include "core/exit_guard.h"
#include "core/frame_timeline.h"
#include "core/load_profile.h"
#include "core/progress.h"
#include "core/render_profile.h"
#include "device/pixel_center_hit.h"
#include "renderer/renderer_context.h"
#include "scene/scene_manager.h"

#include <tbb/blocked_range2d.h>
#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>

#if defined(_M_X64) || defined(__x86_64__)
#include <xmmintrin.h>
#endif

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

// The guides' part of a tap's weight between the centre p and q: the normal
// (none matches only none), cos^8, soft enough that a curved silhouette's
// pixels find neighbours, and the difference of the distances relative to
// p's, which tells an object from what lies behind it: its term is added to
// `exponent` (`step`: the pass's, 1 / (0.02 step)).
inline float GuideTerm(ApproximateFilterGuide const &gp, float step, ApproximateFilterGuide const &gq,
                       float &exponent)
{
    if (gp.none | gq.none) return (gp.none & gq.none) ? 1.0f : 0.0f;
    float weight = Cos8(gp.normal, gq.normal);
    exponent += Flush(std::abs(Flush(gp.distance - gq.distance)) /
                      (Flush(std::max(gp.distance, 1e-6f) / step) + 1e-6f));
    return weight;
}

// The a-trous passes of the approximate preview (FilterApproximatePreview): RGB
// with 4 floats per pixel in `value` (the 4th takes the variance), filtered
// by kApproximatePasses a-trous passes; the result is returned in the same
// layout. Luminance differences against the local noise weigh too (shadow
// edges).
void FilterApproximateComponent(std::vector<float> &value, std::vector<float> &other,
                                ApproximateFilterGuide const *guides, int w, int h)
{
    const size_t count = size_t(w) * h;
    auto luminance = [](float const *c) {
        return Flush(Flush(Flush(0.2126f * c[0]) + Flush(0.7152f * c[1])) + Flush(0.0722f * c[2]));
    };
    other.resize(count * 4);
    // The noise: the luminance variance over each pixel's 3x3 neighbours, of
    // the differences to its own: their squares keep it on bright, even areas.
    tbb::parallel_for(0, h, [&](int y) {
        const SubnormalFlush flush;
        for (int x = 0; x < w; ++x) {
            const float centre = luminance(value.data() + (size_t(y) * w + x) * 4);
            float sum = 0.0f, squares = 0.0f;
            int n = 0;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    const int sx = x + dx, sy = y + dy;
                    if (sx < 0 || sy < 0 || sx >= w || sy >= h) continue;
                    const float l = Flush(luminance(value.data() + (size_t(sy) * w + sx) * 4) - centre);
                    sum = Flush(sum + l);
                    squares += Flush(l * l);
                    ++n;
                }
            const float mean = Flush(std::abs(sum) / float(n));
            other[(size_t(y) * w + x) * 4 + 3] =
                std::max(0.0f, Flush(Flush(squares / float(n)) - Flush(mean * mean)));
        }
    });
    tbb::parallel_for(size_t(0), count, [&](size_t i) { value[i * 4 + 3] = other[i * 4 + 3]; });
    static constexpr float kKernel[5] = {1.0f / 16.0f, 1.0f / 4.0f, 3.0f / 8.0f, 1.0f / 4.0f, 1.0f / 16.0f};
    static constexpr float kLuminanceSigma = 4.0f;
    for (int pass = 0; pass < kApproximatePasses; ++pass) {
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
                const float stop =
                    Flush(1.0f / Flush(Flush(kLuminanceSigma * Flush(std::sqrt(cp[3]))) + 1e-4f));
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
                        const float g = GuideTerm(gp, stepScale, guides[q], exponent);
                        if (g <= 0.0f) continue;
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

// The guides as the weights read them (unit normals).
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
    });
}

} // namespace

void FilterApproximatePreview(float *colour, ApproximateGuidePixel const *guides, unsigned width, unsigned height,
                              ApproximateFilterScratch &scratch)
{
    if (width == 0 || height == 0) return;
    const size_t count = static_cast<size_t>(width) * height;
    std::vector<float> &value = scratch.value, &work = scratch.work;
    value.resize(count * 4);
    tbb::parallel_for(size_t(0), count, [&](size_t i) {
        for (int c = 0; c < 3; ++c)
            value[i * 4 + c] = std::isfinite(colour[i * 4 + c]) ? std::max(FlushBits(colour[i * 4 + c]), 0.0f) : 0.0f;
    });
    const int w = int(width), h = int(height);
    // A firefly (a pixel far above its neighbours' mean) is brought down to a
    // multiple of that mean.
    auto luminance = [&](size_t i) {
        static constexpr float kWeights[3] = {0.2126f, 0.7152f, 0.0722f};
        float l = 0.0f;
        for (int c = 0; c < 3; ++c) l = Flush(l + Flush(kWeights[c] * Flush(value[i * 4 + c])));
        return l;
    };
    work.resize(count);
    tbb::parallel_for(0, h, [&](int y) {
        const SubnormalFlush flush;
        for (int x = 0; x < w; ++x) {
            float sum = 0.0f;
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
            const float limit = n > 0 ? Flush(Flush(8.0f * Flush(sum / float(n))) + 1e-3f) : l;
            work[i] = l > limit ? Flush(limit / l) : 1.0f;
        }
    });
    tbb::parallel_for(size_t(0), count, [&](size_t i) {
        for (int c = 0; c < 3; ++c) value[i * 4 + c] = FlushBits(value[i * 4 + c] * work[i]);
    });
    PrepareFilterGuides(guides, count, scratch.guides);
    FilterApproximateComponent(value, work, scratch.guides.data(), w, h);
    tbb::parallel_for(size_t(0), count, [&](size_t i) {
        for (int c = 0; c < 3; ++c) colour[i * 4 + c] = FlushBits(value[i * 4 + c]);
    });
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

static_assert(sizeof(ApproximateGuidePixel) == 16, "the device filters read the guides as 4 words");

// The approximate preview's a-trous filter on the render device
// (RenderDevice::FilterPreview), which gives the host filter's values bit for
// bit; false when the device has none, and the host filters.
static bool FilterPreviewOnDevice(device::RenderDevice &renderDevice, float *colour,
                                  ApproximateGuidePixel const *guides, unsigned width, unsigned height)
{
    device::PreviewFilterRequest request;
    request.colour = colour;
    request.guides = guides;
    request.width = width;
    request.height = height;
    request.passes = kApproximatePasses;
    request.wait = false;
    return renderDevice.FilterPreview(request);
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
    bool needPrimary = false, needMaterial = false, needLight = false;
    device::CardPreview card;
    const bool onCard = options.approximate && options.card && renderDevice.KeepsPreviews() &&
                        target.PrepareCardPreview(card);
    const size_t pixels = static_cast<size_t>(result.width) * result.height;
    // Storage from the previous preview (its capacity; the values are reset).
    if (scratch && scratch->floats.size() < outputs.size()) scratch->floats.resize(outputs.size());
    if (scratch && scratch->ints.size() < outputs.size()) scratch->ints.resize(outputs.size());
    auto floatsOf = [&](size_t index, size_t count) {
        std::vector<float> v;
        if (onCard) return v;
        if (scratch) v.swap(scratch->floats[index]);
        v.assign(count, 0.0f);
        return v;
    };
    auto intsOf = [&](size_t index, size_t count) {
        std::vector<int> v;
        if (onCard) return v;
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
        } else if (t.kind == AovKind::Material) {
            t.components = 3; t.floats = floatsOf(index, pixels * 3);
            needMaterial = true;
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
    // (FilterApproximatePreview), guided by its primary hits.
    const bool denoise = options.denoise && hasColor && !options.approximate;
    if (denoise) denoiseInput.assign(pixels * kDenoiseFloats, 0.0f);
    const bool filter = options.approximate && hasColor;
    std::vector<ApproximateGuidePixel> localGuides;
    std::vector<ApproximateGuidePixel> &guides = scratch ? scratch->guides : localGuides;
    if (filter && !onCard) guides.assign(pixels, ApproximateGuidePixel{});
    // Glass before a transparent background (background_tint.h).
    const bool glass = (hasColor || needLight) && scene.transparentBackground();
    std::vector<Color3> through(glass && denoise ? pixels : 0);
    float backgroundLight = 0.0f;
    result.tracedPixels = pixels;
    result.boundAovCount = targets.size();
    if (!onCard)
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
    request.shading.pixelFilter = settings.pixelFilter;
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
    // preview stops at once (the next, at most 96 pixels on the CPU, follows),
    // on a GPU only if it is slow.
    if (!options.direct) request.stopRequested = [&target] { return target.StopRequested(); };
    request.traceMilliseconds = &result.traceMilliseconds;
    request.writePixel = [&](unsigned int px, unsigned int py, Color3 const &color, float coverage,
                             RayHit const *primary) {
        coverage = std::clamp(coverage, 0.0f, 1.0f); // shadow catchers: one sample's shadow may leave [0, 1]
        const size_t pixel = (static_cast<size_t>(result.height - 1 - py) * result.width + px);
        if (filter && primary && primary->geomid != RTC_INVALID_GEOMETRY_ID) {
            ApproximateGuidePixel &dst = guides[pixel];
            dst.normal[0] = primary->n.x(); dst.normal[1] = primary->n.y(); dst.normal[2] = primary->n.z();
            dst.distance = primary->t;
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
            if (!primary || output::LightAov(t.kind) || t.kind == AovKind::Material) continue;
            target.ResolvePrimary(t.output, t.kind, *primary,
                t.floats.empty() ? nullptr : t.floats.data() + pixel * t.components,
                t.ints.empty() ? nullptr : t.ints.data() + pixel);
        }
    };
    if (needLight || denoise)
        request.writeLightAovs = [&](unsigned int px, unsigned int py, device::LightAovPixel const &aovs) {
            const size_t pixel = (static_cast<size_t>(result.height - 1 - py) * result.width + px);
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
    if (glass) {
        request.backgroundLight = &backgroundLight;
        request.writeThrough = [&](unsigned int px, unsigned int py, Color3 const &value) {
            const size_t pixel = (static_cast<size_t>(result.height - 1 - py) * result.width + px);
            if (denoise) through[pixel] = value;
            const BackgroundTint tint = TintOf(value, backgroundLight);
            for (Target &t : targets) {
                if (!output::ColorAov(t.kind) && t.kind != AovKind::Specular) continue;
                float *dst = t.floats.data() + pixel * t.components;
                for (int c = 0; c < 3; ++c) dst[c] += tint.color[c];
                if (t.components == 4) dst[3] = std::clamp(tint.alpha, 0.0f, 1.0f);
            }
        };
    }
    if (onCard) {
        card.filterPasses = kApproximatePasses;
        request.card = &card;
    }
    frame_timeline::Scope traceSpan(frame_timeline::Event::Trace);
    const bool traced = renderDevice.RenderPreview(scene, request);
    if (!traced && card.refused) {
        target.CardPreviewRefused(card.reason);
        PreviewOptions host = options;
        host.card = false;
        return RenderPreview(scene, view, settings, previewMaxDimension, outputs, target, frame, colorTracedPixels,
                             renderDevice, host, scratch);
    }
    if (!traced) return result;
    traceSpan.Finish();
    // Materials read more of a hit than a GPU's preview hands back: their
    // values take the hits of the host's scene, as in every device's passes,
    // at the pixels the devices' previews take.
    if (needMaterial) {
        const auto start = std::chrono::steady_clock::now();
        const bool culling = scene.cullsBackFaces();
        tbb::parallel_for(0u, result.height, [&](unsigned int py) {
            const unsigned int y = std::min(height - 1,
                static_cast<unsigned int>((static_cast<uint64_t>(2 * py + 1) * height) / (2 * result.height)));
            for (unsigned int px = 0; px < result.width; ++px) {
                const unsigned int x = std::min(width - 1,
                    static_cast<unsigned int>((static_cast<uint64_t>(2 * px + 1) * width) / (2 * result.width)));
                const RayHit hit = device::PixelCenterHit(scene, view.rays, x, y, width, height, culling);
                const size_t pixel = static_cast<size_t>(result.height - 1 - py) * result.width + px;
                for (Target &t : targets)
                    if (t.kind == AovKind::Material)
                        target.ResolvePrimary(t.output, t.kind, hit, t.floats.data() + pixel * 3, nullptr);
            }
        });
        result.traceMilliseconds += std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
    }
    if (filter && !onCard) {
        const frame_timeline::Scope filterSpan(frame_timeline::Event::Filter);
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
            if (!FilterPreviewOnDevice(renderDevice, t.floats.data(), guides.data(), result.width, result.height))
                FilterApproximatePreview(t.floats.data(), guides.data(), result.width, result.height, work);
            filtered = t.floats.data();
        }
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
        // time. Each colour output shows the denoised RGB and the raw coverage
        // (glass before a transparent background: the denoised alpha).
        auto const denoiseStart = std::chrono::steady_clock::now();
        const frame_timeline::Scope denoiseSpan(frame_timeline::Event::Denoise);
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
                if (glass)
                    TintDenoised(denoiser.get(), denoiseRequest, denoiseInput.data(), kDenoiseFloats, &through[0][0],
                                 backgroundLight, denoised.data(), 4, denoised.data() + 3, 4);
                else
                    device::LimitDenoisedToCoverage(denoiseInput.data(), kDenoiseFloats, denoised.data(), 4, pixels);
                for (Target &t : targets) {
                    if (!output::ColorAov(t.kind)) continue;
                    tbb::parallel_for(size_t(0), pixels, [&](size_t pixel) {
                        std::copy_n(denoised.data() + pixel * 4, glass ? 4 : 3, t.floats.data() + pixel * 4);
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
    const frame_timeline::Scope publishSpan(frame_timeline::Event::Publish, result.publishedBytes);
    SleepMilliseconds(delay.publication);
    if (onCard) target.PublishCardPreview(card.picture, frame);
    for (size_t index : PublicationOrder(onCard ? 0 : targets.size(), [&](size_t i) { return targets[i].kind; })) {
        Target const &t = targets[index];
        if (!t.ints.empty())
            target.PublishPreviewInt(t.output, result.width, result.height, t.ints, t.components, frame);
        else
            // The colour and the light AOVs magnify bilinearly; the geometric
            // outputs keep each preview pixel's exact value in its block (an
            // interpolated depth or normal across a silhouette is no surface's).
            target.PublishPreviewFloat(t.output, result.width, result.height, t.floats, t.components, frame,
                                       output::ColorAov(t.kind) || output::LightAov(t.kind));
    }
    result.publicationMilliseconds = 1000.0 * std::chrono::duration<double>(
        std::chrono::steady_clock::now() - publicationStart).count();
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
    m_devicePreparation = std::async(std::launch::async, [this, device, prepared,
                                                          work = exit_guard::Work(exit_guard::Hosted())]() mutable {
        const exit_guard::Work running = std::move(work);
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
