// Depth uploads into HgiMetal's textures, without a window, a scene or a renderer: each texture is
// filled, read back through a buffer, filled with other values and read back again.
// - UploadMetalDepth, the delegate's own route, and CopyMetalDepth must be exact;
// - the route of OpenUSD's HdxAovInputTask (initial data, then CopyTextureCpuToGpu), for depth and,
//   as a control, for colour, is only reported: it is OpenUSD's code, not PrismRT's.
// Skipped (77) without a Metal device.
#include "hydra/metal_depth.h"

#import <Metal/Metal.h>

#include <pxr/imaging/hgi/blitCmds.h>
#include <pxr/imaging/hgi/blitCmdsOps.h>
#include <pxr/imaging/hgiMetal/hgi.h>
#include <pxr/imaging/hgiMetal/texture.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

// Rises from 0 to 1, another value at each place; every fifth is the next float after the one before.
std::vector<float> Values(size_t count)
{
    std::vector<float> values(count);
    for (size_t i = 0; i < count; ++i)
        values[i] = i % 5 == 3 ? std::nextafter(values[i - 1], 2.0f) : float(double(i) / double(count - 1));
    values.back() = 1.0f;
    return values;
}

HgiTextureHandle CreateTexture(HgiMetal &hgi, GfVec3i const &size, bool depth, std::vector<float> const *initial)
{
    HgiTextureDesc description;
    description.debugName = "Depth upload test";
    description.dimensions = size;
    description.format = depth ? HgiFormatFloat32 : HgiFormatFloat32Vec4;
    description.layerCount = 1;
    description.mipLevels = 1;
    description.sampleCount = HgiSampleCount1;
    description.usage = (depth ? HgiTextureUsageBitsDepthTarget : HgiTextureUsageBitsColorTarget) |
                        HgiTextureUsageBitsShaderRead;
    if (initial) {
        description.initialData = initial->data();
        description.pixelsByteSize = initial->size() * sizeof(float);
    }
    return hgi.CreateTexture(description);
}

// As HdxAovInputTask updates a texture that it has.
void StockUpload(HgiMetal &hgi, HgiTextureHandle const &texture, std::vector<float> const &values)
{
    HgiTextureCpuToGpuOp copy;
    copy.bufferByteSize = values.size() * sizeof(float);
    copy.cpuSourceBuffer = values.data();
    copy.gpuDestinationTexture = texture;
    HgiBlitCmdsUniquePtr commands = hgi.CreateBlitCmds();
    commands->PushDebugGroup("Upload CPU texels");
    commands->CopyTextureCpuToGpu(copy);
    commands->PopDebugGroup();
    hgi.SubmitCmds(commands.get());
}

// Empty when the graphics card reports an error.
std::vector<float> ReadBack(HgiMetal &hgi, HgiTextureHandle const &handle, size_t count)
{
    @autoreleasepool {
        id<MTLTexture> texture = static_cast<HgiMetalTexture *>(handle.Get())->GetTextureId();
        const NSUInteger bytes = count * sizeof(float);
        id<MTLBuffer> buffer = [hgi.GetPrimaryDevice() newBufferWithLength:bytes
                                                                  options:MTLResourceStorageModeShared];
        if (!texture || !buffer) return {};
        // An upload may still wait in the primary command buffer.
        hgi.CommitPrimaryCommandBuffer(HgiMetal::CommitCommandBuffer_NoWait, true);
        id<MTLCommandBuffer> commands = [hgi.GetQueue() commandBuffer];
        id<MTLBlitCommandEncoder> encoder = [commands blitCommandEncoder];
        [encoder copyFromTexture:texture
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake(0, 0, 0)
                      sourceSize:MTLSizeMake(texture.width, texture.height, 1)
                        toBuffer:buffer
               destinationOffset:0
          destinationBytesPerRow:bytes / texture.height
        destinationBytesPerImage:bytes];
        [encoder endEncoding];
        [commands commit];
        [commands waitUntilCompleted];
        if (commands.status != MTLCommandBufferStatusCompleted) return {};
        auto const *read = static_cast<float const *>(buffer.contents);
        return std::vector<float>(read, read + count);
    }
}

