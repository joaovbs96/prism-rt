#pragma once

// Test helper: queries of caustic_sun_kernel.hlsl and the C++ code's answers to
// them, for lights of every angle, near and far from the origin, along the axes
// and not, over lists of discs that overlap, and lines nearly along the axes or
// in a face of the scene's box. Include after hlsl_math.h.

#include "caustic_aim_lists.h"
#include "integrator/caustic.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace sun_queries {

// As in the kernel.
struct Query {
    float4 random, x, w, p, d;
};
struct Result {
    float4 p, w, weight, start, enters;
};
static_assert(sizeof(Query) == 80 && sizeof(Result) == 80);

struct Queries {
    std::vector<float4> entries;
    std::vector<LightRecord> lights;
    std::vector<Query> queries;
    std::vector<Result> results;   // the CPU's
    std::vector<float> steps;      // per light: a rounding step at its place, some times over
    std::vector<float> most;       // per query: the largest weight that a path from its disc may have
};

template <typename Backend>
Result Answer(Backend const& backend, LightRecord const& light, Query const& q)
{
    const CausticEmission e = sampleCausticSun(backend, light, float2(q.random.x, q.random.y),
                                               float2(q.random.z, q.random.w), q.x.w);
    const CausticSunStart drawn = causticSunStart(light, e.p, e.w), enters = causticSunStart(light, xyz(q.p), xyz(q.d));
    return {float4(e.p, asfloat((e.valid ? 1u : 0u) | (e.delta ? 2u : 0u))), float4(e.w, e.delta ? 0.0f : e.density),
            float4(e.weight, causticSunDensity(backend, light, xyz(q.x), xyz(q.w))),
            float4(drawn.origin, asfloat(drawn.valid ? 1u : 0u)), float4(enters.origin, asfloat(enters.valid ? 1u : 0u))};
}

inline Queries Make()
{
    std::mt19937 generator(29);
    std::uniform_real_distribution<float> uniform(0.0f, std::nextafter(1.0f, 0.0f));
    auto next = [&] { return uniform(generator); };
    auto coordinate = [&](float reach) { return (2.0f * next() - 1.0f) * reach; };
    const float tiny[] = {0.0f, -0.0f, 1e-9f, -1e-7f, 9.9e-7f, -1.1e-6f, 1e-5f, 1e-3f};
    Queries all;
    for (const double degrees : {0.0, 0.005, 0.53, 40.0, 360.0})
        for (const float away : {0.0f, 100.0f, 10000.0f})
            for (const float3 travel : {float3(0.4f, -1.0f, -0.3f), float3(0.0f, -1.0f, 0.0f), float3(1.0f, 0.0f, 0.0f)})
                for (int objects = 0; objects < 3; ++objects) {
                    const float size = away > 1000.0f ? 10.0f : 1.0f;
                    const float3 centre(away, 0.5f * away, -away), half(3.0f * size, size, 2.0f * size);
                    LightRecord light{};
                    light.info = uint4(kLightDistant, 0u, kLightTextureNone, 0u);
                    light.p0 = float4(centre, length(half));
                    const double quarter = degrees * 3.14159265358979323846 / 720.0;
                    light.u = float4(float(2.0 * std::sin(quarter) * std::sin(quarter)), 0.0f, 0.0f, float(std::cos(2.0 * quarter)));
                    light.v = float4(half, 0.0f);
                    light.n = float4(normalize(travel), 1.0f);
                    light.radiance = float4(2.0f, 3.0f, 4.0f, 0.0f);
                    light.lobes = float4(1.0f, 1.0f, 1.0f, 1.0f);
                    auto at = [&](float x, float y, float z, float r) { return float4(centre + float3(x, y, z) * size, r * size); };
                    std::vector<float4> discs;
                    if (objects > 0) discs = {at(1.0f, 0.0f, 0.5f, 0.3f)};
                    if (objects > 1)
                        discs.insert(discs.end(), {at(1.2f, 0.1f, 0.4f, 0.25f), at(0.9f, -0.5f, 0.6f, 0.5f),
                                                   at(-1.5f, 0.2f, 0.0f, 0.1f), at(1.0f, 0.05f, 0.5f, 0.05f)});
                    const AimList list = WithDiscs({}, discs, 0.25f);
                    const uint first = uint(all.entries.size()), index = uint(all.lights.size());
                    all.entries.insert(all.entries.end(), list.entries.begin(), list.entries.end());
                    all.lights.push_back(light);
                    all.steps.push_back(4e-6f * (away + 4.0f * size));
                    for (int i = 0; i < 1024; ++i) {
                        Query q;
                        q.random = float4(next(), next(), next(), next());
                        const float choice = next();
                        const CausticEmission e = sampleCausticSun(list, light, float2(q.random.x, q.random.y),
                                                                   float2(q.random.z, q.random.w), choice);
                        // Another point of the line, as the path tracer has it.
                        q.x = float4(e.p + e.w * coordinate(light.p0.w), choice);
                        q.w = float4(e.w, asfloat(first));
                        float3 d(coordinate(1.0f), coordinate(1.0f), coordinate(1.0f));
                        const int kind = i / 8 % 4;
                        if (kind > 0) d.x = tiny[i % 8];
                        if (kind > 1) d.z = tiny[i / 32 % 8];
                        if (kind == 3) d.y = i & 1 ? -1.0f : 1.0f;
                        d = length(d) > 1e-2f ? normalize(d) : float3(0.0f, -1.0f, 0.0f);
                        float3 p = centre + float3(coordinate(1.1f), coordinate(1.1f), coordinate(1.1f)) * half;
                        if (i % 11 == 0) p.x = centre.x + half.x;
                        if (i % 13 == 0) p.y = centre.y - half.y;
                        q.p = float4(p, asfloat(index));
                        q.d = float4(d, 0.0f);
                        // The disc's own density alone gives the largest weight.
                        double own = (discs.empty() ? 1.0 : double(kCausticAimBase)) / (3.14159265358979323846 * light.p0.w * light.p0.w);
                        if (!discs.empty() && !(choice < kCausticAimBase))
                            for (size_t k = 0; k < discs.size(); ++k) {
                                const float4 share = list.entries[list.causticSunList() + 2u + 2u * k];
                                own = share.y;
                                if (choice < share.z) break;
                            }
                        const double solid = light.u.x > 0.0f ? 2.0 * 3.14159265358979323846 * light.u.x : 1.0;
                        all.most.push_back(float(light.radiance.x * solid / own));
                        all.queries.push_back(q);
                        all.results.push_back(Answer(list, light, q));
                    }
                }
    return all;
}

