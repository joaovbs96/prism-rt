// The shared volume grid lookup on Vulkan: volume_grid_kernel.hlsl (SPIR-V
// from DXC) samples the fixture grids from a storage buffer, and the values
// read back are compared with the same code compiled as C++.
//
//   prism_volume_grid_vulkan_test <kernel.spv>...
//
// Validation and the exit code without a Vulkan device: vulkan_compute.h.

#include "integrator/cpp/hlsl_math.h"
#include "integrator/volume_grid.h"
#include "volume_grid_fixtures.h"
#include "../vulkan_compute.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

using vulkan_compute::Buffer;
using vulkan_compute::Check;
using vulkan_compute::Context;
using vulkan_compute::Kernel;

struct Params {
    uint32_t count;
    uint32_t gridOffset;
};

// Runs one kernel over every grid's points and compares with the C++ values.
void RunKernel(Context& ctx, const char* path, const volume_grid_fixtures::Grids& grids)
{
    Kernel kernel;
    if (!kernel.create(ctx, path, 3, sizeof(Params))) return;
    Buffer gridBuffer = ctx.createBuffer(grids.words.size() * 4);
    std::memcpy(gridBuffer.mapped, grids.words.data(), grids.words.size() * 4);
    pnanovdb_buf_t buf = pnanovdb_make_buf(const_cast<uint32_t*>(grids.words.data()), grids.words.size());

    for (int g = 0; g < 2; ++g) {
        const std::vector<float> points = volume_grid_fixtures::MakePoints(*grids.grid(g), 100000);
        const uint32_t count = uint32_t(points.size() / 4);
        Buffer pointBuffer = ctx.createBuffer(points.size() * 4);
        Buffer valueBuffer = ctx.createBuffer(VkDeviceSize(count) * 4);
        std::memcpy(pointBuffer.mapped, points.data(), points.size() * 4);
        std::memset(valueBuffer.mapped, 0xff, size_t(count) * 4);

        const Params params{count, grids.offsets[g]};
        kernel.run(ctx, {gridBuffer, pointBuffer, valueBuffer}, &params, sizeof(params), (count + 63) / 64);

        const float* values = static_cast<const float*>(valueBuffer.mapped);
        size_t exact = 0;
        float maxError = 0.0f;
        for (uint32_t i = 0; i < count; ++i) {
            const float cpu = volumeGridSampleTrilinear(buf, grids.offsets[g],
                                                        float3(points[4 * i], points[4 * i + 1], points[4 * i + 2]));
            uint32_t a, b;
            std::memcpy(&a, &cpu, 4);
            std::memcpy(&b, &values[i], 4);
            exact += a == b;
            maxError = std::max(maxError, std::isnan(values[i]) ? INFINITY : std::abs(cpu - values[i]));
        }
        std::cout << path << " grid " << g << ": " << count << " points, " << exact
                  << " bit-identical to the CPU, max |difference| " << maxError << "\n";
        Check(maxError <= 1.0e-6f, "Vulkan values within 1e-6 of the CPU's");

        ctx.destroy(pointBuffer);
        ctx.destroy(valueBuffer);
    }

    ctx.destroy(gridBuffer);
    kernel.destroy(ctx);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::cerr << "usage: prism_volume_grid_vulkan_test <kernel.spv>...\n";
        return 2;
    }
    return vulkan_compute::Main("prism_volume_grid_vulkan_test", [&](Context& ctx) {
        const auto grids = volume_grid_fixtures::MakeGrids();
        for (int i = 1; i < argc; ++i) RunKernel(ctx, argv[i], grids);
    });
}
