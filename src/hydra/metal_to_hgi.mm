#include "vulkan_to_gl.h"

// Pictures of the Metal device in HgiMetal's textures.

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "card_copy_check.h"
#include "device/card_picture.h"

#include <pxr/imaging/hgi/tokens.h>
#include <pxr/imaging/hgiMetal/hgi.h>
#include <pxr/imaging/hgiMetal/texture.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace prism::hydra {

namespace {

id<MTLTexture> TextureOf(HgiTextureHandle const &texture)
{
    return static_cast<HgiMetalTexture *>(texture.Get())->GetTextureId();
}

bool Holds(id<MTLTexture> texture, MTLPixelFormat format, unsigned width, unsigned height)
{
    return texture && texture.pixelFormat == format && texture.width == width && texture.height == height;
}

// Test hook: PRISM_TEST_GPU_PRESENTATION_FAULT=colour or depth leaves that part of a checked copy
// out, stale keeps the depth of the picture before, and late takes the copy for a late one.
std::string_view Fault()
{
    const char *const fault = std::getenv("PRISM_TEST_GPU_PRESENTATION_FAULT");
    return fault ? fault : "";
}

// Rows of a buffer without padding into a whole texture.
void CopyIn(id<MTLBlitCommandEncoder> encoder, id<MTLBuffer> buffer, size_t offset, size_t pixelBytes,
            id<MTLTexture> texture)
{
    const NSUInteger row = texture.width * pixelBytes;
    [encoder copyFromBuffer:buffer
               sourceOffset:offset
          sourceBytesPerRow:row
        sourceBytesPerImage:row * texture.height
                 sourceSize:MTLSizeMake(texture.width, texture.height, 1)
                  toTexture:texture
           destinationSlice:0
           destinationLevel:0
          destinationOrigin:MTLOriginMake(0, 0, 0)];
}

class MetalCardImporter final : public CardImporter {
public:
    explicit MetalCardImporter(HgiMetal *hgi) : _hgi(hgi) {}

