#pragma once

// The pixel filter of the camera samples: positions are drawn from the filter
// and count for their own pixel with weight 1. Same C++/HLSL subset as types.h.
//
// Blackman-Harris (F. J. Harris, "On the Use of Windows for Harmonic Analysis
// with the Discrete Fourier Transform", 1978), with t = 2 pi x / width:
// f(x) = (a0 + a1 cos t + a2 cos 2t + a3 cos 3t) / (a0 width), |x| <= width / 2

#include "types.h"

// SampleSettings::pixelFilter.
static const uint kPixelFilterBox = 0u; // evenly over the pixel
static const uint kPixelFilterBlackmanHarris = 1u;
// In pixels, both sides together, and the neighbours on each side whose
// filter reaches into a pixel.
static const float kBlackmanHarrisWidth = 3.0f;
static const int kBlackmanHarrisReach = 1;

// f(x), its cosines written as powers of cos t.
inline float blackmanHarris(float x)
{
    const float c = cos(x * (2.0f * kPi / kBlackmanHarrisWidth));
    return (0.21747f + c * (0.45325f + c * (0.28256f + c * 0.04672f))) / (0.35875f * kBlackmanHarrisWidth);
}

// The inverse of f's integral at u, fitted with a polynomial in the fourth root
// of the share beyond |x|: it grows with u, and its density is f to 0.0002 of the
// peak.
inline float sampleBlackmanHarris(float u)
{
    const float s = sqrt(sqrt(2.0f * min(u, 1.0f - u)));
    const float p = 0.5f + s * (0.245058417f + s * (-2.63020563f + s * (10.8291855f + s * (-22.6936569f +
                    s * (27.0991421f + s * (-17.2953148f + s * 4.66318703f))))));
    const float x = (1.0f - s) * p * kBlackmanHarrisWidth;
    return u < 0.5f ? -x : x;
}

// Where the camera sample of pixel `x` (a column or a row) lies on the film.
inline float pixelSamplePosition(uint pixelFilter, uint x, float u)
{
    if (pixelFilter == kPixelFilterBlackmanHarris) return float(x) + 0.5f + sampleBlackmanHarris(u);
    return float(x) + u;
}

// For light that arrives at a film position: one of the pixels whose camera
// samples lie there, picked by their densities f(position - centre), and the
// sum of these, which is near 1. The centre may lie outside the image.
struct FilteredPixel {
    float centre;
    float weight;
};

inline FilteredPixel pickFilteredPixel(float position, float u)
{
    const float middle = floor(position) + 0.5f;
    FilteredPixel r;
    r.centre = middle;
    r.weight = 0.0f;
    for (int k = -kBlackmanHarrisReach; k <= kBlackmanHarrisReach; ++k) {
        const float centre = middle + float(k);
        const float f = blackmanHarris(position - centre);
        r.weight += f;
        // Kept with probability share; what is left of u stays uniform.
        const float share = f / r.weight;
        if (u < share) {
            r.centre = centre;
            u = u / share;
        } else {
            u = (u - share) / (1.0f - share);
        }
    }
    return r;
}