// Prints how the texture differs from `expected`; true when it does not.
bool Compare(HgiMetal &hgi, std::string const &name, HgiTextureHandle const &texture,
             std::vector<float> const &expected)
{
    const std::vector<float> read = ReadBack(hgi, texture, expected.size());
    if (read.empty()) {
        std::cout << name << ": could not be read back" << std::endl;
        return false;
    }
    size_t differing = 0;
    float largest = 0.0f;
    for (size_t i = 0; i < read.size(); ++i) {
        if (std::memcmp(&read[i], &expected[i], sizeof(float)) == 0) continue;
        ++differing;
        const float difference = std::abs(read[i] - expected[i]);
        largest = std::max(largest, std::isnan(difference) ? std::numeric_limits<float>::infinity() : difference);
    }
    std::cout << name << ": " << differing << " of " << read.size() << " values differ, largest difference "
              << largest << std::endl;
    return differing == 0;
}

bool TestOwnRoute(HgiMetal &hgi, GfVec3i const &size, std::string const &name)
{
    const std::vector<float> first = Values(size_t(size[0]) * size[1]);
    const std::vector<float> second(first.rbegin(), first.rend());
    HgiTextureHandle texture = CreateTexture(hgi, size, true, nullptr);
    bool exact = true;
    for (auto const *values : {&first, &second}) {
        const std::string label = name + (values == &first ? ", first upload" : ", second upload");
        hgi.StartFrame();
        const bool uploaded = prism::hydra::UploadMetalDepth(&hgi, texture, values->data());
        hgi.EndFrame();
        if (!uploaded) std::cout << label << ": refused" << std::endl;
        exact = uploaded && Compare(hgi, label, texture, *values) && exact;
    }
    hgi.DestroyTexture(&texture);
    return exact;
}

// The copy that later tasks draw into, with values outside of [0, 1] too; the first texture keeps its own.
bool TestCopy(HgiMetal &hgi, GfVec3i const &size, std::string const &name)
{
    std::vector<float> values = Values(size_t(size[0]) * size[1]);
    for (size_t i = 0; i < values.size(); i += 3) values[i] = values[i] * 4.0f - 2.0f;
    const std::vector<float> others(values.rbegin(), values.rend());
    HgiTextureHandle from = CreateTexture(hgi, size, true, nullptr), to = CreateTexture(hgi, size, true, nullptr);
    hgi.StartFrame();
    const bool copied = prism::hydra::UploadMetalDepth(&hgi, from, values.data()) &&
                        prism::hydra::UploadMetalDepth(&hgi, to, others.data()) &&
                        prism::hydra::CopyMetalDepth(&hgi, from, to);
    hgi.EndFrame();
    if (!copied) std::cout << name << ": refused" << std::endl;
    const bool exact = Compare(hgi, name, to, values) && Compare(hgi, name + ", its source", from, values);
    hgi.DestroyTexture(&from);
    hgi.DestroyTexture(&to);
    return copied && exact;
}

void ReportStockRoute(HgiMetal &hgi, GfVec3i const &size, bool depth, std::string const &name)
{
    const std::vector<float> first = Values(size_t(size[0]) * size[1] * (depth ? 1 : 4));
    const std::vector<float> second(first.rbegin(), first.rend());
    hgi.StartFrame();
    HgiTextureHandle texture = CreateTexture(hgi, size, depth, &first);
    hgi.EndFrame();
    Compare(hgi, name + ", initial data", texture, first);
    hgi.StartFrame();
    StockUpload(hgi, texture, second);
    hgi.EndFrame();
    Compare(hgi, name + ", CopyTextureCpuToGpu", texture, second);
    hgi.DestroyTexture(&texture);
}

} // namespace

int main()
{
    @autoreleasepool {
        if (!MTLCreateSystemDefaultDevice()) {
            std::cout << "Skipped: no Metal device" << std::endl;
            return 77;
        }
        HgiMetal hgi;
        const GfVec3i sizes[] = {GfVec3i(64, 64, 1), GfVec3i(801, 450, 1)};
        auto label = [](char const *route, GfVec3i const &size) {
            return std::string(route) + " " + std::to_string(size[0]) + "x" + std::to_string(size[1]);
        };
        bool exact = true;
        for (GfVec3i const &size : sizes) exact = TestOwnRoute(hgi, size, label("PrismRT depth", size)) && exact;
        for (GfVec3i const &size : sizes) exact = TestCopy(hgi, size, label("PrismRT depth copy", size)) && exact;
        for (GfVec3i const &size : sizes) ReportStockRoute(hgi, size, false, label("OpenUSD colour", size));
        // Last: Metal's validation layer may end the program here.
        for (GfVec3i const &size : sizes) ReportStockRoute(hgi, size, true, label("OpenUSD depth", size));
        if (!exact) std::cerr << "FAILED: PrismRT's own depth is not exact" << std::endl;
        return exact ? 0 : 1;
    }
}