    Result Copy(std::shared_ptr<prism::device::CardPicture> const &picture, HgiTextureHandle const &colour,
                HgiTextureHandle const &depth, std::string *reason) override
    {
        auto const &shared = picture->SharedMemory();
        id<MTLBuffer> buffer = (__bridge id<MTLBuffer>)picture->MetalBuffer();
        if (buffer.device != _hgi->GetPrimaryDevice()) {
            *reason = "the viewport draws on another graphics device";
            return Result::OtherDevice;
        }
        id<MTLTexture> colourTexture = TextureOf(colour), depthTexture = depth ? TextureOf(depth) : nil;
        if (!Holds(colourTexture, MTLPixelFormatRGBA32Float, shared.width, shared.height) ||
            (depth && !Holds(depthTexture, MTLPixelFormatDepth32Float, shared.width, shared.height))) {
            *reason = "the viewport's textures have another format";
            return Result::Failed;
        }
        if (_copyFailed->load()) {
            *reason = "Metal failed to copy an earlier picture";
            return Result::Failed;
        }
        Release();
        if (!picture->TakeSignal()) return Result::Taken;
        auto const &samples = picture->Samples();
        auto &[alive, check] = _checks[shared.id];
        alive = shared.alive;
        const bool due = check.Due(samples, bool(depth));
        const std::string_view fault = due ? Fault() : std::string_view();
        const bool stale = fault == "stale" && !check.Fresh();
        const Rows rows(shared.width);
        id<MTLBuffer> copied = nil;
        if (due) {
            copied = [buffer.device newBufferWithLength:rows.bytes options:MTLResourceStorageModeShared];
            if (!copied) {
                *reason = "no memory to check the copies on the card";
                return Result::Failed;
            }
        }
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        @autoreleasepool {
            // Committed before the primary command buffer, which has the draws of this picture.
            id<MTLCommandBuffer> commands = _hgi->GetSecondaryCommandBuffer();
            // What the textures hold already must not pass for a copy.
            if (due) Clear(commands, colourTexture, stale ? nil : depthTexture, CardCopyCheck::NoDepth(samples));
            id<MTLBlitCommandEncoder> encoder = [commands blitCommandEncoder];
            if (!encoder) {
                if (commands) _hgi->ReleaseSecondaryCommandBuffer(commands);
                *reason = "the viewport's command queue takes no copy";
                return Result::Failed;
            }
            if (fault != "colour") CopyIn(encoder, buffer, shared.colourOffset, 4 * sizeof(float), colourTexture);
            if (depthTexture && fault != "depth" && !stale)
                CopyIn(encoder, buffer, shared.depthOffset, sizeof(float), depthTexture);
            for (unsigned row = 0; due && row < Samples::kSide; ++row) {
                const unsigned y = Samples::Place(row, shared.height);
                CopyOut(encoder, colourTexture, 4, y, 1, copied, row * rows.colour);
                if (depthTexture) CopyOut(encoder, depthTexture, 1, y, 1, copied, rows.depthAt + row * rows.depth);
            }
            [encoder endEncoding];
            // The picture's memory is written again only once the card has copied it.
            __block std::shared_ptr<prism::device::CardPicture> held = picture;
            const std::shared_ptr<std::atomic<bool>> failed = _copyFailed;
            [commands addCompletedHandler:^(id<MTLCommandBuffer> completed) {
                if (completed.status != MTLCommandBufferStatusCompleted) failed->store(true);
                held.reset();
                dispatch_semaphore_signal(done);
            }];
            _hgi->CommitSecondaryCommandBuffer(commands, HgiMetal::CommitCommandBuffer_NoWait);
            _hgi->ReleaseSecondaryCommandBuffer(commands);
        }
        if (!due) return Result::Copied;
        const int64_t limit = std::chrono::nanoseconds(LateCopies::kLimit).count();
        if (fault == "late" || dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, limit)) != 0) {
            if (!_late.Late()) return Result::Late;
            *reason = std::format("{} copies on the card in a row were late", LateCopies::kInARow);
            return Result::Failed;
        }
        _late.InTime();
        if (_copyFailed->load()) {
            *reason = "Metal failed to copy a picture";
            return Result::Failed;
        }
        if (char const *part = Changed(samples, static_cast<const char *>(copied.contents), rows, bool(depth))) {
            *reason = std::format("Metal changes the {} of a {}x{} picture copied on the card", part, shared.width,
                                  shared.height);
            return Result::Wrong;
        }
        check.Passed(samples, bool(depth));
        return Result::Copied;
    }

    // Each copy's completion lets go of its picture.
    void Release() override
    {
        std::erase_if(_checks, [](auto const &memory) { return memory.second.first.expired(); });
    }
    void Trim() override { Release(); }

    void ReadBack(HgiTextureHandle const &colour, HgiTextureHandle const &depth, std::vector<float> *colourPixels,
                  std::vector<float> *depthPixels) override
    {
        Read(TextureOf(colour), 4, colourPixels);
        if (depth) Read(TextureOf(depth), 1, depthPixels);
    }

