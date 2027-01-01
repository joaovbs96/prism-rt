#pragma once

// The part of an image a pixel covers, for lookups with the sampler's
// anisotropic filter. Same C++/HLSL subset as types.h.

#include "types.h"

// Samplers take at most this many probes along the footprint's long side.
static const float kMaxTextureProbes = 16.0f;

// The squared long and short side of the ellipse with the gradients `x` and
// `y`, in texels.
inline float2 textureFootprint(float2 x, float2 y)
{
    const float a = dot(x, x);
    const float b = 2.0f * dot(x, y);
    const float c = dot(y, y);
    const float major2 = 0.5f * (a + c + sqrt((a - c) * (a - c) + b * b));
    const float area = x.x * y.y - x.y * y.x;
    return float2(major2, major2 > 0.0f ? area * area / major2 : 0.0f);
}

// The finest level a lookup may read: the one whose texels are as wide as the
// footprint's short side, or as a sixteenth of its long side, as in the CPU's
// filter. Without this bound the hardware, which rounds its number of probes
// along the long side up, reads up to one level finer.
inline float textureMinLevel(float2 x, float2 y)
{
    const float2 sides = textureFootprint(x, y);
    const float minor2 = max(sides.y, sides.x / (kMaxTextureProbes * kMaxTextureProbes));
    return 0.5f * log2(max(minor2, 1.0f));
}

// Gradients for samplers that take no finest level: the same ellipse with a long
// side of a whole number of short sides, the number of probes such samplers then
// take without rounding it up. Its short side is widened or its long side
// lengthened, whichever changes it less (by a factor of at most the square root
// of 2). `probes` below 2: one probe at `level` covers the footprint.
struct TextureProbes {
    float2 x;     // along the long side, in texels
    float2 y;     // along the short side
    float probes; // 0: the gradients given are read no finer than the bound
    float level;
};

inline TextureProbes textureProbes(float2 x, float2 y, float minLevel)
{
    TextureProbes result;
    result.x = x;
    result.y = y;
    result.probes = 0.0f;
    result.level = 0.0f;
    if (minLevel <= 0.0f) return result; // the finest level is the bound
    float major = sqrt(textureFootprint(x, y).x);
    const float width = exp2(minLevel);
    // The factors take up the rounding here and in the sampler.
    const float ratio = min(major / width * 1.0001f, kMaxTextureProbes);
    const float fewer = floor(ratio);
    const bool more = ratio * ratio > fewer * (fewer + 1.0f);
    result.probes = more ? fewer + 1.0f : fewer;
    result.level = max(log2(major), minLevel);
    if (result.probes < 2.0f) return result;
    major = max(major, result.probes * width);
    const float minor = major / result.probes * 1.0002f;
    const float a = dot(x, x);
    const float b = 2.0f * dot(x, y);
    const float c = dot(y, y);
    // The combination cos x + sin y of the gradients that is longest.
    const float angle = 0.5f * atan2(b, a - c);
    const float s = sin(angle);
    const float t = cos(angle);
    const float2 along = float2(t * x.x + s * y.x, t * x.y + s * y.y);
    const float scale = 1.0f / sqrt(dot(along, along));
    result.x = float2(along.x * scale * major, along.y * scale * major);
    result.y = float2(-along.y * scale * minor, along.x * scale * minor);
    return result;
}
