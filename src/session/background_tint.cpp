#include "background_tint.h"

#include <vector>

namespace prism::session {

void TintDenoised(device::Denoiser* denoiser, device::DenoiseRequest const& request, float const* noisy,
                  size_t noisyStride, float const* through, float light, float* denoised, size_t denoisedStride,
                  float* alpha, size_t alphaStride)
{
    const size_t pixels = size_t(request.width) * request.height;
    auto tintOf = [&](float const* values, size_t p) {
        BackgroundTint tint = TintOf(Color3(values[3 * p], values[3 * p + 1], values[3 * p + 2]), light);
        tint.alpha = std::clamp(tint.alpha, 0.0f, 1.0f);
        return tint;
    };
    std::vector<float> smooth(through, through + 3 * pixels), noisyAlpha(pixels);
    if (denoiser) device::DenoiseThrough(*denoiser, request, smooth.data());
    for (size_t p = 0; p < pixels; ++p) {
        noisyAlpha[p] = tintOf(through, p).alpha;
        alpha[p * alphaStride] = tintOf(smooth.data(), p).alpha;
    }
    device::LimitDenoisedOverBackground(noisy, noisyStride, noisyAlpha.data(), 1, alpha, alphaStride, denoised,
                                        denoisedStride, request.width, request.height);
    for (size_t p = 0; p < pixels; ++p) {
        const Color3 color = tintOf(smooth.data(), p).color;
        for (int c = 0; c < 3; ++c) denoised[p * denoisedStride + c] += color[c];
    }
}

} // namespace prism::session
