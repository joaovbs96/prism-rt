#pragma once

#include "core/math_types.h"
#include "texture/texture.h"
#include "core/ray.h"
#include "core/rng.h"
#include "color/color_management.h"
#include "core/internal_export.h"
#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string_view>
#include <bit>
#include <cmath>
#include <vector>
#include <array>
#include <cstdint>
#include <iostream>

struct EnvironmentSample {
    Float3 wi = Float3(0.0f);
    Color3 radiance = Color3(0.0f);
    float pdf = 0.0f;
};

class Environment {
    public:
    Environment() {}
    virtual ~Environment() = default;

    virtual Color3 sample(const RayHit& ray_hit) = 0;
    virtual Color3 radiance(const Float3& direction) const {
        RTCRayHit rh{};
        rh.ray.dir_x = direction.x(); rh.ray.dir_y = direction.y(); rh.ray.dir_z = direction.z();
        rh.hit.geomID = RTC_INVALID_GEOMETRY_ID;
        return const_cast<Environment*>(this)->sample(RayHit(rh));
    }
    virtual Color3 radiance(const Float3& direction, const prism::DirectionFootprint&) const {
        return radiance(direction);
    }
    virtual EnvironmentSample sampleDirection(unsigned int& seed,
                                               const prism::DirectionFootprint& footprint) const {
        auto s = sampleDirection(seed);
        s.radiance = radiance(s.wi, footprint);
        return s;
    }
    virtual EnvironmentSample sampleDirection(unsigned int& seed) const {
        const float y = 1.0f - 2.0f * rnd(seed);
        const float phi = 2.0f * PI * rnd(seed);
        const float r = std::sqrt(std::max(0.0f, 1.0f - y * y));
        EnvironmentSample s;
        s.wi = Float3(r * std::cos(phi), y, r * std::sin(phi));
        s.radiance = radiance(s.wi);
        s.pdf = 1.0f / (4.0f * PI);
        return s;
    }
    virtual float directionPdf(const Float3&) const { return 1.0f / (4.0f * PI); }

    // sampleDirection(seed, footprint) for the sample point u in [0,1)^4
    // instead of the generator; uses as many coordinates as the generator
    // version draws numbers, in the same order.
    virtual EnvironmentSample sampleDirectionUniform(const float u[4],
                                                     const prism::DirectionFootprint& footprint) const {
        const float y = 1.0f - 2.0f * u[0];
        const float phi = 2.0f * PI * u[1];
        const float r = std::sqrt(std::max(0.0f, 1.0f - y * y));
        EnvironmentSample s;
        s.wi = Float3(r * std::cos(phi), y, r * std::sin(phi));
        s.radiance = radiance(s.wi, footprint);
        s.pdf = 1.0f / (4.0f * PI);
        return s;
    }

    // The integral of the radiance's luminance in color's working space (the
    // scene's) over the sphere (light selection). Estimated from a fixed set of
    // directions by default.
    virtual float integratedLuminance(prism::color::ColorManagement const& color) const {
        constexpr int count = 256;
        double sum = 0.0;
        for (int i = 0; i < count; ++i) {
            // Fibonacci sphere.
            const float y = 1.0f - 2.0f * (float(i) + 0.5f) / float(count);
            const float r = std::sqrt(std::max(0.0f, 1.0f - y * y));
            const float phi = float(i) * 2.39996322972865332f;
            const Color3 c = radiance(Float3(r * std::cos(phi), y, r * std::sin(phi)));
            const float lum = color.Luminance(c);
            if (isFinite(lum) && lum > 0.0f) sum += lum;
        }
        return float(sum / count * 4.0 * 3.14159265358979323846);
    }

    // UsdLux diffuse and specular multipliers of a dome: its radiance as
    // diffuse and as glossy BSDF lobes see it (the integrator's light lobes;
    // camera rays see the radiance unscaled). Set by the loaders.
    float diffuseFactor = 1.0f;
    float specularFactor = 1.0f;
};

class ConstantColorBackground : public Environment {
    public:
    ConstantColorBackground(ColorTexture* texture) : texture(texture) {}

    Color3 sample(const RayHit& ray_hit) override {
        return texture->sample(0, 0, Float3(0.0f));
    }

    ColorTexture* texture;
};

class GradientBackground : public Environment {
    public:
    GradientBackground(Texture<Color3>* t0, Texture<Color3>* t1) : t0(t0), t1(t1) {}

    Color3 sample(const RayHit& ray_hit) override {
        Float3 d = ray_hit.d.normalize();
        const float t = 0.5f * (d.y() + 1.f);

        // make gradient color
        Float3 c = (1.f - t) * t0->sample(0, 0, Float3(0.f));
        c += t * t1->sample(0, 0, Float3(0.f));
        return c;
    }

    Texture<Color3>* t0;
    Texture<Color3>* t1;
};


// UsdLuxDomeLight's lat-long parameterization (the OpenEXR convention): the
// image's left edge is longitude +pi, its centre longitude 0, and longitude 0
// points into +Z, +pi/2 into +X; the top row is +Y. So the horizontal texture
// coordinate s = (pi - longitude) / 2pi is atan2(x, -z) / 2pi, in [0, 1), and
// t = polar angle from +Y / pi. gpu_environment.hlsl mirrors these.
inline float LatLongS(const Float3& d)
{
    float s = std::atan2(d.x(), -d.z()) / (2.f * PI);
    return s < 0.f ? s + 1.f : s;
}