// The number of failed checks. A line on a rim of a disc or in a face of the
// box may fall on either side.
inline int Compare(std::string const& name, Queries const& all, Result const* results)
{
    int failures = 0;
    auto check = [&](bool ok, std::string const& what) {
        if (ok) return;
        std::cerr << "FAILED: " << name << ": " << what << "\n";
        ++failures;
    };
    auto finite = [](float v) { return (std::bit_cast<uint32_t>(v) & 0x7f800000u) != 0x7f800000u; };
    auto finite3 = [&](float4 v) { return finite(v.x) && finite(v.y) && finite(v.z); };
    const size_t count = all.queries.size();
    size_t bad = 0, rims = 0, faces = 0, heavy = 0, deltas = 0, moved = 0, starts = 0, valid = 0, entered = 0;
    float error = 0.0f;
    for (size_t i = 0; i < count; ++i) {
        Result const &a = all.results[i], &b = results[i];
        const uint index = asuint(all.queries[i].p.w);
        const float step = all.steps[index];
        auto near = [&](float4 u, float4 v, float limit) { return length(xyz(u) - xyz(v)) <= limit; };
        auto off = [&](float u, float v) {
            const float e = std::abs(u - v) / std::max(std::abs(u), 1e-30f);
            if (e > 1e-3f) return true;
            error = std::max(error, e);
            return false;
        };
        deltas += ((asuint(a.p.w) ^ asuint(b.p.w)) & 2u) != 0u;
        bad += !finite(b.w.w) || !finite(b.weight.w);
        bool rim = ((asuint(a.p.w) ^ asuint(b.p.w)) & 1u) != 0u || off(a.weight.w, b.weight.w);
        if ((asuint(b.p.w) & 1u) != 0u) {
            ++valid;
            bad += !finite3(b.p) || !finite3(b.w) || !finite3(b.weight);
            heavy += !(b.weight.x <= 1.01f * all.most[i]);
            moved += !near(a.p, b.p, step) || !near(a.w, b.w, 1e-5f);
            if ((asuint(a.p.w) & 1u) != 0u) rim = rim || off(a.weight.x, b.weight.x) || off(a.w.w, b.w.w);
        }
        rims += rim;
        auto start = [&](float4 u, float4 v) {
            if (asuint(u.w) != asuint(v.w)) {
                ++faces;
                return;
            }
            if (asuint(v.w) == 0u) return;
            ++entered;
            bad += !finite3(v);
            starts += !near(u, v, 4.0f * step);
        };
        start(a.start, b.start);
        start(a.enters, b.enters);
    }
    std::cout << name << ": " << count << " queries, " << valid << " light paths, " << rims << " on a rim, " << entered
              << " starts, " << faces << " in a face, largest relative error of the others " << error << "\n";
    check(bad == 0, std::to_string(bad) + " values are not finite");
    check(deltas == 0, std::to_string(deltas) + " parallel lights differ");
    check(heavy == 0, std::to_string(heavy) + " light paths weigh more than their disc allows");
    check(moved == 0, std::to_string(moved) + " light paths lie elsewhere");
    check(rims <= count / 200, std::to_string(rims) + " densities or weights differ");
    check(valid > count * 9 / 10, "too few light paths");
    check(faces <= count / 100, std::to_string(faces) + " lines enter the box on one side alone");
    check(starts <= count / 500, std::to_string(starts) + " starts differ");
    check(entered > count, "too few starts");
    return failures;
}

} // namespace sun_queries
