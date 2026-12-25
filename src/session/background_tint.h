#pragma once

// Glass before a transparent background: the alpha follows the channel that lets the least
// through, and a neutral light (LightTable::backgroundLight) gives the others their colour.

#include "core/math_types.h"
#include "device/denoiser.h"

#include <algorithm>

namespace prism::session {

struct BackgroundTint {
    Color3 color;       // to add to the premultiplied colour
    float alpha = 1.0f; // of noisy values it may leave [0, 1]
};

// Of a pixel's mean `through`: the alpha of a mean is not the mean of alphas.
inline BackgroundTint TintOf(Color3 const& through, float light)
{
    const float least = std::min({through.x(), through.y(), through.z()});
    return {light * (through - Color3(least)), 1.0f - least};
}

// Tints the denoised RGB of an image and sets its alpha, both from the denoised `through` (three
// floats per pixel; as it is if `denoiser` is null). `noisy`: the untinted colour. Strides in floats.
void TintDenoised(device::Denoiser* denoiser, device::DenoiseRequest const& request, float const* noisy,
                  size_t noisyStride, float const* through, float light, float* denoised, size_t denoisedStride,
                  float* alpha, size_t alphaStride);

} // namespace prism::session