// The direction of s (as above) and the polar angle's sine and cosine.
inline Float3 LatLongDirection(float s, float sinTheta, float cosTheta)
{
    const float phi = 2.0f * PI * s;
    return Float3(sinTheta * std::sin(phi), cosTheta, -sinTheta * std::cos(phi));
}

class EnvironmentMap : public Environment {
    public:
    // Its sampling distribution weighs texels by color's luminance (the
    // scene's working space).
    EnvironmentMap(Texture<Color3>* texture, Color3 multiplier, prism::color::ColorManagement const& color)
        : texture(texture), multiplier(multiplier) { buildDistribution(color); }

    Color3 sample(const RayHit& ray_hit) override {
        return radiance(ray_hit.d);
    }

    Color3 radiance(const Float3& direction) const override {
        return EnvironmentMap::radiance(direction, prism::DirectionFootprint{});
    }
    Color3 radiance(const Float3& direction, const prism::DirectionFootprint& footprint) const override {
        Float3 d = direction.normalize();
        prism::TextureLookup lookup =
            LatLongLookup(LatLongS(d), std::atan2(std::hypot(d.x(), d.z()), d.y()) / PI, footprint.filtering);
        const float angle = footprint.angularRadius;
        if (imageTexture && angle > 0 && isFinite(angle)) {
            Float3 tangent = cross(std::fabs(d.y()) < .99f ? Float3(0,1,0) : Float3(1,0,0), d).normalize();
            Float3 bitangent = cross(d, tangent);
            const auto derivatives = [&](const Float3& offset, float& ds, float& dt) {
                const Float3 q = (d + angle * offset).normalize();
                ds = LatLongS(q) - lookup.s;
                ds -= std::round(ds);
                dt = std::atan2(std::hypot(q.x(),q.z()),q.y())/PI - lookup.t;
            };
            derivatives(tangent, lookup.dsdx, lookup.dtdx);
            derivatives(bitangent, lookup.dsdy, lookup.dtdy);
            if (std::hypot(d.x(),d.z()) < angle) {
                lookup.dsdx = .5f;
                lookup.dtdx = 0;
                lookup.dsdy = 0;
                lookup.dtdy = angle / PI;
            }
        }
        return lookupRadiance(lookup);
    }
    // The radiance at the map's coordinates (s, t) without a footprint: what
    // radiance() returns for the direction of (s, t) and a zero angular
    // radius, without converting a direction back to the coordinates.
    Color3 radianceAt(float s, float t, prism::TextureFiltering filtering) const {
        return lookupRadiance(LatLongLookup(s, t, filtering));
    }

    EnvironmentSample sampleDirection(unsigned int& seed) const override {
        auto s = sampleLocalDirection(seed);
        s.radiance = radiance(s.wi);
        return s;
    }
    EnvironmentSample sampleDirection(unsigned int& seed, const prism::DirectionFootprint& footprint) const override {
        auto s = sampleLocalDirection(seed);
        s.radiance = radiance(s.wi, footprint);
        return s;
    }
    EnvironmentSample sampleDirectionUniform(const float u[4],
                                             const prism::DirectionFootprint& footprint) const override {
        float st[2];
        auto s = sampleLocalDirection(u, st);
        if (!sampledRadiance(st, footprint, s.radiance)) s.radiance = radiance(s.wi, footprint);
        return s;
    }
    // The radiance of a sample from sampleLocalDirection(u, st) without a
    // footprint (light samples): looked up at the sampled coordinates. The
    // direction it returns maps back to them up to rounding, so this is the
    // radiance a lookup by direction returns there, and the density stays
    // that of the same cell. False with a footprint or without sampled
    // coordinates: the caller looks the radiance up by direction.
    bool sampledRadiance(const float st[2], const prism::DirectionFootprint& footprint, Color3& result) const {
        if (st[0] < 0.0f || footprint.angularRadius > 0.0f) return false;
        result = radianceAt(st[0], st[1], footprint.filtering);
        return true;
    }

