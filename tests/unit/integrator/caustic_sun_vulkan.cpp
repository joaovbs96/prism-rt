// Light paths from distant lights on Vulkan: caustic_sun_kernel.hlsl (SPIR-V from
// DXC) against the same code compiled as C++ (caustic_sun_queries.h).
//
//   prism_caustic_sun_vulkan_test <kernel.spv>...
//
// Validation and the exit code without a Vulkan device: vulkan_compute.h.

#include "integrator/cpp/hlsl_math.h"
#include "caustic_sun_queries.h"
#include "../vulkan_compute.h"

#include <cstring>
#include <iostream>

namespace {

using namespace vulkan_compute;

void RunKernel(Context& ctx, const char* path, sun_queries::Queries const& all)
{
    Kernel kernel;
    const uint32_t count = uint32_t(all.queries.size());
    if (!kernel.create(ctx, path, 4, sizeof(count))) return;
    auto filled = [&](void const* data, size_t bytes) {
        Buffer buffer = ctx.createBuffer(bytes);
        std::memcpy(buffer.mapped, data, bytes);
        return buffer;
    };
    Buffer entries = filled(all.entries.data(), all.entries.size() * sizeof(float4));
    Buffer lights = filled(all.lights.data(), all.lights.size() * sizeof(LightRecord));
    Buffer input = filled(all.queries.data(), count * sizeof(sun_queries::Query));
    Buffer output = ctx.createBuffer(VkDeviceSize(count) * sizeof(sun_queries::Result));
    std::memset(output.mapped, 0xff, size_t(count) * sizeof(sun_queries::Result));
    kernel.run(ctx, {entries, lights, input, output}, &count, sizeof(count), (count + 63) / 64);
    failures += sun_queries::Compare(path, all, static_cast<sun_queries::Result const*>(output.mapped));
    for (Buffer* buffer : {&entries, &lights, &input, &output}) ctx.destroy(*buffer);
    kernel.destroy(ctx);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::cerr << "usage: prism_caustic_sun_vulkan_test <kernel.spv>...\n";
        return 2;
    }
    const sun_queries::Queries all = sun_queries::Make();
    return Main("prism_caustic_sun_vulkan_test", [&](Context& ctx) {
        for (int i = 1; i < argc; ++i) RunKernel(ctx, argv[i], all);
    });
}
