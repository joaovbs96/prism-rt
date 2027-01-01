// GPU mip chains keep the image's mean: integer levels are filtered from the
// unrounded level above and rounded with a dither (levels too small for its
// pattern to the nearest step), within a step of the CPU's prepared levels
// (texture_writer::BuildMipChain), also for odd sizes, whose texels are the
// averages of the areas they cover, and for levels weighted by the alpha.

#include "device/gpu/texture_budget.h"
#include "texture/gpu_file.h"
#include "texture/texture_writer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, std::string const &message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

// splitmix64, so the image does not depend on the standard library.
uint64_t next(uint64_t &state)
{
    uint64_t z = (state += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

void run(uint32_t size, uint32_t channels)
{
    using prism::gpu_texture::Component;
    const std::string name = std::to_string(size) + "x" + std::to_string(size) + " x" + std::to_string(channels);
    std::vector<uint8_t> texels(size_t(size) * size * channels);
    uint64_t state = 12345 + channels;
    for (auto &t : texels) t = uint8_t(next(state) >> 56);

    const auto payload = prism::gpu_texture::BuildMipChain(texels.data(), size, size, channels, Component::Unorm8);
    const auto header = prism::gpu_texture::MakeHeader(size, size, channels, Component::Unorm8, 0, 0.0f, 0);
    check(payload.size() == header.payloadBytes, name + ": payload size");

    // The reference chain stays in float: a 2 x 2 box per level.
    std::vector<float> previous(texels.begin(), texels.end());
    double baseMean = 0;
    for (float v : previous) baseMean += v;
    baseMean /= double(previous.size());
    double worstMean = 0, worstTexel = 0;
    uint32_t width = size;
    for (uint32_t l = 1; l < header.levelCount; ++l) {
        const uint32_t half = std::max(1u, width / 2);
        std::vector<float> current(size_t(half) * half * channels);
        for (uint32_t y = 0; y < half; ++y)
            for (uint32_t x = 0; x < half; ++x)
                for (uint32_t c = 0; c < channels; ++c) {
                    auto at = [&](uint32_t px, uint32_t py) { return previous[(size_t(py) * width + px) * channels + c]; };
                    current[(size_t(y) * half + x) * channels + c] =
                        (at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1)) *
                        0.25f;
                }
        uint8_t const *stored = payload.data() + header.levels[l].offset;
        double mean = 0;
        for (size_t i = 0; i < current.size(); ++i) {
            mean += stored[i];
            worstTexel = std::max(worstTexel, double(std::abs(float(stored[i]) - current[i])));
        }
        mean /= double(current.size());
        worstMean = std::max(worstMean, std::abs(mean - baseMean));
        // Over the coarsest levels a mean of few texels cannot sit closer than
        // the rounding of each.
        if (current.size() >= 256 * channels)
            check(std::abs(mean - baseMean) <= 0.05, name + ": level " + std::to_string(l) + " mean " +
                  std::to_string(mean) + " against " + std::to_string(baseMean));
        previous.swap(current);
        width = half;
    }
    check(worstTexel <= 1.0 + 1e-3, name + ": a texel is " + std::to_string(worstTexel) + " from the float chain");
    std::cout << name << ": largest mean drift " << worstMean << ", largest texel error " << worstTexel << '\n';
}

// How many steps `code` is from a colour (linear) or an alpha: for a colour in
// the step between the codes around it.
double codeSteps(uint8_t code, float expected, bool color)
{
    using prism::gpu_texture::Srgb8ToLinear;
    if (!color) return std::abs(double(code) - double(expected) * 255.0);
    const double value = Srgb8ToLinear(code);
    const int next = expected > value ? std::min(code + 1, 255) : std::max(code - 1, 0);
    if (next == code) return expected == value ? 0.0 : 2.0;
    return (double(expected) - value) / (double(Srgb8ToLinear(uint8_t(next))) - value);
}

// The GPU copy's levels against the CPU's float levels of the same level 0:
// at most a step of the component apart (the dither; Float32: equal).
void againstCpu(uint32_t width, uint32_t height, uint32_t channels, prism::gpu_texture::Component component)
{
    using prism::gpu_texture::Component;
    const std::string name = std::to_string(width) + "x" + std::to_string(height) + " x" + std::to_string(channels) +
                             " component " + std::to_string(int(component));
    const size_t count = size_t(width) * height * channels;
    const uint32_t bytes = prism::gpu_texture::ComponentBytes(component);
    std::vector<uint8_t> level0(count * bytes);
    std::vector<prism::texture_writer::Level> cpu(1);
    cpu[0].width = int(width);
    cpu[0].height = int(height);
    cpu[0].pixels.resize(count);
    uint64_t state = 777 + width * 31 + uint64_t(component);
    for (size_t i = 0; i < count; ++i) {
        const uint64_t r = next(state);
        float value = 0.0f;
        switch (component) {
        case Component::Unorm8: level0[i] = uint8_t(r >> 56); value = float(level0[i]) / 255.0f; break;
        case Component::Srgb8:
            level0[i] = uint8_t(r >> 56);
            value = i % channels < 3 ? prism::gpu_texture::Srgb8ToLinear(level0[i]) : float(level0[i]) / 255.0f;
            break;
        case Component::Unorm16: {
            const uint16_t v = uint16_t(r >> 48);
            std::memcpy(&level0[2 * i], &v, 2);
            value = float(v) / 65535.0f;
            break;
        }
        case Component::Float16: {
            const uint16_t h = prism::gpu_texture::FloatToHalf(float(r >> 40) / float(1u << 24) * 4.0f);
            std::memcpy(&level0[2 * i], &h, 2);
            value = prism::gpu_texture::HalfToFloat(h);
            break;
        }
        default:
            value = float(r >> 40) / float(1u << 24) * 4.0f;
            std::memcpy(&level0[4 * i], &value, 4);
        }
        cpu[0].pixels[i] = value;
    }
    prism::texture_writer::BuildMipChain(cpu, int(channels));
    const auto payload = prism::gpu_texture::BuildMipChain(level0.data(), width, height, channels, component);
    const auto header = prism::gpu_texture::MakeHeader(width, height, channels, component, 0, 0.0f, 0);
    check(header.levelCount == cpu.size(), name + ": level count");
    double worst = 0.0;
    for (uint32_t l = 1; l < std::min<size_t>(header.levelCount, cpu.size()); ++l) {
        check(header.levels[l].width == uint32_t(cpu[l].width) && header.levels[l].height == uint32_t(cpu[l].height),
              name + ": level " + std::to_string(l) + " size");
        uint8_t const *stored = payload.data() + header.levels[l].offset;
        for (size_t i = 0; i < cpu[l].pixels.size(); ++i) {
            const float expected = cpu[l].pixels[i];
            double error = 0.0;
            switch (component) {
            case Component::Unorm8: error = std::abs(double(stored[i]) - double(expected) * 255.0); break;
            case Component::Srgb8: error = codeSteps(stored[i], expected, i % channels < 3); break;
            case Component::Unorm16: {
                uint16_t v;
                std::memcpy(&v, stored + 2 * i, 2);
                error = std::abs(double(v) - double(expected) * 65535.0);
                break;
            }
            case Component::Float16: {
                uint16_t h;
                std::memcpy(&h, stored + 2 * i, 2);
                // In units of the half step at the expected value.
                const double step = std::ldexp(1.0, std::ilogb(std::max(expected, 6.1e-5f)) - 10);
                error = std::abs(double(prism::gpu_texture::HalfToFloat(h)) - double(expected)) / step;
                break;
            }
            default: {
                float v;
                std::memcpy(&v, stored + 4 * i, 4);
                error = v == expected ? 0.0 : 1.0;
            }
            }
            worst = std::max(worst, error);
        }
    }
    // Integer levels are filtered in their integer domain, whose float spacing
    // near 65535 is 1/256: a few operations from each side leave 16-bit
    // texels within 1/64 of a step beyond the rounding itself.
    const double limit = component == Component::Float32   ? 0.0
                         : component == Component::Unorm16 ? 1.0 + 1.0 / 64.0
                                                           : 1.0 + 1e-3;
    check(worst <= limit, name + ": a texel is " + std::to_string(worst) + " steps from the CPU's level");
    std::cout << name << ": largest difference from the CPU's levels " << worst << " steps\n";
}

// One-texel 0/255 stripes or a checker: every texel of every level is 127.5.
// Rounding them all alike moves the mean half a step (+0.2%); the dither
// keeps each level's mean at 127.5 down to 4 x 4.
void uniformFraction(bool checker, prism::gpu_texture::Component component)
{
    using prism::gpu_texture::Component;
    const uint32_t size = 256, channels = 3;
    const bool wide = component == Component::Unorm16;
    const double top = wide ? 65535.0 : 255.0;
    const std::string name = std::string(checker ? "checker" : "stripes") + (wide ? " u16" : " u8");
    std::vector<uint8_t> level0(size_t(size) * size * channels * (wide ? 2 : 1));
    for (uint32_t y = 0; y < size; ++y)
        for (uint32_t x = 0; x < size; ++x)
            for (uint32_t c = 0; c < channels; ++c) {
                const bool on = checker ? ((x + y) & 1) != 0 : (x & 1) != 0;
                const size_t i = (size_t(y) * size + x) * channels + c;
                if (wide) {
                    const uint16_t v = on ? 65535 : 0;
                    std::memcpy(&level0[2 * i], &v, 2);
                } else {
                    level0[i] = on ? 255 : 0;
                }
            }
    const auto payload = prism::gpu_texture::BuildMipChain(level0.data(), size, size, channels, component);
    const auto header = prism::gpu_texture::MakeHeader(size, size, channels, component, 0, 0.0f, 0);
    for (uint32_t l = 1; l < header.levelCount && header.levels[l].width >= 4; ++l) {
        const size_t count = size_t(header.levels[l].width) * header.levels[l].height * channels;
        uint8_t const *stored = payload.data() + header.levels[l].offset;
        double mean = 0;
        for (size_t i = 0; i < count; ++i) {
            uint16_t v = stored[i];
            if (wide) std::memcpy(&v, stored + 2 * i, 2);
            mean += v;
        }
        mean /= double(count);
        check(std::abs(mean - top * 0.5) <= 1e-9, name + ": level " + std::to_string(l) + " mean " +
              std::to_string(mean) + " against " + std::to_string(top * 0.5));
    }
}

// The sRGB codes: the exact curve, its inverse, and levels whose mean stays
// that of the decoded colours.
void srgbCodes()
{
    using prism::gpu_texture::Component;
    using namespace prism::gpu_texture;
    auto decode = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
    auto encode = [](double v) { return v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1.0 / 2.4) - 0.055; };
    bool curve = true, inverse = true, dithered = true;
    for (int k = 0; k < 256; ++k) {
        const float v = Srgb8ToLinear(uint8_t(k));
        // The code as a float, not the power, sets the error: a few float steps.
        curve = curve && std::abs(double(v) - decode(k / 255.0)) <= 5e-7;
        inverse = inverse && LinearToSrgb8(v) == k;
        for (float threshold : {0.0f, 0.03125f, 0.5f, 0.96875f}) dithered = dithered && LinearToSrgb8Dithered(v, threshold) == k;
    }
    check(curve, "an sRGB code's value is off the curve");
    check(inverse, "an sRGB code's value does not give the code back");
    check(dithered, "the dither changes an exact sRGB code");
    bool nearest = true;
    uint64_t state = 4711;
    for (int i = 0; i < 200000; ++i) {
        const float v = float(next(state) >> 40) / float(1u << 24);
        const double exact = encode(double(v)) * 255.0;
        // Within the curve's own rounding of the point halfway, either code is the nearest.
        nearest = nearest && std::abs(double(LinearToSrgb8(v)) - exact) <= 0.5 + 1e-4;
    }
    check(nearest, "not the nearest sRGB code");
    check(LinearToSrgb8(-1.0f) == 0 && LinearToSrgb8(2.0f) == 255 && LinearToSrgb8(std::nanf("")) == 0 &&
              LinearToSrgb8Dithered(-1.0f, 0.5f) == 0 && LinearToSrgb8Dithered(2.0f, 0.5f) == 255,
          "sRGB codes outside 0 to 1");

    // One-texel stripes of two codes: every level holds one linear value
    // between two codes, whose mean the dither keeps to 1/32 of their step.
    const uint32_t size = 256, channels = 4;
    double worst = 0.0;
    for (auto const &[low, high] : {std::pair{0, 255}, {0, 1}, {3, 10}, {60, 61}, {100, 200}, {254, 255}}) {
        std::vector<uint8_t> level0(size_t(size) * size * channels);
        for (size_t i = 0; i < level0.size(); ++i) level0[i] = uint8_t(i / channels % 2 ? high : low);
        const auto payload = BuildMipChain(level0.data(), size, size, channels, Component::Srgb8);
        const auto header = MakeHeader(size, size, channels, Component::Srgb8, 0, 0.0f, 0);
        const double color = 0.5 * (double(Srgb8ToLinear(uint8_t(low))) + double(Srgb8ToLinear(uint8_t(high))));
        const double alpha = 0.5 * (low + high) / 255.0;
        const uint8_t below = LinearToSrgb8Dithered(float(color), 1.0f);
        const double step = double(Srgb8ToLinear(uint8_t(below + 1))) - double(Srgb8ToLinear(below));
        for (uint32_t l = 1; l < header.levelCount && header.levels[l].width >= 4; ++l) {
            const size_t count = size_t(header.levels[l].width) * header.levels[l].height;
            std::vector<float> texels(count * channels);
            DecodeSrgb8(payload.data() + header.levels[l].offset, count, channels, texels.data());
            double mean[2] = {0.0, 0.0};
            for (size_t i = 0; i < texels.size(); ++i) mean[i % channels == 3] += texels[i];
            const double colorError = std::abs(mean[0] / double(3 * count) - color) / step;
            worst = std::max(worst, colorError);
            check(colorError <= 1.0 / 32.0 + 1e-3, "sRGB stripes " + std::to_string(low) + "/" + std::to_string(high) +
                  ": level " + std::to_string(l) + " mean is " + std::to_string(colorError) + " of a step off");
            check(std::abs(mean[1] / double(count) - alpha) <= 1e-6, "sRGB stripes: the alpha is not linear");
        }
    }
    std::cout << "sRGB codes: largest mean drift " << worst << " of a step\n";
}

