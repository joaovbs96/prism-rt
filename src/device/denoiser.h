#pragma once

// Denoising (docs/denoising.md): Intel Open Image Denoise's RT filter on the
// path-traced colour, guided by the denoising albedo and normal that the path
// tracer gathers with it (LightAovPixel::albedo, ::normal).
//
// A render device hands out its denoiser (RenderDevice::CreateDenoiser) and
// can denoise its own whole-image render (ImageRequest::denoise), so callers
// never pick a backend:
//   CPU device     OIDN's CPU device on host images (this file);
//   Vulkan         vk_oidn, OIDN's network as Vulkan compute, on the device's
//                  queue and buffers the denoiser holds
//                  (vulkan/vulkan_denoiser.h); the CPU denoiser on host copies
//                  when vk_oidn cannot run on the GPU;
//   Metal          OIDN's Metal device on the device's queue and MTLBuffers
//                  the denoiser shares with it (metal/metal_denoiser.h); the
//                  CPU denoiser on host copies when OIDN has no Metal device.
// Every backend runs the same network weights (OIDN 2.5.1's).

#include "core/internal_export.h"
#include "prism/settings.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace prism::device {

// The quality modes and settings are public (include/prism/settings.h).
using prism::DenoiseQuality;
using prism::DenoiseSettings;

PRISM_INTERNAL_API const char* ToString(DenoiseQuality quality);
PRISM_INTERNAL_API bool ParseDenoiseQuality(std::string_view text, DenoiseQuality* quality);

// DenoiseSettings::memoryBudgetMiB as OIDN's filter parameter maxMemoryMB, on the
// CPU and the Metal device. OIDN splits larger images into overlapping tiles;
// the overlap covers all a pixel depends on, so the image stays the same.
// Without a limit (-1) OIDN splits only images of more than 2160 x 2160 pixels.
PRISM_INTERNAL_API int OidnMaxMemoryMB(DenoiseSettings const& settings);

// The images of one denoise on the host: width x height pixels, top row
// first, `stride` floats per pixel of which the first three are used (RGB,
// or the normal's XYZ). The albedo and normal may be null (not used).
struct HostImage {
    const float* pixels = nullptr;
    unsigned stride = 3;
};

struct DenoiseRequest {
    unsigned width = 0, height = 0;
    HostImage color, albedo, normal;
    // May be the colour's storage (in place). Only the first three floats of
    // each pixel are written.
    float* output = nullptr;
    unsigned outputStride = 3;
    DenoiseSettings settings;
    // Set (from any thread) to stop the denoise early: Denoise then throws
    // DenoiseCancelled and the output is unspecified. The CPU denoiser polls
    // it between its tiles; the Vulkan denoiser before its work and between
    // the guides' networks and the colour's; the Metal denoiser finishes
    // what it submitted (the CPU fallbacks poll it).
    std::atomic<bool> const* cancel = nullptr;
};

// A denoise stopped through DenoiseRequest::cancel.
class PRISM_INTERNAL_API DenoiseCancelled : public std::runtime_error {
public:
    DenoiseCancelled() : std::runtime_error("denoise cancelled") {}
};

// The denoisers filter the premultiplied RGB only and the coverage alpha is
// kept, so the filter spreads colour into pixels the alpha leaves (partly)
// transparent. Bounds each denoised pixel whose alpha is below 1 by the
// larger of its alpha (the most a premultiplied display colour holds) and
// its own noisy RGB (brighter, high-dynamic-range values seen there): an
// empty pixel stays black and a partly covered one gains no colour beyond
// what it held. Opaque pixels are left exactly as denoised. `noisy` holds
// the noisy RGB (`noisyStride` floats per pixel), `alpha` the coverage
// (`alphaStride`), `denoised` the denoised RGB (`denoisedStride`).
inline void LimitDenoisedToCoverage(float const* noisy, size_t noisyStride, float const* alpha, size_t alphaStride,
                                    float* denoised, size_t denoisedStride, size_t pixels)
{
    for (size_t p = 0; p < pixels; ++p) {
        const float a = alpha[p * alphaStride];
        if (!(a < 1.0f)) continue;
        float const* in = noisy + p * noisyStride;
        const float limit = std::max({a, in[0], in[1], in[2], 0.0f});
        float* out = denoised + p * denoisedStride;
        for (int c = 0; c < 3; ++c) out[c] = std::min(out[c], limit);
    }
}

// The same for noisy RGBA pixels (the alpha the fourth float).
inline void LimitDenoisedToCoverage(float const* noisy, size_t noisyStride, float* denoised, size_t denoisedStride,
                                    size_t pixels)
{
    LimitDenoisedToCoverage(noisy, noisyStride, noisy + 3, noisyStride, denoised, denoisedStride, pixels);
}

class Denoiser {
public:
    virtual ~Denoiser() = default;
    // The backend, e.g. "OIDN 2.5.1 CPU".
    virtual std::string Name() const = 0;
    // Denoises host images. Calls may come from any thread and are
    // serialized. Throws std::runtime_error when the backend fails.
    virtual void Denoise(DenoiseRequest const& request) = 0;
    // The filters kept for the next call (OIDN's Metal device; 0: not counted).
    virtual size_t HeldFilters() const { return 0; }
};

// Denoises the coverage of an image with shadow catchers, whose shadows are in
// it: `coverage` in place, `stride` floats apart, with the image size,
// settings and cancel flag of `request`. Pixels covered in every sample stay
// covered, and what is next to nothing where no sample saw a shadow goes.
PRISM_INTERNAL_API void DenoiseCoverage(Denoiser& denoiser, DenoiseRequest request, float* coverage, size_t stride);

// The same for what gets through glass to a transparent background (`through`, three
// floats per pixel, in place). All samples of a pixel on glass may be reflections by
// chance: only a pixel among others covered in every sample stays covered.
PRISM_INTERNAL_API void DenoiseThrough(Denoiser& denoiser, DenoiseRequest request, float* through);

// LimitDenoisedToCoverage for a transparent background: the reflections on
// glass lie over a low coverage, and a pixel's own noisy values would cut
// holes in them. Bounds the denoised RGB by the denoised coverage (`alpha`)
// times the brightest noisy colour per unit of `noisyAlpha` around the pixel.
PRISM_INTERNAL_API void LimitDenoisedOverBackground(float const* noisy, size_t noisyStride, float const* noisyAlpha,
                                                    size_t noisyAlphaStride, float const* alpha, size_t alphaStride,
                                                    float* denoised, size_t denoisedStride, unsigned width,
                                                    unsigned height);

// True when this build has a denoiser (PRISM_ENABLE_OIDN) and its library
// loads (Windows: OIDN is delay-loaded, so this loads it; macOS: it is weakly
// linked, so this tells whether the process found it).
PRISM_INTERNAL_API bool DenoisingAvailable();

// True when this build has a denoiser that runs on that kind of GPU device
// (vk_oidn for Vulkan, OIDN's Metal device). Without one the device's images
// are denoised on the CPU; with one, only when it fails or is turned off.
PRISM_INTERNAL_API bool HasGpuDenoiser(DeviceKind kind);

// OIDN's CPU device, created once per process and shared (its threads come
// from the process's oneTBB). Null with the reason in *error when the build
// has no OIDN or the device cannot be created.
PRISM_INTERNAL_API std::shared_ptr<Denoiser> SharedCpuDenoiser(std::string* error = nullptr);

} // namespace prism::device