    // Sampling remains independent of texture filtering and its memory cache.
    EnvironmentSample sampleLocalDirection(unsigned int& seed) const {
        float u[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        const int count = rowStart.empty() ? 2 : 4;
        for (int i = 0; i < count; ++i) u[i] = rnd(seed);
        return sampleLocalDirection(u);
    }

    // Lookups interpolate bilinearly, so the map is sampled as lookups show
    // it: over its dual cells, each between the centres of two neighbouring
    // rows and columns of texels, where the radiance is the bilinear
    // interpolation of four texels. A cell is found by inverting the
    // distribution's cumulative sums, the row from u[0] and the column within
    // it from u[1] (u[2] and u[3] add their low bits), so stratified sample
    // points stay stratified over the map; the position within the cell
    // follows the bilinear interpolation of its corners' densities, from what
    // is left of u[0] (polar) and u[1] (azimuth). The density of a direction
    // is then proportional to the luminance a lookup returns there, and the
    // radiance over the density is the same everywhere (up to the texels'
    // colours and the uniform mixture). Texels weighted by their own
    // luminance left the ones around a sun at a density hundreds of times
    // below the radiance lookups show in them (speckles); weighting each by
    // the largest luminance of its 3x3 neighbourhood bounded that but put
    // most of a small sun's samples beside it.
    //
    // Row cell 0 lies above the first row's centres and row cell `height`
    // below the last row's (half a texel each; lookups clamp there, so both
    // of its rows are that row); column cell i lies between columns i and
    // i + 1, the last one across the seam. Within a cell the polar position
    // is uniform in the cosine (a constant map is sampled uniformly over the
    // sphere), which differs from the lookup's interpolation in the polar
    // angle by the change of its sine across one row.
    // st (optional): the sample's map coordinates (s, t), or -1 without a
    // distribution (uniform sampling).
    EnvironmentSample sampleLocalDirection(const float u[4], float* st = nullptr) const {
        if (st) st[0] = st[1] = -1.0f;
        if (rowStart.empty()) {
            const float y = 1.0f - 2.0f * u[0];
            const float phi = 2.0f * PI * u[1];
            const float r = std::sqrt(std::max(0.0f, 1.0f-y*y));
            return {Float3(r*std::cos(phi),y,r*std::sin(phi)), Color3(0), 1.0f/(4.0f*PI)};
        }
        float rowFraction = 0.0f;
        float columnFraction = 0.0f;
        uint32_t row, column;
        if (rowGuide.empty()) {
            row = InvertStarts(rowStart.data(), uint32_t(height) + 1u, u[0], u[2], rowFraction);
            column = InvertStarts(columnStart.data() + size_t(row) * width, uint32_t(width), u[1], u[3],
                                  columnFraction);
        } else {
            row = InvertStartsGuided(rowStart.data(), uint32_t(height) + 1u, rowGuide.data(), rowGuideBits, u[0],
                                     u[2], rowFraction);
            column = InvertStartsGuided(columnStart.data() + size_t(row) * width, uint32_t(width),
                                        columnGuide.data() + (size_t(row) << columnGuideBits), columnGuideBits,
                                        u[1], u[3], columnFraction);
        }
        const DomeCell cell = domeCell(row, column);
        const float b = SampleLinear(rowFraction, cell.q[0][0] + cell.q[0][1], cell.q[1][0] + cell.q[1][1]);
        const float a = SampleLinear(columnFraction, cell.q[0][0] + b * (cell.q[1][0] - cell.q[0][0]),
                                     cell.q[0][1] + b * (cell.q[1][1] - cell.q[0][1]));
        float s = (static_cast<float>(column) + 0.5f + a) / width;
        if (s >= 1.0f) s -= 1.0f;
        const double cos0 = rowCells.empty() ? std::cos(cell.theta0) : rowCells[row].cos0;
        const double cos1 = rowCells.empty() ? std::cos(cell.theta1) : rowCells[row].cos1;
        const double cosTheta = cos0 + double(b) * (cos1 - cos0);
        // Keep polar angular detail even when the float y component rounds to
        // +/-1. atan2(xz,y) in directionPdf can still recover the polar angle.
        const float sinTheta = float(std::sqrt(std::max(0.0, 1.0 - cosTheta * cosTheta)));
        EnvironmentSample sample;
        sample.wi = LatLongDirection(s, sinTheta, float(cosTheta));
        sample.pdf = cell.density(a, b);
        if (st) {
            st[0] = s;
            st[1] = float(std::acos(std::clamp(cosTheta, -1.0, 1.0)) / 3.14159265358979323846);
        }
        return sample;
    }

    float directionPdf(const Float3& direction) const override {
        if (texelDensity.empty()) return Environment::directionPdf(direction);
        Float3 d = direction.normalize();
        const float x = LatLongS(d) * width - 0.5f;
        const float columnFloor = std::floor(x);
        const uint32_t column = columnFloor < 0.0f ? uint32_t(width) - 1u
                                                   : std::min(uint32_t(columnFloor), uint32_t(width) - 1u);
        const double theta = std::atan2(std::hypot(double(d.x()), double(d.z())), double(d.y()));
        const uint32_t row = std::min(uint32_t(theta * height / 3.14159265358979323846 + 0.5), uint32_t(height));
        const DomeCell cell = domeCell(row, column);
        const bool cached = !rowCells.empty();
        const double versine0 = cached ? rowCells[row].versine0 : Versine(cell.theta0);
        const double versine1 = cached ? rowCells[row].versine1 : Versine(cell.theta1);
        const double extent = versine1 - versine0;
        const double b = extent > 0.0 ? (Versine(theta) - versine0) / extent : 0.0;
        return cell.density(std::clamp(x - columnFloor, 0.0f, 1.0f), float(std::clamp(b, 0.0, 1.0)));
    }

    // A dual cell of the sampling distribution (sampleLocalDirection).
    struct DomeCell {
        float q[2][2];        // the densities at its corners: [row][column]
        double theta0, theta1; // its polar extent
        float scale;          // its probability over its solid angle and its corners' mean density
        // The density over solid angle at a (azimuth) and b (polar, in the
        // cosine), both in [0, 1].
        float density(float a, float b) const {
            const float top = q[0][0] + a * (q[0][1] - q[0][0]), bottom = q[1][0] + a * (q[1][1] - q[1][0]);
            return scale * (top + b * (bottom - top));
        }
    };
    DomeCell domeCell(uint32_t row, uint32_t column) const {
        constexpr double pi = 3.14159265358979323846;
        DomeCell cell;
        const size_t r0 = size_t(row == 0u ? 0u : row - 1u) * width;
        const size_t r1 = size_t(std::min(row, uint32_t(height) - 1u)) * width;
        const size_t c0 = column, c1 = column + 1u == uint32_t(width) ? 0u : column + 1u;
        cell.q[0][0] = texelDensity[r0 + c0]; cell.q[0][1] = texelDensity[r0 + c1];
        cell.q[1][0] = texelDensity[r1 + c0]; cell.q[1][1] = texelDensity[r1 + c1];
        const bool cached = !rowCells.empty();
        cell.theta0 = cached ? rowCells[row].theta0 : pi * std::max(double(row) - 0.5, 0.0) / height;
        cell.theta1 = cached ? rowCells[row].theta1 : pi * std::min(double(row) + 0.5, double(height)) / height;
        const double mass = StartMass(rowStart.data(), size_t(height) + 1, row) *
                            StartMass(columnStart.data() + size_t(row) * width, size_t(width), column);
        const double mean = 0.25 * (double(cell.q[0][0]) + cell.q[0][1] + cell.q[1][0] + cell.q[1][1]);
        cell.scale = float(mass / ((cached ? rowCells[row].solidAngle : cellSolidAngle(row)) * mean));
        return cell;
    }
    // 1 - cos = 2 sin^2(theta / 2): the cosines' differences near a pole.
    static double Versine(double angle) {
        const double h = std::sin(0.5 * angle);
        return 2.0 * h * h;
    }
    // The solid angle of a dual cell of this row of cells.
    double cellSolidAngle(uint32_t row) const {
        constexpr double pi = 3.14159265358979323846;
        const double theta0 = pi * std::max(double(row) - 0.5, 0.0) / height;
        const double theta1 = pi * std::min(double(row) + 0.5, double(height)) / height;
        // cos(theta0) - cos(theta1), accurate near the poles.
        return (2.0 * pi / width) * 2.0 * std::sin(0.5 * (theta0 + theta1)) * std::sin(0.5 * (theta1 - theta0));
    }
    // x in [0, 1) with a density that goes linearly from p0 at 0 to p1 at 1
    // (both positive), for u in [0, 1). gpu_environment.hlsl mirrors this.
    static float SampleLinear(float u, float p0, float p1) {
        if (p0 == p1) return u;
        const float x = u * (p0 + p1) / (p0 + std::sqrt(p0 * p0 + u * (p1 * p1 - p0 * p0)));
        return std::min(std::max(x, 0.0f), 0.99999994f);
    }

    // The dome's texels and their mip levels in memory, read with trilinear
    // filtering (the level from the lookup's footprint, as a GPU sampler
    // without anisotropy picks it). The texture system's filtered lookup was a
    // large part of the sample time of dome-lit scenes; this one is much
    // cheaper, for differences below the noise of a render. Built at the first lookup, in parallel
    // by rows: a render on a GPU device alone never pays for it. Half floats
    // when every texel fits them (half the memory), floats for skies whose sun
    // does not. PRISM_ENVIRONMENT_LOOKUP=texture keeps the texture system's
    // lookup.
    // IEEE half floats (binary16), to nearest even; FloatToHalf for finite
    // values of at most 65504 in magnitude.
    static float HalfToFloat(uint16_t h) {
        const uint32_t sign = uint32_t(h & 0x8000u) << 16;
        const uint32_t exponent = (h >> 10) & 0x1fu;
        uint32_t mantissa = h & 0x3ffu;
        if (exponent == 0u) {
            if (mantissa == 0u) return std::bit_cast<float>(sign);
            uint32_t shift = 0u;
            while ((mantissa & 0x400u) == 0u) {
                mantissa <<= 1;
                ++shift;
            }
            return std::bit_cast<float>(sign | ((113u - shift) << 23) | ((mantissa & 0x3ffu) << 13));
        }
        if (exponent == 31u) return std::bit_cast<float>(sign | 0x7f800000u | (mantissa << 13));
        return std::bit_cast<float>(sign | ((exponent + 112u) << 23) | (mantissa << 13));
    }
    static uint16_t FloatToHalf(float f) {
        uint32_t x = std::bit_cast<uint32_t>(f);
        const uint32_t sign = (x >> 16) & 0x8000u;
        x &= 0x7fffffffu;
        if (x >= 0x47800000u) return uint16_t(sign | 0x7c00u);
        if (x < 0x38800000u) {
            if (x < 0x33000000u) return uint16_t(sign);
            const uint32_t shift = 126u - (x >> 23);
            const uint32_t mantissa = (x & 0x7fffffu) | 0x800000u;
            uint32_t r = mantissa >> shift;
            const uint32_t rest = mantissa & ((1u << shift) - 1u), halfway = 1u << (shift - 1u);
            if (rest > halfway || (rest == halfway && (r & 1u))) ++r;
            return uint16_t(sign | r);
        }
        uint32_t r = (x - 0x38000000u) >> 13;
        const uint32_t rest = x & 0x1fffu;
        if (rest > 0x1000u || (rest == 0x1000u && (r & 1u))) ++r;
        return uint16_t(sign | r);
    }
    struct DomeLevel {
        int width = 0, height = 0;
        std::vector<float> wide;
        std::vector<uint16_t> half;
        Color3 bilinear(float s, float t) const {
            const float x = s * float(width) - 0.5f, y = t * float(height) - 0.5f;
            const float fx0 = std::floor(x), fy0 = std::floor(y);
            const float fx = x - fx0, fy = y - fy0;
            // Columns wrap; one already in the row needs no division.
            int x0 = int(fx0);
            if (x0 < 0 || x0 >= width) {
                x0 %= width;
                if (x0 < 0) x0 += width;
            }
            const int x1 = x0 + 1 == width ? 0 : x0 + 1;
            const int y0 = std::clamp(int(fy0), 0, height - 1), y1 = std::clamp(int(fy0) + 1, 0, height - 1);
            const size_t r0 = size_t(y0) * width * 3, r1 = size_t(y1) * width * 3;
            const size_t i00 = r0 + size_t(x0) * 3, i01 = r0 + size_t(x1) * 3;
            const size_t i10 = r1 + size_t(x0) * 3, i11 = r1 + size_t(x1) * 3;
            // The storage is chosen once per lookup, not per texel read.
            const auto blend = [&](auto const* texels, auto read) {
                Color3 result;
                for (int c = 0; c < 3; ++c) {
                    const float a = read(texels[i00 + c]), b = read(texels[i01 + c]);
                    const float d = read(texels[i10 + c]), e = read(texels[i11 + c]);
                    const float top = a + fx * (b - a), bottom = d + fx * (e - d);
                    result[c] = top + fy * (bottom - top);
                }
                return result;
            };
            if (half.empty()) return blend(wide.data(), [](float v) { return v; });
            return blend(half.data(), [](uint16_t h) { return HalfToFloat(h); });
        }
    };
    struct DomeLevels {
        std::once_flag once;
        // Set once the build has run (valid or not): lookups then skip
        // std::call_once, which can cost a thread-local access and a library
        // call each time.
        std::atomic<bool> built{false};
        std::atomic<bool> valid{false};
        std::vector<DomeLevel> levels;
        std::atomic<size_t> bytes{0};
        Color3 lookup(float s, float t, float lod) const {
            lod = std::min(lod, float(levels.size() - 1));
            const int base = int(lod);
            const float f = lod - float(base);
            Color3 result = levels[size_t(base)].bilinear(s, t);
            if (f > 0.0f && size_t(base) + 1 < levels.size())
                result = result * (1.0f - f) + levels[size_t(base) + 1].bilinear(s, t) * f;
            return result;
        }
        PRISM_INTERNAL_API void build(ImageTexture<Color3> const& image);
    };
    // Shared by the copies of a map; null for a map without an image.
    std::shared_ptr<DomeLevels> levelsState;
    // False: the texture system's lookup (PRISM_ENVIRONMENT_LOOKUP=texture).
    bool lookupInMemory = LookupInMemory();
    static PRISM_INTERNAL_API bool LookupInMemory();
    const DomeLevels* domeLevels(ImageTexture<Color3> const& image) const {
        if (!levelsState || !lookupInMemory) return nullptr;
        // Isolated: the first lookup comes from a render task, and a thread
        // waiting for the build's own loops must not pick up another render
        // task, whose lookup would wait on this same flag.
        if (!levelsState->built.load(std::memory_order_acquire))
            std::call_once(levelsState->once, [&] {
                tbb::this_task_arena::isolate([&] { levelsState->build(image); });
                levelsState->built.store(true, std::memory_order_release);
            });
        return levelsState->valid ? levelsState.get() : nullptr;
    }

    // The passes over the texels run in parallel by rows (the tables of a
    // large sky are on the first render's critical path); every sum is added
    // up in texel order afterwards, so the tables are those of a serial build.
    PRISM_INTERNAL_API void buildDistribution(prism::color::ColorManagement const& color);

    // Cumulative distributions in 32-bit fixed point: starts[i] is the sum of
    // the masses before entry i in units of 2^-32, starts[0] = 0, and every
    // entry keeps a mass of at least one unit (the last one ends at 2^32).
    static std::vector<uint32_t> QuantizeStarts(const double* masses, size_t n);

    // The probability of entry i of QuantizeStarts' distribution.
    static double StartMass(const uint32_t* starts, size_t n, size_t i) {
        const uint64_t end = i + 1 < n ? uint64_t(starts[i + 1]) : (uint64_t(1) << 32);
        return double(end - starts[i]) / 4294967296.0;
    }

    // The entry of QuantizeStarts' distribution for the sample number u, on
    // the sampler's 24-bit grid, extended by the top bits of `low` (another
    // 24-bit number): x = u + low / 2^24 in units of 2^-48. `fraction` is
    // where x lies within the entry, in [0, 1). gpu_environment.hlsl mirrors this.
    static uint32_t InvertStarts(const uint32_t* starts, uint32_t n, float u, float low, float& fraction) {
        const uint32_t k = std::min<uint32_t>(uint32_t(u * 16777216.0f), 16777215u);
        const uint32_t kLow = std::min<uint32_t>(uint32_t(low * 16777216.0f), 16777215u);
        const uint32_t x = (k << 8u) | (kLow >> 16u);
        // The last entry whose start is <= x (starts[0] = 0 <= x): the count
        // of starts <= x, less one, found without branches on the data (a
        // random search mispredicts half of them).
        const uint32_t* base = starts;
        for (uint32_t len = n; len > 1u;) {
            const uint32_t half = len >> 1u;
            base = base[half] <= x ? base + half : base;
            len -= half;
        }
        const uint32_t lo = uint32_t(base - starts);
        const uint32_t mass = (lo + 1u < n ? starts[lo + 1u] : 0u) - starts[lo];  // 2^32 wraps to 0
        const float massF = mass == 0u ? 4294967296.0f : float(mass);
        fraction = (float(x - starts[lo]) + float(kLow & 0xffffu) / 65536.0f) / massF;
        fraction = std::min(fraction, 0.99999994f);
        return lo;
    }

    // InvertStarts through a guide table (BuildGuide), with the same result:
    // the top `bits` bits of x pick a bucket whose guide entries bound the
    // entry, so the search reads a few neighbouring starts instead of
    // walking the whole table (a 4096-entry row is twelve dependent reads,
    // most of them cache misses on a large dome).
    static uint32_t InvertStartsGuided(const uint32_t* starts, uint32_t n, const uint32_t* guide, uint32_t bits,
                                       float u, float low, float& fraction) {
        const uint32_t k = std::min<uint32_t>(uint32_t(u * 16777216.0f), 16777215u);
        const uint32_t kLow = std::min<uint32_t>(uint32_t(low * 16777216.0f), 16777215u);
        const uint32_t x = (k << 8u) | (kLow >> 16u);
        const uint32_t bucket = bits == 0u ? 0u : x >> (32u - bits);
        const uint32_t first = guide[bucket];
        const uint32_t last = bucket + 1u < (1u << bits) ? guide[bucket + 1u] : n - 1u;
        // starts[first] <= x and the entry is at most `last` (see BuildGuide).
        const uint32_t* base = starts + first;
        for (uint32_t len = last - first + 1u; len > 1u;) {
            const uint32_t half = len >> 1u;
            base = base[half] <= x ? base + half : base;
            len -= half;
        }
        const uint32_t lo = uint32_t(base - starts);
        const uint32_t mass = (lo + 1u < n ? starts[lo + 1u] : 0u) - starts[lo];  // 2^32 wraps to 0
        const float massF = mass == 0u ? 4294967296.0f : float(mass);
        fraction = (float(x - starts[lo]) + float(kLow & 0xffffu) / 65536.0f) / massF;
        fraction = std::min(fraction, 0.99999994f);
        return lo;
    }
    // The guide of a distribution of n entries: entry j is the last entry
    // whose start is <= j * 2^(32 - bits), the lower bound of bucket j's
    // search; bucket j's x lie below (j + 1) * 2^(32 - bits), so its entry
    // is at most guide[j + 1] (the last bucket: n - 1).
    static void BuildGuide(const uint32_t* starts, uint32_t n, uint32_t bits, uint32_t* guide) {
        uint32_t entry = 0u;
        for (uint32_t j = 0u; j < (1u << bits); ++j) {
            const uint64_t bound = uint64_t(j) << (32u - bits);
            while (entry + 1u < n && starts[entry + 1u] <= bound) ++entry;
            guide[j] = entry;
        }
    }
    // About eight entries per bucket.
    static uint32_t GuideBits(uint32_t n) {
        uint32_t bits = 0u;
        while (bits < 20u && (uint64_t(16) << bits) <= n) ++bits;
        return bits;
    }

    // Memory held by the sampling tables.
    size_t importanceBytes() const {
        // With the texels kept for lookups, once built (domeLevels).
        return texelDensity.capacity() * sizeof(float) +
            (rowStart.capacity() + columnStart.capacity() + rowGuide.capacity() + columnGuide.capacity()) *
                sizeof(uint32_t) + rowCells.capacity() * sizeof(RowCell) +
            (levelsState ? levelsState->bytes.load() : size_t(0));
    }

    float integratedLuminance(prism::color::ColorManagement const& color) const override {
        return luminanceIntegral > 0.0f ? luminanceIntegral : Environment::integratedLuminance(color);
    }

    Texture<Color3>* texture;
    // texture as an image (null otherwise), resolved once by buildDistribution
    // rather than by a cast per lookup.
    ImageTexture<Color3>* imageTexture = nullptr;
    Color3 multiplier;
    float exposure;
    float luminanceIntegral = 0.0f;
    int width = 0, height = 0;
    // The sampling density over solid angle at the texels' centres
    // (sampleLocalDirection interpolates it).
    std::vector<float> texelDensity;
    // The sampling distribution (QuantizeStarts) over the map's dual cells:
    // over the height + 1 rows of cells, then over each row's width cells.
    std::vector<uint32_t> rowStart, columnStart;
    // CPU sampling only: their guide tables (BuildGuide; columns: 2^columnGuideBits
    // entries per row) and each row of cells' polar extent, its cosines and
    // its solid angle (as domeCell and cellSolidAngle compute them), and the
    // versines of its polar extent (directionPdf). Empty: the tables are
    // searched and the values computed per sample.
    std::vector<uint32_t> rowGuide, columnGuide;
    uint32_t rowGuideBits = 0u, columnGuideBits = 0u;
    struct RowCell {
        double theta0, theta1, cos0, cos1, solidAngle, versine0, versine1;
    };
    std::vector<RowCell> rowCells;
private:
    float texelSolidAngle(int y) const;

    static prism::TextureLookup LatLongLookup(float s, float t, prism::TextureFiltering filtering) {
        prism::TextureLookup lookup{};
        lookup.s = s; lookup.t = t;
        lookup.wrapS = prism::TextureWrap::Periodic;
        lookup.wrapT = prism::TextureWrap::Clamp;
        lookup.filtering = filtering;
        return lookup;
    }
    // The radiance of a lat-long lookup (its derivatives: the footprint).
    Color3 lookupRadiance(prism::TextureLookup const& lookup) const {
        Color3 result;
        if (auto* image = imageTexture; image && image->width > 0 && image->height > 0) {
            if (const DomeLevels* levels = domeLevels(*image)) {
                // Anisotropic, as the GPU samplers (16 probes at most): the
                // level from the footprint's extent along its major axis
                // divided among the probes, which lie along that axis. A
                // lat-long footprint stretches along s towards the poles.
                float lod = 0.0f, majorS = 0.0f, majorT = 0.0f;
                int probes = 1;
                if (lookup.filtering == prism::TextureFiltering::Filtered) {
                    const float px = std::hypot(lookup.dsdx * float(width), lookup.dtdx * float(height));
                    const float py = std::hypot(lookup.dsdy * float(width), lookup.dtdy * float(height));
                    const float major = std::max(px, py), minor = std::min(px, py);
                    if (major > 1.0f && isFinite(major)) {
                        const float stretch = major / std::max(minor, major / 16.0f);
                        probes = int(std::clamp(std::ceil(stretch), 2.0f, 16.0f));
                        lod = std::max(0.0f, std::log2(major / float(probes)));
                        // A nearly round footprint: one probe at the level of two (gpu_latlong_filtered).
                        if (stretch < 1.5f) probes = 1;
                        majorS = px >= py ? lookup.dsdx : lookup.dsdy;
                        majorT = px >= py ? lookup.dtdx : lookup.dtdy;
                    }
                }
                if (probes == 1) {
                    result = multiplier * levels->lookup(lookup.s, lookup.t, lod);
                } else {
                    Color3 sum(0.0f);
                    for (int i = 0; i < probes; ++i) {
                        const float o = (float(i) + 0.5f) / float(probes) - 0.5f;
                        sum += levels->lookup(lookup.s + o * majorS, lookup.t + o * majorT, lod);
                    }
                    result = multiplier * (sum * (1.0f / float(probes)));
                }
            } else {
                result = multiplier * image->lookup(lookup);
            }
        } else {
            result = multiplier * texture->sampleInterp(lookup.s,
                std::min(lookup.t, std::nextafter(1.0f, 0.0f)), Float3(0.f));
        }
        for (int i = 0; i < 3; ++i)
            if (!isFinite(result[i]) || result[i] < 0) result[i] = 0;
        return result;
    }
};

// Lat-long environment with a row-major world-to-environment linear transform.
// The solid-angle Jacobian keeps PDFs correct even when authored transforms
// contain scale or shear.
class TransformedEnvironmentMap : public EnvironmentMap {
public:
    TransformedEnvironmentMap(Texture<Color3>* texture, Color3 multiplier,
        std::array<float, 9> worldToEnvironment, prism::color::ColorManagement const& color)
        : EnvironmentMap(texture, multiplier, color), m(worldToEnvironment) { invert(); }