// The finest level of an image a texture budget reduces, from its decoded codes
// (Metal's upload): the codes of the GPU copy's level of that size.
void reducedCodes(uint32_t width, uint32_t height, uint32_t channels, int shift, bool weighted)
{
    using namespace prism::gpu_texture;
    const std::string name = "reduced codes " + std::to_string(width) + "x" + std::to_string(height) + " x" +
                             std::to_string(channels) + " by " + std::to_string(shift);
    std::vector<uint8_t> level0(size_t(width) * height * channels);
    uint64_t state = 8 + width;
    for (auto &t : level0) t = uint8_t(next(state) >> 56);
    const auto payload = BuildMipChain(level0.data(), width, height, channels, Component::Srgb8, weighted);
    const auto header = MakeHeader(width, height, channels, Component::Srgb8, 0, 0.0f, 0);
    std::vector<float> texels(level0.size());
    DecodeSrgb8(level0.data(), size_t(width) * height, channels, texels.data());
    int w = int(width), h = int(height);
    prism::device::gpu::Downsample(texels, w, h, int(channels), shift, weighted);
    Level const &level = header.levels[shift];
    check(uint32_t(w) == level.width && uint32_t(h) == level.height, name + ": size");
    size_t other = 0;
    int largest = 0;
    for (size_t i = 0; i < texels.size(); ++i) {
        const size_t p = i / channels;
        const float threshold = DitherThreshold(uint32_t(p % w), uint32_t(p / w), uint32_t(w), uint32_t(h));
        const int code = i % channels < 3 ? int(LinearToSrgb8Dithered(texels[i], threshold))
                                          : int(RoundDithered(std::clamp(texels[i], 0.0f, 1.0f) * 255.0f, threshold));
        const int difference = std::abs(code - int(payload[size_t(level.offset) + i]));
        other += difference != 0;
        largest = std::max(largest, difference);
    }
    // The two sum the texels in another order, and the alpha in 0 to 255 or 0 to
    // 1: an average right at a threshold can round to the other side.
    check(largest <= 1 && other * 1000 <= texels.size(), name + ": " + std::to_string(other) + " of " +
          std::to_string(texels.size()) + " codes differ, by up to " + std::to_string(largest));
    std::cout << name << ": " << other << " of " << texels.size() << " codes differ\n";
}