private:
    using Samples = prism::device::CardSamples;
    // The texture rows with samples in a buffer: the colour's, then the depth's.
    struct Rows {
        explicit Rows(size_t width)
            : colour(width * 16), depth(width * 4), depthAt(Samples::kSide * colour),
              bytes(depthAt + Samples::kSide * depth) {}
        size_t colour, depth, depthAt, bytes;
    };

    static void Clear(id<MTLCommandBuffer> commands, id<MTLTexture> colour, id<MTLTexture> depth, float noDepth)
    {
        constexpr double none = CardCopyCheck::kNoColour;
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = colour;
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        pass.colorAttachments[0].clearColor = MTLClearColorMake(none, none, none, none);
        if (depth) {
            pass.depthAttachment.texture = depth;
            pass.depthAttachment.loadAction = MTLLoadActionClear;
            pass.depthAttachment.storeAction = MTLStoreActionStore;
            pass.depthAttachment.clearDepth = noDepth;
        }
        [[commands renderCommandEncoderWithDescriptor:pass] endEncoding];
    }

    // The part of the picture that the copied rows do not hold, or null.
    static char const *Changed(Samples const &expected, char const *rows, Rows const &layout, bool depth)
    {
        Samples copied;
        const unsigned width = unsigned(layout.depth / 4);
        for (size_t sample = 0; sample < copied.depth.size(); ++sample) {
            const size_t row = sample / Samples::kSide;
            const size_t x = Samples::Place(unsigned(sample % Samples::kSide), width);
            std::memcpy(copied.colour.data() + 4 * sample, rows + row * layout.colour + x * 16, 16);
            std::memcpy(copied.depth.data() + sample, rows + layout.depthAt + row * layout.depth + x * 4, 4);
        }
        if (!CardCopyCheck::Holds(expected.colour, copied.colour, false)) return "colour";
        return depth && !CardCopyCheck::Holds(expected.depth, copied.depth, true) ? "depth" : nullptr;
    }

    // `height` rows of a texture from the row `y` into a buffer, without padding.
    static void CopyOut(id<MTLBlitCommandEncoder> encoder, id<MTLTexture> texture, size_t channels, size_t y,
                        size_t height, id<MTLBuffer> buffer, size_t offset)
    {
        const NSUInteger row = texture.width * channels * sizeof(float);
        [encoder copyFromTexture:texture
                          sourceSlice:0
                          sourceLevel:0
                         sourceOrigin:MTLOriginMake(0, y, 0)
                           sourceSize:MTLSizeMake(texture.width, height, 1)
                             toBuffer:buffer
                    destinationOffset:offset
               destinationBytesPerRow:row
             destinationBytesPerImage:row * height];
    }

    void Read(id<MTLTexture> texture, size_t channels, std::vector<float> *pixels)
    {
        @autoreleasepool {
            const NSUInteger row = texture.width * channels * sizeof(float), bytes = row * texture.height;
            pixels->assign(bytes / sizeof(float), 0.0f);
            id<MTLBuffer> buffer = [_hgi->GetPrimaryDevice() newBufferWithLength:bytes
                                                                         options:MTLResourceStorageModeShared];
            id<MTLCommandBuffer> commands = _hgi->GetSecondaryCommandBuffer();
            id<MTLBlitCommandEncoder> encoder = [commands blitCommandEncoder];
            CopyOut(encoder, texture, channels, 0, texture.height, buffer, 0);
            [encoder endEncoding];
            _hgi->CommitSecondaryCommandBuffer(commands, HgiMetal::CommitCommandBuffer_WaitUntilCompleted);
            _hgi->ReleaseSecondaryCommandBuffer(commands);
            std::memcpy(pixels->data(), buffer.contents, bytes);
        }
    }

    HgiMetal *_hgi;
    std::shared_ptr<std::atomic<bool>> _copyFailed = std::make_shared<std::atomic<bool>>(false);
    // Of each memory that pictures take turns in, while the device keeps it.
    std::map<uint64_t, std::pair<std::weak_ptr<const void>, CardCopyCheck>> _checks;
    LateCopies _late;
};

} // namespace

std::unique_ptr<CardImporter> CardImporter::Create(Hgi *hgi, std::string *reason, bool *notNow)
{
    if (notNow) *notNow = !hgi || hgi->GetAPIName() != HgiTokens->Metal;
    if (!hgi || hgi->GetAPIName() != HgiTokens->Metal) {
        *reason = "the viewport does not draw with Metal";
        return nullptr;
    }
    return std::make_unique<MetalCardImporter>(static_cast<HgiMetal *>(hgi));
}

} // namespace prism::hydra
