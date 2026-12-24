// The mip chain of a GPU texture copy (BuildMipChain), the half-float
// conversions and the float texel statistics.
#include "gpu_file.h"
#include "mip_filter.h"
#include "texture_writer.h"

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <tbb/parallel_reduce.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace prism::gpu_texture {
namespace {

inline float Decode(Component c, uint8_t const *texel)
{
    switch (c) {
    // UNORM texels filter in their integer domain, so ties round exactly.
    case Component::Unorm8: return float(*texel);
    case Component::Unorm16: {
        uint16_t v;
        std::memcpy(&v, texel, 2);
        return float(v);
    }
    case Component::Float16: {
        uint16_t v;
        std::memcpy(&v, texel, 2);
        return HalfToFloat(v);
    }
    default: {
        float v;
        std::memcpy(&v, texel, 4);
        return v;
    }
    }
}

inline void Encode(Component c, float v, float threshold, uint8_t *texel)
{
    switch (c) {
    case Component::Unorm8: *texel = uint8_t(RoundDithered(std::clamp(v, 0.0f, 255.0f), threshold)); break;
    case Component::Unorm16: {
        const uint16_t u = uint16_t(RoundDithered(std::clamp(v, 0.0f, 65535.0f), threshold));
        std::memcpy(texel, &u, 2);
        break;
    }
    case Component::Float16: {
        const uint16_t h = FloatToHalf(v);
        std::memcpy(texel, &h, 2);
        break;
    }
    default: std::memcpy(texel, &v, 4);
    }
}

// The levels below level 0 of `payload`: the CPU's, weighted by the alpha.
void WriteAlphaWeightedLevels(Header const &h, Component component, uint8_t *payload)
{
    const uint32_t channels = h.channels, componentBytes = ComponentBytes(component);
    std::vector<texture_writer::Level> levels(1);
    levels[0].width = int(h.width);
    levels[0].height = int(h.height);
    levels[0].pixels.resize(size_t(h.width) * h.height * channels);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, levels[0].pixels.size(), 4096),
        [&](tbb::blocked_range<size_t> const &r) {
            for (size_t i = r.begin(); i != r.end(); ++i)
                levels[0].pixels[i] = Decode(component, payload + i * componentBytes);
        });
    texture_writer::BuildMipChain(levels, int(channels), true);
    for (uint32_t l = 1; l < h.levelCount; ++l) {
        Level const &level = h.levels[l];
        float const *texels = levels[l].pixels.data();
        uint8_t *out = payload + level.offset;
        tbb::parallel_for(tbb::blocked_range<uint32_t>(0, level.height, 16),
            [&](tbb::blocked_range<uint32_t> const &rows) {
                for (uint32_t y = rows.begin(); y != rows.end(); ++y)
                    for (uint32_t x = 0; x < level.width; ++x)
                        for (uint32_t c = 0; c < channels; ++c) {
                            const size_t i = (size_t(y) * level.width + x) * channels + c;
                            Encode(component, texels[i], DitherThreshold(x, y), out + i * componentBytes);
                        }
            });
    }
}

} // namespace

std::vector<uint8_t> BuildMipChain(void const *level0, uint32_t width, uint32_t height, uint32_t channels,
                                   Component component, bool alphaWeighted)
{
    const Header h = MakeHeader(width, height, channels, component, 0, 0.0f, 0);
    std::vector<uint8_t> payload(size_t(h.payloadBytes));
    if (h.levels[0].bytes) std::memcpy(payload.data(), level0, size_t(h.levels[0].bytes));
    if (alphaWeighted && mip_filter::AlphaChannel(int(channels)) >= 0) {
        WriteAlphaWeightedLevels(h, component, payload.data());
        return payload;
    }
    const uint32_t componentBytes = ComponentBytes(component);
    const uint32_t texelBytes = channels * componentBytes;
    // Levels are filtered from the unrounded float level above them, as the
    // CPU's float levels are: rounding every level before filtering the next
    // rounds ties up each time (the mean of the coarse integer levels drifts
    // brighter) and compounds half's rounding. Only the stored texels are
    // rounded. Float32 levels are stored unrounded.
    const bool unrounded = component != Component::Float32;
    std::vector<float> previous, current;
    if (unrounded && h.levelCount > 1) {
        const size_t count = size_t(h.levels[0].width) * h.levels[0].height * channels;
        previous.resize(count);
        uint8_t const *base = payload.data();
        tbb::parallel_for(tbb::blocked_range<size_t>(0, count, 4096), [&](tbb::blocked_range<size_t> const &r) {
            for (size_t i = r.begin(); i != r.end(); ++i) previous[i] = Decode(component, base + i * componentBytes);
        });
    }
    for (uint32_t l = 1; l < h.levelCount; ++l) {
        Level const &src = h.levels[l - 1];
        Level const &dst = h.levels[l];
        const auto columns = mip_filter::Spans(src.width, dst.width), lines = mip_filter::Spans(src.height, dst.height);
        uint8_t const *in = payload.data() + src.offset;
        uint8_t *out = payload.data() + dst.offset;
        const bool keep = unrounded && l + 1 < h.levelCount;
        if (keep) current.resize(size_t(dst.width) * dst.height * channels);
        tbb::parallel_for(tbb::blocked_range<uint32_t>(0, dst.height, 16),
            [&](tbb::blocked_range<uint32_t> const &rows) {
                auto fetch = [&](size_t row, size_t column, uint32_t c) {
                    return unrounded ? previous[(row * src.width + column) * channels + c]
                                   : Decode(component, in + (row * src.width + column) * texelBytes + c * componentBytes);
                };
                for (uint32_t y = rows.begin(); y != rows.end(); ++y) {
                    for (uint32_t x = 0; x < dst.width; ++x) {
                        const float threshold = DitherThreshold(x, y);
                        for (uint32_t c = 0; c < channels; ++c) {
                            const float value = mip_filter::Average(
                                lines[y], columns[x],
                                [&](uint32_t row, uint32_t column) { return fetch(row, column, c); });
                            const size_t texel = size_t(y) * dst.width + x;
                            if (keep) current[texel * channels + c] = value;
                            Encode(component, value, threshold, out + texel * texelBytes + c * componentBytes);
                        }
                    }
                }
            });
        if (keep) previous.swap(current);
    }
    return payload;
}