    // Read-only views for render devices that mirror the environment.
    const std::array<float, 9>& worldToEnvironment() const { return m; }
    const std::array<float, 9>& environmentToWorld() const { return inv; }
    float transformDeterminant() const { return det; }

    Color3 radiance(const Float3& world) const override {
        return EnvironmentMap::radiance(apply(m, world).normalize());
    }
    Color3 radiance(const Float3& world, const prism::DirectionFootprint& footprint) const override {
        const Float3 local = apply(m, world).normalize();
        auto transformed = footprint;
        if (footprint.angularRadius > 0) {
            const Float3 d = world.normalize();
            const Float3 t = cross(std::fabs(d.y()) < .99f ? Float3(0,1,0) : Float3(1,0,0), d).normalize();
            const Float3 b = cross(d,t);
            transformed.angularRadius = std::max(
                (apply(m,d+footprint.angularRadius*t).normalize()-local).length(),
                (apply(m,d+footprint.angularRadius*b).normalize()-local).length());
        }
        return EnvironmentMap::radiance(local, transformed);
    }
    Color3 sample(const RayHit& hit) override { return radiance(hit.d); }
    EnvironmentSample sampleDirection(unsigned int& seed) const override {
        EnvironmentSample s = sampleLocalDirection(seed);
        const Float3 local = s.wi;
        s.wi = apply(inv, local).normalize();
        s.radiance = radiance(s.wi);
        s.pdf *= localPerWorldJacobian(s.wi);
        return s;
    }
    EnvironmentSample sampleDirection(unsigned int& seed, const prism::DirectionFootprint& footprint) const override {
        EnvironmentSample s = sampleLocalDirection(seed);
        s.wi = apply(inv, s.wi).normalize();
        s.radiance = radiance(s.wi, footprint);
        s.pdf *= localPerWorldJacobian(s.wi);
        return s;
    }
    EnvironmentSample sampleDirectionUniform(const float u[4],
                                             const prism::DirectionFootprint& footprint) const override {
        float st[2];
        EnvironmentSample s = sampleLocalDirection(u, st);
        s.wi = apply(inv, s.wi).normalize();
        if (!sampledRadiance(st, footprint, s.radiance)) s.radiance = radiance(s.wi, footprint);
        s.pdf *= localPerWorldJacobian(s.wi);
        return s;
    }
    float directionPdf(const Float3& world) const override {
        const Float3 transformed = apply(m, world);
        if (transformed.is_zero()) return 0.0f;
        return EnvironmentMap::directionPdf(transformed.normalize()) * localPerWorldJacobian(world.normalize());
    }
private:
    static Float3 apply(const std::array<float,9>& a, const Float3& v) {
        return {a[0]*v.x()+a[1]*v.y()+a[2]*v.z(), a[3]*v.x()+a[4]*v.y()+a[5]*v.z(), a[6]*v.x()+a[7]*v.y()+a[8]*v.z()};
    }
    float localPerWorldJacobian(const Float3& world) const {
        const float length = apply(m, world).length();
        return length > 0.0f ? std::fabs(det) / (length*length*length) : 0.0f;
    }
    PRISM_INTERNAL_API void invert();
    std::array<float,9> m, inv{};
    float det=1.0f;
};

class CylindricalEnvironmentMap : public Environment {
    public:
    CylindricalEnvironmentMap(Texture<Color3>* texture) : texture(texture) {}

