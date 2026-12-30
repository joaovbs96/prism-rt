#pragma once

// Test helper: lists of the targets light paths are aimed at
// (shaders/integrator/caustic.h), made by hand. Include after hlsl_math.h.

#include "integrator/caustic.h"
#include "device/light_table.h"

#include <cmath>
#include <cstddef>
#include <random>
#include <vector>

// Targets as a backend gives them (caustic.h): spheres, and cells of light 0.
struct AimList {
    std::vector<float4> entries;

    uint causticAimTargets() const { return entries.empty() ? 0u : asuint(entries[0].x); }
    float4 causticAimEntry(uint i) const { return entries[i]; }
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