// Levels with fewer than 4 texels in a direction, over many random images: each
// texel is the nearest step, and the rounding prefers neither side.
void smallLevels(uint32_t width, uint32_t height, prism::gpu_texture::Component component, bool weighted)
{
    using prism::gpu_texture::Component;
    const std::string name = "small levels of " + std::to_string(width) + "x" + std::to_string(height) + " component " +
                             std::to_string(int(component)) + (weighted ? " weighted" : "");
    const uint32_t channels = 4, bytes = prism::gpu_texture::ComponentBytes(component);
    const double top = component == Component::Unorm16 ? 65535.0 : 255.0;
    const auto header = prism::gpu_texture::MakeHeader(width, height, channels, component, 0, 0.0f, 0);
    // The rounding of a level's colours and of its alphas, in steps.
    std::vector<std::array<double, 2>> sum(header.levelCount, {0.0, 0.0});
    std::vector<uint8_t> level0(size_t(width) * height * channels * bytes);
    std::vector<prism::texture_writer::Level> cpu;
    uint64_t state = 31 + width * 7 + height;
    double worst = 0.0;
    const int images = 20000;
    for (int image = 0; image < images; ++image) {
        cpu.resize(1);
        cpu[0] = {int(width), int(height), std::vector<float>(size_t(width) * height * channels)};
        for (size_t i = 0; i < cpu[0].pixels.size(); ++i) {
            const uint16_t v = uint16_t(next(state) >> 48);
            const bool color = i % channels < 3;
            // In the integers' domain, where the averages are exact.
            float value = float(v);
            if (component == Component::Unorm16) std::memcpy(&level0[2 * i], &v, 2);
            else value = float(level0[i] = uint8_t(v >> 8));
            if (component == Component::Srgb8 && color) value = prism::gpu_texture::Srgb8ToLinear(level0[i]);
            cpu[0].pixels[i] = value;
        }
        prism::texture_writer::BuildMipChain(cpu, int(channels), weighted);
        const auto payload = prism::gpu_texture::BuildMipChain(level0.data(), width, height, channels, component, weighted);
        for (uint32_t l = 1; l < header.levelCount; ++l) {
            auto const &level = header.levels[l];
            if (level.width >= 4 && level.height >= 4) continue;
            for (size_t i = 0; i < cpu[l].pixels.size(); ++i) {
                const bool color = i % channels < 3;
                const double expected = cpu[l].pixels[i];
                uint16_t v = payload[size_t(level.offset) + i * bytes];
                if (bytes == 2) std::memcpy(&v, payload.data() + level.offset + i * bytes, 2);
                double error = double(v) - expected;
                if (component == Component::Srgb8 && color) {
                    const double value = prism::gpu_texture::Srgb8ToLinear(uint8_t(v));
                    const int other = std::clamp(int(v) + (expected > value ? 1 : -1), 0, 255);
                    const double step = std::abs(double(prism::gpu_texture::Srgb8ToLinear(uint8_t(other))) - value);
                    error = step > 0.0 ? (value - expected) / step : 0.0;
                }
                check(double(v) <= top, name + ": a texel out of range");
                worst = std::max(worst, std::abs(error));
                sum[l][color ? 0 : 1] += error;
            }
        }
    }
    double bias = 0.0;
    for (uint32_t l = 1; l < header.levelCount; ++l)
        for (int alpha = 0; alpha < 2; ++alpha) {
            const double texels = double(header.levels[l].width) * header.levels[l].height * images * (alpha ? 1 : 3);
            bias = std::max(bias, std::abs(sum[l][size_t(alpha)] / texels));
        }
    // The mean of 20000 roundings uniform within half a step is within 0.01 (5 standard deviations); that of the
    // averages of only two sRGB codes, which are not uniform, is 0.012.
    check(bias <= 0.02, name + ": the levels are " + std::to_string(bias) + " of a step off");
    check(worst <= 0.5 + 1.0 / 64.0, name + ": a texel is " + std::to_string(worst) + " steps from its value");
    std::cout << name << ": largest bias " << bias << ", largest texel error " << worst << " steps\n";
}