    Color3 sample(const RayHit& ray_hit) override {
        // Y is up, swap x for y and z for x
        Float3 d = ray_hit.d.normalize();
        float lon = std::atan2f(d.z(), d.x());
        float lat = std::acosf(d.y());

        // wrap around full circle if negative
        lon = lon < 0.f ? lon + (2.f * PI) : lon;

        // map theta and phi to u and v texturecoordinates in [0,1] x [0,1] range
        float u = 1.f - (lon / (2.f * PI));
        float v = lat / PI;

        return 2.f * texture->sampleInterp(u, v, Float3(0.f));
    }

    Texture<Color3>* texture;
};

// Several environments lit at once (multiple dome lights): radiance is their
// sum, and sampling picks one of them by integrated luminance, so the
// density is the mixture of theirs.
class CompositeEnvironment : public Environment {
public:
    // Selection weighs the parts by their luminance in color's working space.
    PRISM_INTERNAL_API CompositeEnvironment(std::vector<const Environment*> environments,
                                            prism::color::ColorManagement const& color);

    Color3 sample(const RayHit& hit) override { return radiance(hit.d); }
    Color3 radiance(const Float3& direction) const override {
        Color3 sum(0.0f);
        for (auto const* part : parts) sum += part->radiance(direction);
        return sum;
    }
    Color3 radiance(const Float3& direction, const prism::DirectionFootprint& footprint) const override {
        Color3 sum(0.0f);
        for (auto const* part : parts) sum += part->radiance(direction, footprint);
        return sum;
    }
    EnvironmentSample sampleDirection(unsigned int& seed, const prism::DirectionFootprint& footprint) const override {
        const float u[4] = {rnd(seed), rnd(seed), rnd(seed), rnd(seed)};
        return sampleDirectionUniform(u, footprint);
    }
    EnvironmentSample sampleDirection(unsigned int& seed) const override {
        return sampleDirection(seed, prism::DirectionFootprint{});
    }
    // u[0] picks the environment and is rescaled for its own sampling.
    EnvironmentSample sampleDirectionUniform(const float u[4],
                                             const prism::DirectionFootprint& footprint) const override {
        size_t chosen = parts.size() - 1;
        float start = 0.0f;
        for (size_t i = 0; i < parts.size(); ++i) {
            if (u[0] < start + weights[i] || i + 1 == parts.size()) { chosen = i; break; }
            start += weights[i];
        }
        float rescaled[4] = {u[0], u[1], u[2], u[3]};
        if (weights[chosen] > 0.0f)
            rescaled[0] = std::clamp((u[0] - start) / weights[chosen], 0.0f, std::nextafter(1.0f, 0.0f));
        EnvironmentSample s = parts[chosen]->sampleDirectionUniform(rescaled, footprint);
        s.radiance = radiance(s.wi, footprint);
        s.pdf = directionPdf(s.wi);
        return s;
    }
    float directionPdf(const Float3& direction) const override {
        float pdf = 0.0f;
        for (size_t i = 0; i < parts.size(); ++i)
            if (weights[i] > 0.0f) pdf += weights[i] * parts[i]->directionPdf(direction);
        return pdf;
    }
    float integratedLuminance(prism::color::ColorManagement const& color) const override {
        float sum = 0.0f;
        for (auto const* part : parts) sum += part->integratedLuminance(color);
        return sum;
    }

    std::vector<const Environment*> parts;
    std::vector<float> weights; // selection probabilities
};

// Whether an environment (or a part of a composite) has diffuse or specular
// multipliers other than 1.
bool EnvironmentHasLobes(Environment const* environment);

// The radiance from `direction` as diffuse and as glossy lobes see it: each
// dome's radiance times its diffuseFactor / specularFactor, summed.
inline void EnvironmentRadianceLobes(Environment const* environment, Float3 const& direction,
                                     prism::DirectionFootprint const& footprint, Color3* diffuse, Color3* specular)
{
    *diffuse = Color3(0.0f);
    *specular = Color3(0.0f);
    if (!environment) return;
    auto add = [&](Environment const* part) {
        const Color3 radiance = part->radiance(direction, footprint);
        *diffuse += radiance * part->diffuseFactor;
        *specular += radiance * part->specularFactor;
    };
    if (auto const* composite = dynamic_cast<CompositeEnvironment const*>(environment))
        for (auto const* part : composite->parts) add(part);
    else
        add(environment);
}
