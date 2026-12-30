// The density of aimed light paths (causticAimDensity,
// shaders/integrator/caustic.h) on Vulkan: caustic_aim_kernel.hlsl (SPIR-V from
// DXC) evaluates it for random points, normals and directions of every kind of
// emission, over lists of targets with and without cells, and the values read
// back are compared with the same code compiled as C++. The path tracer weighs
// its hits on the lights with this density.
//
//   prism_caustic_aim_vulkan_test <kernel.spv>...
//
// Validation and the exit code without a Vulkan device: vulkan_compute.h.

#include "integrator/cpp/hlsl_math.h"
#include "caustic_aim_lists.h"
#include "../vulkan_compute.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {

using vulkan_compute::Buffer;
using vulkan_compute::Check;
using vulkan_compute::Context;
using vulkan_compute::Kernel;

// As in the kernel.
struct Query {
    float4 y;
    float4 n;
    float4 w;
};
static_assert(sizeof(Query) == 48);

struct Queries {
    std::vector<float4> entries;
    std::vector<Query> queries;
    std::vector<float> values;  // the CPU's
};

Queries MakeQueries()
{
    std::mt19937 generator(23);
    std::uniform_real_distribution<float> uniform(0.0f, std::nextafter(1.0f, 0.0f));
    auto next = [&] { return uniform(generator); };
    auto direction = [&] {
        const float z = 1.0f - 2.0f * next();
        const float phi = 2.0f * kPi * next();
        const float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
        return float3(r * std::cos(phi), r * std::sin(phi), z);
    };
    Queries result;
    for (uint list = 0u; list < 48u; ++list) {
        const uint targets = 1u + list % 8u;
        const bool cells = (list / 8u) % 2u != 0u;
        std::vector<float4> spheres;
        for (uint j = 0u; j < targets; ++j) {
            const float3 towards = direction();
            const float distance = 1.0f + 4.0f * next();
            // Some too wide to be aimed at, most not.
            const float ratio = 0.02f + 0.75f * next();
            spheres.push_back(float4(towards * distance, ratio * distance));
        }
        const bool leftOut = list % 5u == 0u;
        AimList aim = Aim(spheres, leftOut);
        if (cells) aim = WithCells(aim, float3(0.0f, 0.0f, 0.0f));
        const uint first = uint(result.entries.size());
        result.entries.insert(result.entries.end(), aim.entries.begin(), aim.entries.end());
        for (uint i = 0u; i < 4096u; ++i) {
            const uint emits = i % 3u;
            const float3 y = direction() * (0.1f * next());
            const float3 n = emits == kCausticEmitsAround ? float3(0.0f, 0.0f, 0.0f) : direction();
            float3 w = direction();
            if (i % 8u != 0u) {
                // Into a target.
                const float4 sphere = spheres[std::min(targets - 1u, uint(next() * float(targets)))];
                const float radius = sphere.w * next();
                const float3 inside = direction();
                w = normalize(xyz(sphere) + inside * radius - y);
            }
            // Cells belong to light 0; another light, or none, has no cells.
            const uint lamp = i % 16u == 1u ? kCausticAimNoLight : i % 16u == 2u ? 1u : 0u;
            result.queries.push_back({float4(y, asfloat(emits)), float4(n, asfloat(lamp)), float4(w, asfloat(first))});
            result.values.push_back(causticAimDensity(aim, emits, lamp, y, n, w));
        }
    }
    return result;
}

void Compare(std::string const& name, Queries const& queries, const float* values)
{
    size_t exact = 0;
    size_t off = 0;
    size_t bad = 0;
    float largest = 0.0f;
    const size_t count = queries.values.size();
    for (size_t i = 0; i < count; ++i) {
        const float cpu = queries.values[i];
        bad += !std::isfinite(values[i]);
        exact += std::memcmp(&cpu, &values[i], 4) == 0;
        const float error = std::abs(values[i] - cpu) / cpu;
        if (error <= 1e-3f)
            largest = std::max(largest, error);
        else
            ++off;
    }
    std::cout << name << ": " << count << " densities, " << exact << " bit-identical to the CPU, " << off
              << " off by more than 1e-3, the largest relative error of the others " << largest << "\n";
    Check(bad == 0, "every density is finite");
    // A direction on the edge of a cell or a cone may fall on either side.
    // With atan at the error Vulkan allows (4096 units in the last place) the
    // C++ code moves 0.03% of them; without its cells it moves a third.
    Check(off <= count / 500, "Vulkan densities are the CPU's");
}

void RunKernel(Context& ctx, const char* path, Queries const& queries)
{
    Kernel kernel;
    const uint32_t count = uint32_t(queries.queries.size());
    if (!kernel.create(ctx, path, 3, sizeof(count))) return;
    Buffer entries = ctx.createBuffer(queries.entries.size() * sizeof(float4));
    Buffer input = ctx.createBuffer(queries.queries.size() * sizeof(Query));
    Buffer output = ctx.createBuffer(VkDeviceSize(count) * 4);
    std::memcpy(entries.mapped, queries.entries.data(), queries.entries.size() * sizeof(float4));
    std::memcpy(input.mapped, queries.queries.data(), queries.queries.size() * sizeof(Query));
    std::memset(output.mapped, 0xff, size_t(count) * 4);
    kernel.run(ctx, {entries, input, output}, &count, sizeof(count), (count + 63) / 64);
    Compare(path, queries, static_cast<const float*>(output.mapped));
    ctx.destroy(entries);
    ctx.destroy(input);
    ctx.destroy(output);
    kernel.destroy(ctx);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::cerr << "usage: prism_caustic_aim_vulkan_test <kernel.spv>...\n";
        return 2;
    }
    const Queries queries = MakeQueries();
    return vulkan_compute::Main("prism_caustic_aim_vulkan_test", [&](Context& ctx) {
        for (int i = 1; i < argc; ++i) RunKernel(ctx, argv[i], queries);
    });
}
