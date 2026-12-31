#pragma once

// Test helper: lists of the targets light paths are aimed at
// (shaders/integrator/caustic.h), made by hand. Include after hlsl_math.h.

#include "integrator/caustic.h"
#include "device/light_table.h"

#include <cmath>
#include <cstddef>
#include <random>
#include <vector>

// Targets as a backend gives them (caustic.h): spheres, cells of light 0, and
// the discs of distant lights.
struct AimList {
    std::vector<float4> entries;

    uint causticAimTargets() const { return entries.empty() ? 0u : asuint(entries[0].x); }
    float4 causticAimEntry(uint i) const { return entries[i]; }
    uint causticSunList() const { return entries.empty() ? 0u : asuint(entries[0].w); }
};

inline AimList Aim(std::vector<float4> const& spheres, bool leftOut = false)
{
    AimList aim;
    aim.entries.push_back(float4(asfloat(uint(spheres.size())), asfloat(0u), asfloat(leftOut ? 1u : 0u), 0.0f));
    aim.entries.insert(aim.entries.end(), spheres.begin(), spheres.end());
    return aim;
}

// The same with cells for every target seen from light 0: random
// probabilities, some cells a hundred times others.
inline AimList WithCells(AimList aim, float3 from)
{
    std::mt19937 generator(11);
    std::uniform_real_distribution<double> uniform(0.0, 1.0);
    const uint targets = aim.causticAimTargets();
    aim.entries[0].y = asfloat(targets);
    std::vector<float4> cells;
    for (uint j = 0u; j < targets; ++j)
        aim.entries.push_back(float4(asfloat(1u + 2u * targets + j), asfloat(1u), 0.0f, 0.0f));
    for (uint j = 0u; j < targets; ++j) {
        const float3 axis = xyz(aim.entries[1u + j]) - from;
        const float3 size(std::abs(axis.x), std::abs(axis.y), std::abs(axis.z));
        const uint fixed = size.x <= size.y && size.x <= size.z ? 0u : size.y <= size.z ? 1u : 2u;
        aim.entries.push_back(float4(asfloat(0u), asfloat(j), asfloat(1u + 3u * targets + j * kCausticAimCells),
                                     asfloat(fixed)));
        std::vector<double> pmf(kCausticAimCells);
        double sum = 0.0;
        for (double& p : pmf) sum += p = std::pow(100.0, uniform(generator));
        for (double& p : pmf) p /= sum;
        const std::vector<float4> table = prism::device::BuildAliasTable(pmf);
        cells.insert(cells.end(), table.begin(), table.end());
    }
    aim.entries.insert(aim.entries.end(), cells.begin(), cells.end());
    return aim;
}

// The same with the discs that distant lights' paths start on, behind the
// rest: half of the light paths that are not the scene's by area, half evenly.
// `share`: causticSunShare.
inline AimList WithDiscs(AimList aim, std::vector<float4> const& spheres, float share = 1.0f)
{
    if (aim.entries.empty()) aim.entries.push_back(float4(0.0f, 0.0f, 0.0f, 0.0f));
    if (spheres.empty()) return aim;
    aim.entries[0].w = asfloat(uint(aim.entries.size()));
    aim.entries.push_back(float4(asfloat(uint(spheres.size())), share, 0.0f, 0.0f));
    double area = 0.0, before = kCausticAimBase;
    for (float4 const& s : spheres) area += double(s.w) * s.w;
    for (float4 const& s : spheres) {
        const double r2 = double(s.w) * s.w;
        const double share = (1.0 - kCausticAimBase) * (0.5 * r2 / area + 0.5 / double(spheres.size()));
        before += share;
        aim.entries.push_back(s);
        aim.entries.push_back(float4(float(share), float(share / (3.14159265358979323846 * r2)), float(before), 0.0f));
    }
    return aim;
}
