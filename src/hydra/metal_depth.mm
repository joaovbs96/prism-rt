#include "metal_depth.h"

#import <Metal/Metal.h>

#include <pxr/imaging/hgiMetal/hgi.h>
#include <pxr/imaging/hgiMetal/texture.h>

PXR_NAMESPACE_USING_DIRECTIVE

namespace prism::hydra {

bool UploadMetalDepth(Hgi *hgi, HgiTextureHandle const &depth, void const *values)
{
    if (!FillsMetalDepth(hgi)) return false;
    auto *metal = static_cast<HgiMetal *>(hgi);
    @autoreleasepool {
        id<MTLTexture> texture = static_cast<HgiMetalTexture *>(depth.Get())->GetTextureId();
        const NSUInteger row = texture.width * sizeof(float);
        id<MTLBuffer> buffer = [metal->GetPrimaryDevice() newBufferWithBytes:values
                                                                      length:row * texture.height
                                                                     options:MTLResourceStorageModeShared];
        if (!buffer) return false;
        // Committed before the primary command buffer, which has the draws that read the texture.
        id<MTLCommandBuffer> commands = metal->GetSecondaryCommandBuffer();
        id<MTLBlitCommandEncoder> encoder = [commands blitCommandEncoder];
        [encoder copyFromBuffer:buffer
                   sourceOffset:0
              sourceBytesPerRow:row
            sourceBytesPerImage:row * texture.height
                     sourceSize:MTLSizeMake(texture.width, texture.height, 1)
                      toTexture:texture
               destinationSlice:0
               destinationLevel:0
              destinationOrigin:MTLOriginMake(0, 0, 0)];
        [encoder endEncoding];
        metal->CommitSecondaryCommandBuffer(commands, HgiMetal::CommitCommandBuffer_NoWait);
        metal->ReleaseSecondaryCommandBuffer(commands);
    }
    return true;
}

bool CopyMetalDepth(Hgi *hgi, HgiTextureHandle const &from, HgiTextureHandle const &to)
{
    if (!FillsMetalDepth(hgi)) return false;
    auto *metal = static_cast<HgiMetal *>(hgi);
    @autoreleasepool {
        id<MTLTexture> source = static_cast<HgiMetalTexture *>(from.Get())->GetTextureId();
        id<MTLTexture> target = static_cast<HgiMetalTexture *>(to.Get())->GetTextureId();
        // Committed before the primary command buffer, which has the draws that use the copy.
        id<MTLCommandBuffer> commands = metal->GetSecondaryCommandBuffer();
        id<MTLBlitCommandEncoder> encoder = [commands blitCommandEncoder];
        [encoder copyFromTexture:source
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake(0, 0, 0)
                      sourceSize:MTLSizeMake(source.width, source.height, 1)
                       toTexture:target
                destinationSlice:0
                destinationLevel:0
               destinationOrigin:MTLOriginMake(0, 0, 0)];
        [encoder endEncoding];
        if (encoder) metal->CommitSecondaryCommandBuffer(commands, HgiMetal::CommitCommandBuffer_NoWait);
        if (commands) metal->ReleaseSecondaryCommandBuffer(commands);
        return encoder != nil;
    }
}

void InAutoreleasePool(std::function<void()> const &work)
{
    @autoreleasepool {
        work();
    }
}

} // namespace prism::hydra
