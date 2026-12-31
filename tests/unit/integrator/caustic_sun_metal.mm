// Light paths from distant lights on Metal: caustic_sun_kernel.hlsl (SPIR-V from
// DXC, MSL from SPIRV-Cross) against the same code compiled as C++
// (caustic_sun_queries.h), in the Metal device's math mode and in the fast one,
// which PRISM_METAL_MATH_MODE chooses. Exit code 77: no Metal device.
//
//   prism_caustic_sun_metal_test <kernel.spv>

#include "integrator/cpp/hlsl_math.h"
#include "caustic_sun_queries.h"
#include "device/metal/metal_spirv_cross.h"

#import <Metal/Metal.h>

#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>

namespace {

int Fail(std::string const& what)
{
    std::cerr << "FAILED: " << what << "\n";
    return 1;
}

int Run(id<MTLDevice> device, NSString* msl, bool fast, sun_queries::Queries const& all)
{
    MTLCompileOptions* options = [MTLCompileOptions new];
    options.languageVersion = MTLLanguageVersion3_1;
    if (@available(macOS 15.0, *)) options.mathMode = fast ? MTLMathModeFast : MTLMathModeSafe;
    else if (fast) return 0;
    NSError* error = nil;
    id<MTLLibrary> library = [device newLibraryWithSource:msl options:options error:&error];
    if (!library) return Fail(error.localizedDescription.UTF8String);
    id<MTLFunction> function = [library newFunctionWithName:library.functionNames.firstObject];
    id<MTLComputePipelineState> pipeline = [device newComputePipelineStateWithFunction:function error:&error];
    if (!pipeline) return Fail(error.localizedDescription.UTF8String);
    const uint32_t count = uint32_t(all.queries.size());
    auto filled = [&](void const* data, size_t bytes) {
        return [device newBufferWithBytes:data length:bytes options:MTLResourceStorageModeShared];
    };
    id<MTLBuffer> output = [device newBufferWithLength:count * sizeof(sun_queries::Result) options:MTLResourceStorageModeShared];
    std::memset(output.contents, 0xff, output.length);
    NSArray<id<MTLBuffer>>* buffers = @[filled(all.entries.data(), all.entries.size() * sizeof(float4)),
                                        filled(all.lights.data(), all.lights.size() * sizeof(LightRecord)),
                                        filled(all.queries.data(), count * sizeof(sun_queries::Query)), output,
                                        filled(&count, sizeof(count))];
    id<MTLCommandBuffer> commands = [[device newCommandQueue] commandBuffer];
    id<MTLComputeCommandEncoder> encoder = [commands computeCommandEncoder];
    [encoder setComputePipelineState:pipeline];
    for (NSUInteger i = 0; i < buffers.count; ++i) [encoder setBuffer:buffers[i] offset:0 atIndex:i];
    [encoder dispatchThreadgroups:MTLSizeMake((count + 63) / 64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
    [encoder endEncoding];
    [commands commit];
    [commands waitUntilCompleted];
    if (commands.error) return Fail(commands.error.localizedDescription.UTF8String);
    return sun_queries::Compare(fast ? "fast math" : "safe math", all,
                                static_cast<sun_queries::Result const*>(output.contents));
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::cerr << "usage: prism_caustic_sun_metal_test <kernel.spv>\n";
        return 2;
    }
    @autoreleasepool {
        std::ifstream file(argv[1], std::ios::binary);
        const std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        std::vector<uint32_t> spirv(bytes.size() / sizeof(uint32_t));
        std::memcpy(spirv.data(), bytes.data(), spirv.size() * sizeof(uint32_t));
        std::string msl, error;
        if (!prism::device::metal::SpirvBuffersToMsl(spirv, 5, &msl, &error)) return Fail(error);
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (!device) {
            std::cout << "no Metal device: skipped\n";
            return 77;
        }
        const sun_queries::Queries all = sun_queries::Make();
        int failures = 0;
        for (const bool fast : {false, true}) failures += Run(device, @(msl.c_str()), fast, all);
        if (failures) return 1;
        std::cout << "prism_caustic_sun_metal_test: ok\n";
    }
    return 0;
}
