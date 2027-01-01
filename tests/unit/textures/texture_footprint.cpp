// The finest level of anisotropic texture lookups and the gradients that reach
// it on samplers without one (shaders/integrator/texture_footprint.h), against
// a model of the samplers' own choice of probes and level.

#include "integrator/cpp/hlsl_math.h"
#include "integrator/texture_footprint.h"

#include <cmath>
#include <cstdio>
#include <random>

namespace {

int failures = 0;

void check(bool ok, const char* what, float2 x, float2 y)
{
    if (ok) return;
    if (++failures <= 20) std::printf("FAILED: %s: x (%g, %g) y (%g, %g)\n", what, x.x, x.y, y.x, y.y);
}

// The level a sampler reads for the gradients: the texels as wide as the long
// side over the probes, whose number it rounds up.
double SamplerLevel(float2 x, float2 y)
{
    const double a = double(x.x) * x.x + double(x.y) * x.y, b = 2.0 * (double(x.x) * y.x + double(x.y) * y.y);
    const double c = double(y.x) * y.x + double(y.y) * y.y;
    const double root = std::hypot(a - c, b), major2 = 0.5 * (a + c + root);
    const double area = double(x.x) * y.y - double(x.y) * y.x;
    const double major = std::sqrt(major2), minor = std::max(std::abs(area) / major, major / 16.0);
    const double probes = std::min(std::ceil(major / minor - 1e-9), 16.0);
    return std::log2(major / probes);
}

} // namespace

int main()
{
    std::mt19937 random(1);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    int bounded = 0, single = 0;
    for (int i = 0; i < 200000; ++i) {
        // Ellipses of every size, aspect and direction, from gradients in any phase.
        const float major = std::exp2(unit(random) * 14.0f - 2.0f), minor = major * std::exp2(-8.0f * unit(random));
        const float turn = 6.2831853f * unit(random), phase = 6.2831853f * unit(random);
        const float2 u(std::cos(turn), std::sin(turn)), v(-u.y, u.x);
        auto gradient = [&](float t) {
            return u * float2(major * std::cos(t)) + v * float2(minor * std::sin(t));
        };
        const float2 x = gradient(phase), y = gradient(phase + 1.5707963f);
        const float2 sides = textureFootprint(x, y);
        // The short side carries the rounding of the gradients' determinant.
        check(std::abs(std::sqrt(sides.x) - major) <= 1e-4f * major, "the long side", x, y);
        check(std::abs(std::sqrt(sides.y) - minor) <= 1e-4f * major, "the short side", x, y);
        const float level = textureMinLevel(x, y);
        check(level >= 0.0f, "no level below the finest", x, y);
        check(std::abs(level - std::max(0.0f, std::log2(std::max(minor, major / 16.0f)))) <= 0.01f, "the level", x, y);

        const TextureProbes lookup = textureProbes(x, y, level);
        if (lookup.probes == 0.0f) {
            check(level == 0.0f, "the gradients unchanged at the finest level only", x, y);
            continue;
        }
        if (lookup.probes < 2.0f) {
            ++single;
            check(lookup.level >= level && lookup.level <= level + 0.501f, "one probe's level", x, y);
            continue;
        }
        ++bounded;
        const double read = SamplerLevel(lookup.x, lookup.y);
        check(read >= level - 1e-3, "no level finer than the bound", x, y);
        check(read <= level + 0.30, "the nearer number of probes", x, y); // 2 of 2.45: log2(sqrt(6) / 2)
        const float along = std::hypot(lookup.x.x, lookup.x.y);
        check(along >= 0.999f * major && along <= 1.415f * major, "the long side is kept or lengthened", x, y);
        // The direction of a round footprint is free.
        if (major > 1.5f * minor)
            check(std::abs(lookup.x.x * v.x + lookup.x.y * v.y) <= 0.01f * major, "the direction is kept", x, y);
        check(std::isfinite(lookup.y.x) && std::isfinite(lookup.y.y), "finite gradients", x, y);
    }
    check(bounded > 10000 && single > 1000, "both forms of the bounded lookup occur", {}, {});
    // Degenerate footprints: no size, a line, a round one.
    check(textureMinLevel({}, {}) == 0.0f, "no footprint", {}, {});
    const float2 line(64.0f, 0.0f);
    check(std::abs(textureMinLevel(line, {}) - 2.0f) < 1e-5f, "a line: a sixteenth of its length", line, {});
    const TextureProbes lineLookup = textureProbes(line, {}, textureMinLevel(line, {}));
    check(lineLookup.probes == 16.0f && std::abs(lineLookup.y.y) >= 4.0f, "a line takes every probe", line, {});
    const float2 across(0.0f, 8.0f), down(8.0f, 0.0f);
    check(std::abs(textureMinLevel(down, across) - 3.0f) < 1e-5f, "a round footprint", down, across);
    std::printf("%d lookups with several probes, %d with one\n", bounded, single);
    if (failures) std::printf("%d checks failed\n", failures);
    return failures ? 1 : 0;
}
