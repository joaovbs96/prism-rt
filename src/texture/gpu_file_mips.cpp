// The mip chain of a GPU texture copy (BuildMipChain), the half-float
// conversions and the float texel statistics.
#include "gpu_file.h"
#include "mip_filter.h"
#include "texture_writer.h"

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <tbb/parallel_reduce.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace prism::gpu_texture {
namespace {

// Channel `channel` of a texel. The alpha of an Srgb8 texel filters in its
// integer domain, as UNORM texels do.
inline float Decode(Component c, uint8_t const *texel, uint32_t channel)
{
    switch (c) {
    case Component::Srgb8: return channel < 3 ? Srgb8ToLinear(*texel) : float(*texel);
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

inline void Encode(Component c, float v, float threshold, uint8_t *texel, uint32_t channel)
{
    switch (c) {
    case Component::Srgb8:
        *texel = channel < 3 ? LinearToSrgb8Dithered(v, threshold)
                             : uint8_t(RoundDithered(std::clamp(v, 0.0f, 255.0f), threshold));
        break;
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
                levels[0].pixels[i] = Decode(component, payload + i * componentBytes, uint32_t(i % channels));
        });
    texture_writer::BuildMipChain(levels, int(channels), true);
    for (uint32_t l = 1; l < h.levelCount; ++l) {
        Level const &level = h.levels[l];
        float const *texels = levels[l].pixels.data();
        uint8_t *out = payload + level.offset;
        tbb::parallel_for(tbb::blocked_range<uint32_t>(0, level.height, 16),
            [&](tbb::blocked_range<uint32_t> const &rows) {
                for (uint32_t y = rows.begin(); y != rows.end(); ++y)
                    for (uint32_t x = 0; x < level.width; ++x) {
                        const float threshold = DitherThreshold(x, y, level.width, level.height);
                        for (uint32_t c = 0; c < channels; ++c) {
                            const size_t i = (size_t(y) * level.width + x) * channels + c;
                            Encode(component, texels[i], threshold, out + i * componentBytes, c);
                        }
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
            for (size_t i = r.begin(); i != r.end(); ++i)
                previous[i] = Decode(component, base + i * componentBytes, uint32_t(i % channels));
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
                                   : Decode(component, in + (row * src.width + column) * texelBytes + c * componentBytes, c);
                };
                for (uint32_t y = rows.begin(); y != rows.end(); ++y) {
                    for (uint32_t x = 0; x < dst.width; ++x) {
                        const float threshold = DitherThreshold(x, y, dst.width, dst.height);
                        for (uint32_t c = 0; c < channels; ++c) {
                            const float value = mip_filter::Average(
                                lines[y], columns[x],
                                [&](uint32_t row, uint32_t column) { return fetch(row, column, c); });
                            const size_t texel = size_t(y) * dst.width + x;
                            if (keep) current[texel * channels + c] = value;
                            Encode(component, value, threshold, out + texel * texelBytes + c * componentBytes, c);
                        }
                    }
                }
            });
        if (keep) previous.swap(current);
    }
    return payload;
}

namespace {

struct SrgbTables {
    std::array<float, 256> linear{};    // the values of the codes
    std::array<float, 256> boundary{};  // boundary[k]: halfway between codes k - 1 and k; [0] is unused
};

// The code k's value is that of k * (1/255.f), as the source decode converts
// it. The power is taken in double precision, whose error is far below half a
// float ulp, so the rounding to float is correct on every platform.
SrgbTables const &Srgb()
{
    static const SrgbTables tables = [] {
        SrgbTables t;
        for (int k = 0; k < 256; ++k) {
            const float a = static_cast<float>(k) * (1.0f / 255.0f);
            t.linear[size_t(k)] = a <= 0.04045f
                ? a / 12.92f
                : static_cast<float>(std::pow(static_cast<double>((a + 0.055f) / 1.055f), static_cast<double>(2.4f)));
            if (k == 0) continue;
            const double b = (double(k) - 0.5) / 255.0;
            t.boundary[size_t(k)] = float(b <= 0.04045 ? b / 12.92 : std::pow((b + 0.055) / 1.055, 2.4));
        }
        return t;
    }();
    return tables;
}

// The last of the ascending `values` that is not above `v` (0 below all).
inline uint32_t LastNotAbove(std::array<float, 256> const &values, float v)
{
    uint32_t k = 0;
    for (uint32_t step = 128; step; step >>= 1) k += v >= values[k + step] ? step : 0;
    return k;
}

} // namespace

float Srgb8ToLinear(uint8_t code) { return Srgb().linear[code]; }

uint8_t LinearToSrgb8(float linear) { return uint8_t(LastNotAbove(Srgb().boundary, linear)); }

uint8_t LinearToSrgb8Dithered(float linear, float threshold)
{
    auto const &values = Srgb().linear;
    const uint32_t k = LastNotAbove(values, linear);
    if (k == 255) return 255;
    const float above = linear - values[k], limit = threshold * (values[k + 1] - values[k]);
    const bool oddTie = threshold == kRoundToNearest && above == limit && k % 2 != 0;
    return uint8_t(above > limit || oddTie ? k + 1 : k);
}

void DecodeSrgb8(uint8_t const *in, size_t count, uint32_t channels, float *out)
{
    auto const &values = Srgb().linear;
    for (size_t p = 0; p != count; ++p)
        for (uint32_t c = 0; c != channels; ++c, ++in, ++out) *out = c < 3 ? values[*in] : float(*in) * (1.0f / 255.0f);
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