// Every level against the area average of the level above, in double from the
// overlap of the texels, and its mean against level 0's; also the reduced
// images of a texture budget.
void areaAverage(uint32_t width, uint32_t height, uint32_t channels)
{
    const std::string name = "area " + std::to_string(width) + "x" + std::to_string(height) + " x" +
                             std::to_string(channels);
    std::vector<float> level0(size_t(width) * height * channels);
    uint64_t state = 99 + width * 31 + height;
    // Brighter in the middle, as a leaf's opacity: a filter that prefers some
    // texels moves the mean.
    for (size_t i = 0; i < level0.size(); ++i) {
        const double x = (double(i / channels % width) + 0.5) / width - 0.5, y = (double(i / channels / width) + 0.5) / height - 0.5;
        level0[i] = float((x * x + y * y < 0.1 ? 0.75 : 0.0) + double(next(state) >> 40) / double(1u << 24) * 0.25);
    }
    auto means = [&](float const *texels, size_t count) {
        std::vector<double> mean(channels, 0.0);
        for (size_t i = 0; i < count * channels; ++i) mean[i % channels] += texels[i];
        for (double &m : mean) m /= double(count);
        return mean;
    };
    const std::vector<double> expectedMean = means(level0.data(), level0.size() / channels);
    std::vector<prism::texture_writer::Level> chain(1);
    chain[0] = {int(width), int(height), level0};
    prism::texture_writer::BuildMipChain(chain, int(channels));
    // The share of source texel i in destination texel x, times both sizes.
    auto overlap = [](uint64_t i, uint64_t x, uint64_t source, uint64_t destination) {
        const uint64_t begin = std::max(i * destination, x * source);
        const uint64_t end = std::min((i + 1) * destination, (x + 1) * source);
        return end > begin ? double(end - begin) / double(source) : 0.0;
    };
    double worst = 0.0, worstMean = 0.0;
    for (size_t l = 1; l < chain.size(); ++l) {
        auto const &src = chain[l - 1];
        auto const &dst = chain[l];
        for (int y = 0; y < dst.height; ++y)
            for (int x = 0; x < dst.width; ++x)
                for (uint32_t c = 0; c < channels; ++c) {
                    double sum = 0.0;
                    for (int j = 2 * y; j < std::min(src.height, 2 * y + 3); ++j)
                        for (int i = 2 * x; i < std::min(src.width, 2 * x + 3); ++i)
                            sum += overlap(j, y, src.height, dst.height) * overlap(i, x, src.width, dst.width) *
                                src.pixels[(size_t(j) * src.width + i) * channels + c];
                    worst = std::max(worst, std::abs(sum - dst.pixels[(size_t(y) * dst.width + x) * channels + c]));
                }
        const auto mean = means(dst.pixels.data(), dst.pixels.size() / channels);
        for (uint32_t c = 0; c < channels; ++c) worstMean = std::max(worstMean, std::abs(mean[c] - expectedMean[c]));
    }
    std::vector<float> reduced = level0;
    int reducedWidth = int(width), reducedHeight = int(height);
    prism::device::gpu::Downsample(reduced, reducedWidth, reducedHeight, int(channels), int(chain.size()));
    check(reducedWidth == 1 && reducedHeight == 1, name + ": reduced size");
    for (uint32_t c = 0; c < channels; ++c) worstMean = std::max(worstMean, std::abs(reduced[c] - expectedMean[c]));
    check(worst <= 1e-6, name + ": a texel is " + std::to_string(worst) + " from its area's average");
    check(worstMean <= 1e-5, name + ": a level's mean is " + std::to_string(worstMean) + " from the image's");
    std::cout << name << ": largest texel error " << worst << ", largest mean drift " << worstMean << '\n';
}