uint16_t FloatToHalf(float value)
{
    uint32_t bits;
    std::memcpy(&bits, &value, 4);
    const uint32_t sign = (bits >> 16) & 0x8000u;
    const uint32_t exponent = (bits >> 23) & 0xFFu;
    uint32_t mantissa = bits & 0x7FFFFFu;
    if (exponent == 0xFFu) return uint16_t(sign | 0x7C00u | (mantissa ? 0x200u : 0u));
    const int halfExponent = int(exponent) - 127 + 15;
    if (halfExponent >= 31) return uint16_t(sign | 0x7C00u);
    if (halfExponent <= 0) {
        if (halfExponent < -10) return uint16_t(sign);
        mantissa |= 0x800000u;
        const int shift = 14 - halfExponent;
        uint32_t half = mantissa >> shift;
        const uint32_t remainder = mantissa & ((1u << shift) - 1u);
        const uint32_t halfway = 1u << (shift - 1);
        if (remainder > halfway || (remainder == halfway && (half & 1u))) ++half;
        return uint16_t(sign | half);
    }
    uint32_t half = (uint32_t(halfExponent) << 10) | (mantissa >> 13);
    const uint32_t remainder = mantissa & 0x1FFFu;
    if (remainder > 0x1000u || (remainder == 0x1000u && (half & 1u))) ++half;
    return uint16_t(sign | half);
}

float HalfToFloat(uint16_t half)
{
    const uint32_t sign = uint32_t(half & 0x8000u) << 16;
    const uint32_t exponent = (half >> 10) & 0x1Fu;
    uint32_t mantissa = half & 0x3FFu;
    uint32_t bits;
    if (exponent == 0x1Fu) {
        bits = sign | 0x7F800000u | (mantissa << 13);
    } else if (exponent == 0) {
        if (mantissa == 0) {
            bits = sign;
        } else {
            // Subnormal: normalize.
            int e = -1;
            do {
                mantissa <<= 1;
                ++e;
            } while ((mantissa & 0x400u) == 0);
            bits = sign | (uint32_t(127 - 15 - e) << 23) | ((mantissa & 0x3FFu) << 13);
        }
    } else {
        bits = sign | ((exponent + 127 - 15) << 23) | (mantissa << 13);
    }
    float value;
    std::memcpy(&value, &bits, 4);
    return value;
}


void FloatStatistics(float const *values, size_t count, uint32_t *flags, float *peak)
{
    struct Scan {
        bool quantized;
        float peak;
    };
    // The same test the GPU devices applied to the float .tx.exr texels.
    const Scan scan = tbb::parallel_reduce(
        tbb::blocked_range<size_t>(0, count, size_t(1) << 16), Scan{true, 0.0f},
        [&](tbb::blocked_range<size_t> const &range, Scan s) {
            for (size_t p = range.begin(); p != range.end(); ++p) {
                const float v = values[p];
                if (s.quantized) {
                    const float k = v * 255.0f;
                    if (!(v >= 0.0f && v <= 1.0f) || std::abs(k - std::round(k)) > 1e-3f) s.quantized = false;
                }
                if (std::isfinite(v)) s.peak = std::max(s.peak, std::abs(v));
            }
            return s;
        },
        [](Scan a, Scan b) { return Scan{a.quantized && b.quantized, std::max(a.peak, b.peak)}; });
    *flags = scan.quantized ? kQuantized8 : 0u;
    *peak = scan.peak;
}

} // namespace prism::gpu_texture