// Levels weighted by the alpha: the average of colour times alpha over the
// average alpha, whatever the colour where the alpha is 0. Texels without alpha
// have a colour of the covered ones. The GPU copy and reduced images follow.
void alphaWeighted(uint32_t width, uint32_t height, uint32_t channels, prism::gpu_texture::Component component)
{
    using prism::gpu_texture::Component;
    using prism::texture_writer::Level;
    const std::string name = "weighted " + std::to_string(width) + "x" + std::to_string(height) + " x" +
                             std::to_string(channels) + " component " + std::to_string(int(component));
    const uint32_t alpha = channels - 1;
    const bool srgb = component == Component::Srgb8, narrow = component == Component::Unorm8 || srgb;
    const uint32_t bytes = prism::gpu_texture::ComponentBytes(component);
    auto image = [&](float outside, bool premultiplied) {
        std::vector<Level> levels(1);
        levels[0] = {int(width), int(height), std::vector<float>(size_t(width) * height * channels)};
        uint64_t state = 5 + width;
        for (size_t p = 0; p < size_t(width) * height; ++p) {
            float *texel = levels[0].pixels.data() + p * channels;
            const uint32_t x = uint32_t(p % width), y = uint32_t(p / width);
            const bool leaf = 4 * (x / 8) < width / 8 && (x / 8 + y / 8) % 2 == 0;
            const auto random = [&] { return float(next(state) >> 56) / 255.0f; };
            texel[alpha] = leaf ? random() : (random(), 0.0f);
            for (uint32_t c = 0; c < alpha; ++c) {
                const float code = std::round((0.4f + 0.2f * random()) * 255.0f);
                const float color = srgb ? prism::gpu_texture::Srgb8ToLinear(uint8_t(code + 60.0f)) : code / 255.0f;
                texel[c] = texel[alpha] > 0.0f ? color : outside;
                if (premultiplied) texel[c] *= texel[alpha];
            }
        }
        return levels;
    };
    auto reference = image(0.0f, true), plain = image(0.0f, false), black = plain, bright = image(1.0f, false);
    const std::vector<float> level0 = black[0].pixels;
    prism::texture_writer::BuildMipChain(reference, int(channels));
    prism::texture_writer::BuildMipChain(plain, int(channels));
    prism::texture_writer::BuildMipChain(black, int(channels), true);
    prism::texture_writer::BuildMipChain(bright, int(channels), true);
    check(black[0].pixels == level0, name + ": level 0 changes");
    double worst = 0.0;
    bool sameAlpha = true, sameOutside = true, filled = true;
    for (size_t l = 1; l < black.size(); ++l)
        for (size_t i = 0; i < black[l].pixels.size(); ++i) {
            const float value = black[l].pixels[i], coverage = plain[l].pixels[i / channels * channels + alpha];
            sameOutside = sameOutside && value == bright[l].pixels[i];
            if (i % channels == alpha) sameAlpha = sameAlpha && value == plain[l].pixels[i];
            else if (coverage > 0.0f)
                worst = std::max(worst, std::abs(double(reference[l].pixels[i]) / coverage - value));
            else filled = filled && value >= (srgb ? 0.34f : 0.39f) && value <= (srgb ? 0.70f : 0.61f);
        }
    check(sameAlpha, name + ": the alpha changes");
    check(sameOutside, name + ": the colour of texels without alpha shows");
    check(filled, name + ": a texel without alpha has another colour than the leaves");
    check(worst <= 2e-6, name + ": a texel is " + std::to_string(worst) + " from its area's average");

    // The GPU copy.
    std::vector<uint8_t> native(level0.size() * bytes);
    for (size_t i = 0; i < level0.size(); ++i)
        if (srgb && i % channels != alpha) native[i] = prism::gpu_texture::LinearToSrgb8(level0[i]);
        else if (narrow) native[i] = uint8_t(std::lround(level0[i] * 255.0f));
        else std::memcpy(&native[4 * i], &level0[i], 4);
    const auto payload = prism::gpu_texture::BuildMipChain(native.data(), width, height, channels, component, true);
    const auto header = prism::gpu_texture::MakeHeader(width, height, channels, component, 0, 0.0f, 0);
    double step = 0.0;
    for (uint32_t l = 1; l < header.levelCount; ++l)
        for (size_t i = 0; i < black[l].pixels.size(); ++i) {
            uint8_t const *stored = payload.data() + header.levels[l].offset + i * bytes;
            if (srgb) {
                step = std::max(step, codeSteps(*stored, black[l].pixels[i], i % channels != alpha));
                continue;
            }
            float value = float(*stored);
            if (!narrow) std::memcpy(&value, stored, 4);
            step = std::max(step, std::abs(double(value) - double(black[l].pixels[i]) * (narrow ? 255.0 : 1.0)));
        }
    check(step <= (narrow ? 1.0 + 1e-3 : 0.0), name + ": the GPU copy is " + std::to_string(step) + " from the CPU's");

    // A texture budget's reduced image.
    std::vector<float> reduced = level0;
    int reducedWidth = int(width), reducedHeight = int(height);
    prism::device::gpu::Downsample(reduced, reducedWidth, reducedHeight, int(channels), 2, true);
    check(reducedWidth == black[2].width && reducedHeight == black[2].height && reduced == black[2].pixels,
          name + ": the reduced image is not the level of its size");
    std::cout << name << ": largest texel error " << worst << ", GPU copy " << step << '\n';
}

// An image without any alpha, or without an alpha channel, keeps its levels.
void alphaWeightedUnchanged(int channels, float alpha)
{
    std::vector<prism::texture_writer::Level> plain(1);
    plain[0] = {21, 34, std::vector<float>(size_t(21) * 34 * channels)};
    uint64_t state = 3;
    for (size_t i = 0; i < plain[0].pixels.size(); ++i)
        plain[0].pixels[i] = channels == 4 && i % 4 == 3 ? alpha : float(next(state) >> 40) / float(1u << 24);
    auto weighted = plain;
    prism::texture_writer::BuildMipChain(plain, channels);
    prism::texture_writer::BuildMipChain(weighted, channels, true);
    bool same = true;
    for (size_t l = 0; l < plain.size(); ++l) same = same && plain[l].pixels == weighted[l].pixels;
    check(same, "weighted levels of " + std::to_string(channels) + " channels, alpha " + std::to_string(alpha) + ", differ");
}

} // namespace

int main()
{
    areaAverage(384, 768, 1);
    areaAverage(300, 200, 3);
    areaAverage(37, 23, 4);
    areaAverage(7, 100, 2);
    areaAverage(1, 5, 1);
    areaAverage(3, 3, 1);
    areaAverage(64, 32, 1);
    // A constant image keeps its value, 0 and 1 exactly.
    for (float value : {0.0f, 1.0f}) {
        std::vector<prism::texture_writer::Level> chain(1);
        chain[0] = {77, 51, std::vector<float>(77 * 51, value)};
        prism::texture_writer::BuildMipChain(chain, 1);
        for (auto const &level : chain)
            check(std::all_of(level.pixels.begin(), level.pixels.end(), [&](float v) { return v == value; }),
                  "a constant image changes at " + std::to_string(level.width) + "x" + std::to_string(level.height));
    }
    for (bool checker : {false, true}) {
        uniformFraction(checker, prism::gpu_texture::Component::Unorm8);
        uniformFraction(checker, prism::gpu_texture::Component::Unorm16);
    }
    srgbCodes();
    run(512, 1);
    run(512, 4);
    using prism::gpu_texture::Component;
    for (Component component : {Component::Unorm8, Component::Unorm16, Component::Float16, Component::Float32}) {
        againstCpu(64, 64, 4, component);
        againstCpu(37, 23, 3, component);
        againstCpu(100, 7, 1, component);
    }
    againstCpu(64, 64, 4, Component::Srgb8);
    againstCpu(37, 23, 3, Component::Srgb8);
    for (Component component : {Component::Unorm8, Component::Float32}) {
        alphaWeighted(256, 128, 4, component);
        alphaWeighted(150, 77, 4, component);
        alphaWeighted(65, 65, 2, component);
    }
    alphaWeighted(256, 128, 4, Component::Srgb8);
    alphaWeighted(150, 77, 4, Component::Srgb8);
    reducedCodes(256, 256, 3, 1, false);
    reducedCodes(256, 128, 4, 2, false);
    reducedCodes(151, 77, 4, 1, false);
    reducedCodes(256, 128, 4, 1, true);
    for (Component component : {Component::Unorm8, Component::Unorm16, Component::Srgb8})
        for (bool weighted : {false, true})
            for (auto const &[width, height] : {std::pair{2u, 2u}, {4u, 4u}, {5u, 3u}, {2u, 32u}, {16u, 1u}})
                smallLevels(width, height, component, weighted);
    alphaWeightedUnchanged(4, 0.0f);
    alphaWeightedUnchanged(3, 0.0f);
    alphaWeightedUnchanged(1, 0.0f);
    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "texture mip rounding: ok\n";
    return 0;
}
