#include "hydra/index_rprims.h"
#include "hydra/render_buffer.h"
#include "hydra/render_drive.h"
#include "hydra/scene_bridge.h"

#include <pxr/base/gf/half.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4f.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <future>
#include <chrono>
#include <iostream>
#include <limits>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {
// The image revision (RenderDrive::ImageRevision) and the bytes a host maps,
// read in the order a host reads them.
struct Look {
    uint64_t revision;
    std::vector<uint8_t> bytes;
};

Look LookAt(prism::hydra::RenderDrive const &drive, PrismRenderBuffer &buffer)
{
    Look look{drive.ImageRevision(), {}};
    if (const auto *data = static_cast<const uint8_t *>(buffer.Map()))
        look.bytes.assign(data, data + size_t(buffer.GetWidth()) * buffer.GetHeight() *
                                           HdDataSizeOfFormat(buffer.GetFormat()));
    buffer.Unmap();
    return look;
}

std::shared_ptr<prism::hydra::PublishedFrame> FrameOf(SdfPathVector primPaths = {})
{
    auto picking = std::make_shared<prism::hydra::PickingTable>();
    picking->primPaths = std::move(primPaths);
    auto frame = std::make_shared<prism::hydra::PublishedFrame>();
    frame->picking = std::move(picking);
    return frame;
}

// Every pixel (v, v, v, 1), as a pass writes them and in the buffer's encoding.
void WritePass(PrismRenderBuffer &buffer, float v)
{
    const float rgba[4] = {v, v, v, 1};
    for (unsigned y = 0; y < buffer.GetHeight(); ++y)
        for (unsigned x = 0; x < buffer.GetWidth(); ++x) buffer.WriteFloat(x, y, rgba, 4, false);
}
std::shared_ptr<const std::vector<uint8_t>> Encoded(PrismRenderBuffer const &buffer, float v)
{
    std::vector<float> rgba(size_t(buffer.GetWidth()) * buffer.GetHeight() * 4, v);
    return buffer.EncodeRgba(rgba.data(), rgba.size() / 4);
}

using Tiles = std::shared_ptr<PrismRenderBuffer::PresentationSnapshot>;
// A 1x1 tile at (x, 0) over the current publication, added to `earlier` tiles
// of the same pass if any.
Tiles AddTile(PrismRenderBuffer const &buffer, float v, unsigned x, uint64_t pass, uint64_t revision,
              Tiles const &earlier = {})
{
    auto tile = std::make_shared<PrismRenderBuffer::PresentationTile>();
    tile->x = x; tile->width = tile->height = 1;
    tile->rgba = {v, v, v, 1};
    auto tiles = std::make_shared<PrismRenderBuffer::PresentationSnapshot>();
    if (earlier) *tiles = *earlier;
    else tiles->base = buffer.CapturePublished();
    tiles->pass = pass; tiles->revision = revision;
    tiles->tiles.resize(2);
    tiles->tiles[x] = std::move(tile);
    return tiles;
}

// One operation at a time: it changes the image and the revision, or neither.
// Reading the image never changes the revision, or a host that reads it at
// every change would never stop.
void ImageRevisionPerOperation()
{
    auto drive = std::make_shared<prism::hydra::RenderDrive>();
    auto check = [&](PrismRenderBuffer &buffer, bool changes, const char *what, std::function<void()> const &operation) {
        const Look before = LookAt(*drive, buffer);
        operation();
        const Look after = LookAt(*drive, buffer);
        if (drive->ImageRevision() != after.revision)
            throw std::runtime_error(std::string("reading the image changed its revision after ") + what);
        if ((after.bytes != before.bytes) != changes)
            throw std::runtime_error(std::string(what) + (changes ? " left the image" : " changed the image"));
        if ((after.revision != before.revision) != changes)
            throw std::runtime_error(std::string(what) + (changes ? " kept the image revision"
                                                                  : " changed the image revision"));
    };
    for (HdFormat format : {HdFormatFloat32Vec4, HdFormatFloat16Vec4}) {
        // Only float colour shows the tiles of a pass.
        const bool tiled = format == HdFormatFloat32Vec4;
        PrismRenderBuffer color(SdfPath("/revisionColor"), nullptr, drive);
        const auto first = FrameOf(), second = FrameOf();
        auto preview = [&](float v, PrismRenderBuffer::Frame frame) {
            color.PublishPreviewFloat(2, 1, {v, v, v, 1, v, v, v, 1}, 4, std::move(frame), true);
        };
        check(color, true, "an allocation", [&] { color.Allocate(GfVec3i(4, 4, 1), format, false); });
        check(color, true, "the initial clear", [&] { color.ApplyInitialClear(VtValue(GfVec4f(.5f))); });
        check(color, false, "a second initial clear", [&] { color.ApplyInitialClear(VtValue(GfVec4f(.25f))); });
        check(color, true, "a first accumulation", [&] { color.BeginFrame(VtValue(GfVec4f(.25f)), false); });
        check(color, true, "a preview", [&] { preview(1, first); });
        check(color, false, "the same preview of another frame", [&] { preview(1, second); });
        Tiles tiles;
        check(color, tiled, "a tile", [&] { color.SetPresentationSnapshot(tiles = AddTile(color, 2, 0, 0, 1)); });
        check(color, tiled, "a second tile", [&] {
            color.SetPresentationSnapshot(tiles = AddTile(color, 2, 1, 0, 2, tiles)); });
        check(color, false, "the same tiles again", [&] { color.SetPresentationSnapshot(tiles); });
        check(color, tiled, "the same preview without its tiles", [&] { preview(1, first); });
        check(color, tiled, "a tile of the next pass", [&] {
            color.SetPresentationSnapshot(AddTile(color, 2, 0, 1, 3)); });
        check(color, tiled, "a stopped pass", [&] { color.ClearPresentationPixels(); });
        check(color, false, "a pass stopped before its first tile", [&] { color.ClearPresentationPixels(); });
        check(color, false, "a new accumulation", [&] { color.BeginFrame(VtValue(), false); });
        check(color, false, "a pass before its publication", [&] { WritePass(color, 3); });
        check(color, true, "a pass", [&] { color.Publish(second); });
        check(color, true, "a denoise", [&] { color.SetDenoisedPresentation(Encoded(color, 4), second); });
        check(color, false, "a pass under the denoise", [&] { WritePass(color, 5); color.Publish(second); });
        check(color, false, "a tile under the denoise", [&] {
            color.SetPresentationSnapshot(AddTile(color, 6, 0, 2, 4)); });
        check(color, false, "a pass stopped under the denoise", [&] { color.ClearPresentationPixels(); });
        check(color, true, "a second denoise", [&] { color.SetDenoisedPresentation(Encoded(color, 7), second); });
        check(color, true, "a new accumulation after a denoise", [&] { color.BeginFrame(VtValue(), false); });
        check(color, true, "a preview", [&] { preview(8, first); });
        check(color, true, "a denoise of the preview's frame", [&] {
            color.SetDenoisedPresentation(Encoded(color, 9), first); });
        check(color, true, "the same preview without its denoise", [&] { preview(8, second); });
        check(color, true, "the same preview of the denoised frame", [&] { preview(8, first); });
        check(color, false, "a display setting", [&] {
            color.SetPresentationClearColor(VtValue(GfVec4f(1)));
            color.SetOutputTransform({});
            color.SetConverged(true);
        });
        check(color, true, "a failed render", [&] { color.PublishCleared(VtValue(GfVec4f(0))); });
        check(color, true, "a clear", [&] { color.Clear(VtValue(GfVec4f(1))); });
        check(color, true, "a reallocation", [&] { color.Allocate(GfVec3i(2, 4, 1), format, false); });
        check(color, true, "the deallocation", [&] { color.Finalize(nullptr); });
    }
    // The primId AOV in the render index's numbering.
    auto ids = std::make_shared<PrismRprimIds>(drive);
    const SdfPath a("/A"), b("/B");
    PrismIndexRprim rprimA(a, ids);
    auto rprimB = std::make_unique<PrismIndexRprim>(b, ids);
    rprimA.SetPrimId(10);
    rprimB->SetPrimId(20);
    PrismRenderBuffer prim(SdfPath("/revisionIds"), nullptr, drive);
    const auto ab = FrameOf({a, b}), ba = FrameOf({b, a});
    auto sameTable = std::make_shared<prism::hydra::PublishedFrame>(*ba);
    check(prim, true, "an id allocation", [&] { prim.Allocate(GfVec3i(4, 4, 1), HdFormatInt32, false); });
    check(prim, true, "an id preview", [&] { prim.PublishPreviewInt(2, 1, {0, 1}, 1, ab); });
    check(prim, true, "the id translation", [&] { prim.SetPrimIdTranslation(ids); });
    check(prim, false, "the same id translation", [&] { prim.SetPrimIdTranslation(ids); });
    check(prim, true, "the same ids of another table", [&] { prim.PublishPreviewInt(2, 1, {0, 1}, 1, ba); });
    check(prim, false, "the same ids of the same table", [&] { prim.PublishPreviewInt(2, 1, {0, 1}, 1, sameTable); });
    check(prim, true, "a changed rprim id", [&] { rprimA.SetPrimId(11); ids->Invalidate(); });
    check(prim, true, "a removed rprim", [&] { rprimB.reset(); });
    check(prim, true, "an added rprim", [&] {
        rprimB = std::make_unique<PrismIndexRprim>(b, ids);
        rprimB->SetPrimId(21);
    });
    check(prim, true, "a deferred preview", [&] { prim.PublishPreviewInt(1, 2, {1, 0}, 1, ab, true); });
}

// Any order of operations, one to three of them between two looks: other
// bytes always come with another revision.
void ImageRevisionOfRandomOperations()
{
    auto drive = std::make_shared<prism::hydra::RenderDrive>();
    std::mt19937 random(1);
    auto pick = [&](unsigned count) { return unsigned(random() % count); };
    for (HdFormat format : {HdFormatFloat32Vec4, HdFormatFloat16Vec4, HdFormatInt32}) {
        const bool integer = format == HdFormatInt32;
        auto ids = std::make_shared<PrismRprimIds>(drive);
        std::vector<std::unique_ptr<PrismIndexRprim>> rprims(2);
        const SdfPath paths[2] = {SdfPath("/A"), SdfPath("/B")};
        // Few frames, values and sizes, so that images, previews and
        // denoised frames repeat.
        std::vector<std::shared_ptr<prism::hydra::PublishedFrame>> frames{
            FrameOf({paths[0], paths[1]}), FrameOf({paths[1], paths[0]}), FrameOf(), nullptr};
        PrismRenderBuffer buffer(SdfPath("/revisionRandom"), nullptr, drive);
        Tiles tiles;
        uint64_t pass = 0, revision = 0;
        auto operate = [&] {
            const auto frame = frames[pick(4)];
            const float v = float(pick(3));
            const unsigned which = pick(2);
            const bool often = pick(2) == 0, seldom = pick(8) == 0;
            const VtValue clear = integer ? VtValue(int(v) - 1) : VtValue(GfVec4f(v));
            switch (pick(16)) {
            case 0: case 1:
                if (integer) buffer.PublishPreviewInt(2, 1, {int(v), int(which)}, 1, frame, often);
                else buffer.PublishPreviewFloat(1, 1, {v, v, v, 1}, 4, frame, true, seldom);
                break;
            case 2: case 3:
                WritePass(buffer, v);
                buffer.Publish(frame);
                break;
            case 4: case 5: {
                // The frame on show again: the next pass of its accumulation.
                const auto shown = buffer.CapturePublished().frame;
                WritePass(buffer, v);
                buffer.Publish(shown);
                break;
            }
            case 6:
                buffer.SetPresentationSnapshot(tiles = AddTile(buffer, v, which, ++pass, ++revision));
                break;
            case 7:
                // Another tile of the same pass, if the first is there.
                if (tiles && tiles->tiles[0] && !tiles->tiles[1])
                    buffer.SetPresentationSnapshot(tiles = AddTile(buffer, v, 1, pass, ++revision, tiles));
                break;
            case 8:
                if (often) buffer.ClearPresentationPixels();
                else buffer.SetPresentationPixels(Encoded(buffer, v), buffer.CapturePublished().frame);
                break;
            case 9: case 10:
                if (!integer) buffer.SetDenoisedPresentation(Encoded(buffer, v), buffer.CapturePublished().frame);
                break;
            case 11: buffer.BeginFrame(which ? clear : VtValue(), often); break;
            case 12: if (seldom) buffer.PublishCleared(clear); break;
            case 13:
                if (seldom) buffer.Allocate(GfVec3i(2, 1 + int(which), 1), format, false);
                else buffer.ApplyInitialClear(clear);
                break;
            case 14: if (integer) buffer.SetPrimIdTranslation(often ? ids : nullptr); break;
            default:
                if (seldom) {
                    rprims[which].reset();
                    break;
                }
                if (!rprims[which]) rprims[which] = std::make_unique<PrismIndexRprim>(paths[which], ids);
                rprims[which]->SetPrimId(int(v));
                ids->Invalidate();
            }
        };
        Look last = LookAt(*drive, buffer);
        size_t changes = 0;
        for (int step = 0; step < 4000; ++step) {
            for (unsigned count = 1 + pick(3); count; --count) operate();
            Look next = LookAt(*drive, buffer);
            if (next.bytes != last.bytes) {
                ++changes;
                if (next.revision == last.revision)
                    throw std::runtime_error("another image kept the image revision (format " +
                                             std::to_string(int(format)) + ", step " + std::to_string(step) + ")");
            }
            last = std::move(next);
        }
        if (changes < 500) throw std::runtime_error("the random operations hardly changed the image");
    }
}

// A Map that waits for another thread's work on the buffer counts its wait.
void MapWaitIsCounted()
{
    PrismRenderBuffer buffer(SdfPath("/waited"), nullptr);
    buffer.Allocate(GfVec3i(2048, 2048, 1), HdFormatFloat32Vec4, false);
    std::atomic<bool> stop{false};
    // The pause lets the Map have the buffer: with none between the clears it may never get the lock.
    auto clears = std::async(std::launch::async, [&] {
        for (; !stop.load(); std::this_thread::sleep_for(std::chrono::milliseconds(1)))
            buffer.Clear(VtValue(GfVec4f(1)));
    });
    bool counted = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!counted && std::chrono::steady_clock::now() < deadline) {
        const uint64_t before = buffer.GetMapWaitNanoseconds();
        buffer.Map();
        buffer.Unmap();
        counted = buffer.GetMapWaitNanoseconds() - before > 500'000;
    }
    stop.store(true);
    clears.get();
    if (!counted) throw std::runtime_error("the wait of a Map is not counted");
}
} // namespace

int main() {
    try {
        MapWaitIsCounted();
        PrismRenderBuffer buffer(SdfPath("/color"), nullptr);
        auto frame=std::make_shared<prism::hydra::PublishedFrame>();
        frame->generation=7;
        if (!buffer.Allocate(GfVec3i(2, 2, 1), HdFormatFloat32, false)) return 1;
        buffer.Clear(VtValue(1.0f));
        const auto* first = static_cast<const float*>(buffer.Map());
        auto publish = std::async(std::launch::async, [&] {
            const float value = 2;
            for (unsigned y=0;y<2;++y) for (unsigned x=0;x<2;++x)
                buffer.WriteFloat(x,y,&value,1,false);
            buffer.Publish(frame);
        });
        // A blocked publication never returns: the deadline only has to
        // outlast a slow machine.
        if (publish.wait_for(std::chrono::seconds(30)) != std::future_status::ready) {
            buffer.Unmap();
            throw std::runtime_error("publication blocked on a mapped image");
        }
        publish.get();
        if (first[0]!=1 || first[3]!=1) throw std::runtime_error("mapped generation was overwritten");
        if(buffer.Capture().frame) throw std::runtime_error("mapped metadata changed during publication");
        // Nested mappings pin the same generation until all users release it.
        if (buffer.Map()!=first) throw std::runtime_error("nested mapping changed generation");
        buffer.Unmap();
        buffer.Unmap();
        auto* second = static_cast<const float*>(buffer.Map());
        const auto retained=buffer.Capture();
        if(retained.frame!=frame || retained.width!=2 || retained.height!=2)
            throw std::runtime_error("published metadata does not match pixels");
        if(second[0]!=2 || second[3]!=2) throw std::runtime_error("publication missing");
        buffer.Allocate(GfVec3i(3,1,1),HdFormatFloat32,false);
        if(buffer.Capture().width!=2 || buffer.Capture().frame!=frame)
            throw std::runtime_error("resize changed mapped metadata");
        if(second[3]!=2) throw std::runtime_error("resize invalidated mapping");
        buffer.Unmap();
        if(buffer.Capture().width!=3 || buffer.Capture().frame)
            throw std::runtime_error("allocation retained stale metadata");
        if(retained.frame->generation!=7 || reinterpret_cast<float const*>(retained.pixels->data())[3]!=2)
            throw std::runtime_error("captured view did not retain frame lifetime");
        buffer.PublishPreviewFloat(1,1,{3.0f},1);
        auto* preview=static_cast<const float*>(buffer.Map());
        if(preview[0]!=3 || preview[2]!=3) throw std::runtime_error("preview expansion failed");
        buffer.Unmap();
        // A buffer that has not shown a frame holds its clear value in every
        // pixel, including after a resize, and a shown frame is never cleared.
        {
            auto allEqual = [](PrismRenderBuffer &b, const float *expected,
                               size_t components) {
                const auto *data = static_cast<const float *>(b.Map());
                bool same = data != nullptr;
                const size_t pixels = static_cast<size_t>(b.GetWidth()) * b.GetHeight();
                for (size_t p = 0; same && p < pixels; ++p)
                    for (size_t c = 0; c < components; ++c)
                        same &= data[p * components + c] == expected[c];
                b.Unmap();
                return same;
            };
            PrismRenderBuffer color(SdfPath("/clearColor"), nullptr);
            PrismRenderBuffer depth(SdfPath("/clearDepth"), nullptr);
            PrismRenderBuffer ids(SdfPath("/clearIds"), nullptr);
            if (!color.Allocate(GfVec3i(5, 3, 1), HdFormatFloat32Vec4, false) ||
                !depth.Allocate(GfVec3i(5, 3, 1), HdFormatFloat32, false) ||
                !ids.Allocate(GfVec3i(5, 3, 1), HdFormatInt32, false))
                throw std::runtime_error("clear allocation failed");
            if (!color.NeedsInitialClear())
                throw std::runtime_error("fresh buffer does not need a clear");
            const float colorClear[4] = {0.25f, 0.5f, 0.75f, 1.0f};
            const float depthClear[1] = {1.0f};
            if (!color.ApplyInitialClear(VtValue(GfVec4f(0.25f, 0.5f, 0.75f, 1.0f))) ||
                !depth.ApplyInitialClear(VtValue(1.0f)) ||
                !ids.ApplyInitialClear(VtValue(-1)))
                throw std::runtime_error("initial clear was not applied");
            if (!allEqual(color, colorClear, 4) || !allEqual(depth, depthClear, 1))
                throw std::runtime_error("clear value missing from a float pixel");
            const auto *idData = static_cast<const int *>(ids.Map());
            bool idsCleared = idData != nullptr;
            for (size_t p = 0; idsCleared && p < 15; ++p) idsCleared &= idData[p] == -1;
            ids.Unmap();
            if (!idsCleared) throw std::runtime_error("clear value missing from an id pixel");
            if (color.NeedsInitialClear() ||
                color.ApplyInitialClear(VtValue(GfVec4f(9.0f))))
                throw std::runtime_error("buffer was cleared twice");

            // A published frame is never overwritten by a later clear.
            const float shown[4] = {0.5f, 0.25f, 0.125f, 1.0f};
            for (unsigned y = 0; y < 3; ++y) for (unsigned x = 0; x < 5; ++x)
                color.WriteFloat(x, y, shown, 4, false);
            color.Publish();
            if (color.ApplyInitialClear(VtValue(GfVec4f(0.25f, 0.5f, 0.75f, 1.0f))) ||
                !allEqual(color, shown, 4))
                throw std::runtime_error("clear touched a published frame");
            PrismRenderBuffer previewed(SdfPath("/clearPreview"), nullptr);
            previewed.Allocate(GfVec3i(4, 4, 1), HdFormatFloat32Vec4, false);
            previewed.PublishPreviewFloat(1, 1, {0.5f, 0.5f, 0.5f, 1.0f}, 4);
            const float previewValue[4] = {0.5f, 0.5f, 0.5f, 1.0f};
            if (previewed.NeedsInitialClear() ||
                previewed.ApplyInitialClear(VtValue(GfVec4f(0.0f))) ||
                !allEqual(previewed, previewValue, 4))
                throw std::runtime_error("clear touched a preview frame");

            // Reallocation starts over: zeros are replaced by the clear value.
            color.Allocate(GfVec3i(7, 2, 1), HdFormatFloat32Vec4, false);
            const float zeros[4] = {0, 0, 0, 0};
            if (!allEqual(color, zeros, 4) || !color.NeedsInitialClear())
                throw std::runtime_error("reallocated buffer is not pending a clear");
            color.ApplyInitialClear(VtValue(GfVec4f(0.25f, 0.5f, 0.75f, 1.0f)));
            if (!allEqual(color, colorClear, 4))
                throw std::runtime_error("resized buffer was presented zero-filled");
            depth.Allocate(GfVec3i(2, 6, 1), HdFormatFloat32, false);
            depth.ApplyInitialClear(VtValue(1.0f));
            if (!allEqual(depth, depthClear, 1))
                throw std::runtime_error("resized depth buffer was not cleared");
        }
        auto checkIntegerFormat = [&]<typename Component>(
            HdFormat format, size_t components) {
            PrismRenderBuffer integerBuffer(SdfPath("/integer"), nullptr);
            if (!integerBuffer.Allocate(GfVec3i(2, 1, 1), format, false))
                throw std::runtime_error("integer format allocation failed");
            const int lowInput[4] = {
                std::numeric_limits<int>::min(), -17, 40000, -40000};
            const int highInput[4] = {
                std::numeric_limits<int>::max(), 17, 90000, 23};
            integerBuffer.WriteInt(0, 0, lowInput, components);
            integerBuffer.WriteInt(1, 0, highInput, components);
            integerBuffer.Publish();
            integerBuffer.Resolve();
            const Component *pixels = static_cast<Component const *>(integerBuffer.Map());
            if (!pixels) throw std::runtime_error("integer mapping failed");
            for (size_t c = 0; c < components; ++c) {
                const long long low = std::clamp<long long>(
                    lowInput[c], std::numeric_limits<Component>::lowest(),
                    std::numeric_limits<Component>::max());
                const long long high = std::clamp<long long>(
                    highInput[c], std::numeric_limits<Component>::lowest(),
                    std::numeric_limits<Component>::max());
                if (pixels[c] != static_cast<Component>(low) ||
                    pixels[components + c] != static_cast<Component>(high))
                    throw std::runtime_error("integer write lost or misclamped a component");
            }
            integerBuffer.Unmap();

            integerBuffer.Clear(VtValue(-3));
            const Component *cleared = static_cast<Component const *>(integerBuffer.Map());
            if (!cleared) throw std::runtime_error("integer clear mapping failed");
            for (size_t i = 0; i < 2 * components; ++i) {
                const long long expected = std::clamp<long long>(
                    i % components == 0 ? -3 : 0,
                    std::numeric_limits<Component>::lowest(),
                    std::numeric_limits<Component>::max());
                if (cleared[i] != static_cast<Component>(expected))
                    throw std::runtime_error("integer clear used the wrong component width");
            }
            integerBuffer.Unmap();

            integerBuffer.PublishPreviewInt(1, 1,
                std::vector<int>(lowInput, lowInput + components), components);
            const Component *preview = static_cast<Component const *>(integerBuffer.Map());
            if (!preview) throw std::runtime_error("integer preview mapping failed");
            for (size_t c = 0; c < components; ++c) {
                const long long expected = std::clamp<long long>(
                    lowInput[c], std::numeric_limits<Component>::lowest(),
                    std::numeric_limits<Component>::max());
                if (preview[c] != static_cast<Component>(expected) ||
                    preview[components + c] != static_cast<Component>(expected))
                    throw std::runtime_error("integer preview lost or misclamped a component");
            }
            integerBuffer.Unmap();
        };
        checkIntegerFormat.template operator()<int16_t>(HdFormatInt16, 1);
        checkIntegerFormat.template operator()<int16_t>(HdFormatInt16Vec2, 2);
        checkIntegerFormat.template operator()<int16_t>(HdFormatInt16Vec3, 3);
        checkIntegerFormat.template operator()<int16_t>(HdFormatInt16Vec4, 4);
        checkIntegerFormat.template operator()<uint16_t>(HdFormatUInt16, 1);
        checkIntegerFormat.template operator()<uint16_t>(HdFormatUInt16Vec2, 2);
        checkIntegerFormat.template operator()<uint16_t>(HdFormatUInt16Vec3, 3);
        checkIntegerFormat.template operator()<uint16_t>(HdFormatUInt16Vec4, 4);
        checkIntegerFormat.template operator()<int32_t>(HdFormatInt32, 1);
        checkIntegerFormat.template operator()<int32_t>(HdFormatInt32Vec2, 2);
        checkIntegerFormat.template operator()<int32_t>(HdFormatInt32Vec3, 3);
        checkIntegerFormat.template operator()<int32_t>(HdFormatInt32Vec4, 4);

        PrismRenderBuffer multisampled(SdfPath("/multisampled"), nullptr);
        if (!multisampled.Allocate(GfVec3i(1, 1, 1), HdFormatInt32, true) ||
            !multisampled.IsMultiSampled())
            throw std::runtime_error("multisampled allocation metadata was lost");
        const int largeId = 16777217;
        multisampled.WriteInt(0, 0, &largeId, 1);
        multisampled.Publish();
        multisampled.Resolve();
        const int *resolved = static_cast<int const *>(multisampled.Map());
        if (!resolved || resolved[0] != largeId)
            throw std::runtime_error("Resolve did not expose the published single-image result");
        multisampled.Unmap();

        PrismRenderBuffer floatToInt(SdfPath("/floatToInt"), nullptr);
        if (!floatToInt.Allocate(GfVec3i(1, 1, 1), HdFormatInt32Vec4, false))
            throw std::runtime_error("float-to-integer allocation failed");
        const float exceptionalValues[4] = {
            std::numeric_limits<float>::quiet_NaN(),
            std::numeric_limits<float>::infinity(),
            -std::numeric_limits<float>::infinity(), 123.75f};
        floatToInt.WriteFloat(0, 0, exceptionalValues, 4, false);
        floatToInt.Publish();
        const int *converted = static_cast<int const *>(floatToInt.Map());
        if (!converted || converted[0] != 0 ||
            converted[1] != std::numeric_limits<int32_t>::max() ||
            converted[2] != std::numeric_limits<int32_t>::min() ||
            converted[3] != 123)
            throw std::runtime_error("float-to-int conversion was not bounded");
        floatToInt.Unmap();

        PrismRenderBuffer unsupported(SdfPath("/unsupported"), nullptr);
        if (unsupported.Allocate(GfVec3i(1, 1, 1), HdFormatFloat32UInt8, false))
            throw std::runtime_error("unsupported packed format was allocated");
        PrismRenderBuffer presentation(SdfPath("/presentation"), nullptr);
        presentation.Allocate(GfVec3i(3, 1, 1), HdFormatFloat32Vec4, false);
        const float miss[4] = {0, 0, 0, 0};
        const float edge[4] = {.125f, .25f, .375f, .5f};
        const float opaque[4] = {2, 3, 4, 1};
        presentation.WriteFloat(0, 0, miss, 4, false);
        presentation.WriteFloat(1, 0, edge, 4, false);
        presentation.WriteFloat(2, 0, opaque, 4, false);
        presentation.Publish(frame);
        auto raw = presentation.Capture();
        const auto original = *raw.pixels;
        presentation.SetPresentationClearColor(VtValue(GfVec4f(.25f, .5f, .75f, 1)));
        auto viewport = presentation.CapturePresentation();
        const float *shown = reinterpret_cast<float const *>(viewport.pixels->data());
        const float expected[12] = {.25f, .5f, .75f, 1, .25f, .5f, .75f, 1, 2, 3, 4, 1};
        if (!std::equal(shown, shown + 12, expected) || viewport.frame != frame ||
            *presentation.Capture().pixels != original)
            throw std::runtime_error("viewport background changed raw RGBA or mishandled premultiplied edges");
        if (presentation.CapturePresentation().pixels != viewport.pixels)
            throw std::runtime_error("unchanged viewport upload rebuilt its presentation copy");
        const float *exported = static_cast<float const *>(presentation.Map());
        if (!std::equal(exported, exported + 4, miss) || !std::equal(exported + 4, exported + 8, edge))
            throw std::runtime_error("rendered-image mapping contains the viewport background");
        presentation.Unmap();
        presentation.SetPresentationClearColor(VtValue(GfVec4f(.5f, .25f, 0, 1)));
        auto changedBackground = presentation.CapturePresentation();
        const float *changed = reinterpret_cast<float const *>(changedBackground.pixels->data());
        if (changed[0] != .5f || changed[1] != .25f || changed[2] != 0 ||
            *presentation.Capture().pixels != original || !std::equal(shown, shown + 12, expected))
            throw std::runtime_error("clear color update changed raw pixels or an immutable presentation copy");
        presentation.SetPresentationClearColor(VtValue(GfVec4f(.25f, .5f, .75f, 0)));
        if (presentation.CapturePresentation().pixels != raw.pixels)
            throw std::runtime_error("transparent GPU export clear changed raw RGBA upload");
        presentation.SetPresentationClearColor(VtValue(GfVec4f(.25f, .5f, .75f, .5f)));
        auto translucent = presentation.CapturePresentation();
        const float *partial = reinterpret_cast<float const *>(translucent.pixels->data());
        if (partial[0] != .125f || partial[3] != .5f || partial[4] != .1875f || partial[7] != .75f)
            throw std::runtime_error("presentation upload ignored clear color alpha");
        presentation.SetPresentationClearColor(VtValue());
        if (presentation.CapturePresentation().pixels != raw.pixels)
            throw std::runtime_error("non-color AOV was composited with the background");
        auto refinement = std::make_shared<std::vector<uint8_t>>(original);
        float *refined = reinterpret_cast<float *>(refinement->data());
        refined[0] = .125f; refined[1] = .25f; refined[2] = .375f; refined[3] = .5f;
        presentation.SetPresentationPixels(refinement, frame);
        presentation.SetPresentationClearColor(VtValue(GfVec4f(0)));
        if (presentation.CapturePresentation().pixels != refinement ||
            *presentation.Capture().pixels != original ||
            presentation.CapturePublished().pixels != raw.pixels)
            throw std::runtime_error("display refinement changed committed raw publication");
        exported = static_cast<float const *>(presentation.Map());
        if (!std::equal(exported, exported + 4, miss))
            throw std::runtime_error("display refinement changed raw export mapping");
        presentation.Unmap();
        presentation.SetPresentationClearColor(VtValue(GfVec4f(.25f, .5f, .75f, 1)));
        auto refinedBackground = presentation.CapturePresentation();
        const float *composed = reinterpret_cast<float const *>(refinedBackground.pixels->data());
        if (composed[0] != .25f || composed[1] != .5f || composed[2] != .75f || composed[3] != 1)
            throw std::runtime_error("viewport background ignored the progressive display pixels");
        presentation.SetPresentationClearColor(VtValue(GfVec4f(0)));
        auto heldRefinement = presentation.CapturePresentation();
        presentation.ClearPresentationPixels();
        if (presentation.CapturePresentation().pixels != raw.pixels ||
            heldRefinement.pixels != refinement || (*heldRefinement.pixels)[0] != (*refinement)[0])
            throw std::runtime_error("cancellation changed raw pixels or held immutable refinement");
        presentation.SetPresentationPixels(refinement, frame);
        presentation.Publish(frame);
        if (presentation.CapturePresentation().pixels != presentation.Capture().pixels)
            throw std::runtime_error("complete sample publication retained a partial override");
        auto oldPinned = presentation.Capture();
        presentation.Map();
        auto nextFrame = std::make_shared<prism::hydra::PublishedFrame>();
        nextFrame->generation = 8;
        presentation.WriteFloat(0, 0, opaque, 4, false);
        presentation.Publish(nextFrame);
        auto newest = presentation.CapturePublished();
        auto nextRefinement = std::make_shared<std::vector<uint8_t>>(*newest.pixels);
        presentation.SetPresentationPixels(nextRefinement, nextFrame);
        auto pinnedPresentation = presentation.CapturePresentation();
        if (pinnedPresentation.frame != oldPinned.frame || pinnedPresentation.pixels != oldPinned.pixels ||
            presentation.CapturePublished().frame != nextFrame)
            throw std::runtime_error("new-camera refinement replaced an older mapped geometric frame");
        presentation.Unmap();
        if (presentation.CapturePresentation().pixels != nextRefinement)
            throw std::runtime_error("latest refinement did not appear after releasing old frame mapping");
        presentation.ResetSamples();
        if (presentation.CapturePresentation().pixels != newest.pixels)
            throw std::runtime_error("accumulation reset retained partial display pixels");
        presentation.SetPresentationPixels(nextRefinement, nextFrame);
        presentation.Allocate(GfVec3i(1, 1, 1), HdFormatFloat32Vec4, false);
        presentation.SetPresentationPixels(nextRefinement, nextFrame);
        auto resizedPresentation = presentation.CapturePresentation();
        if (resizedPresentation.width != 1 || resizedPresentation.frame ||
            resizedPresentation.pixels != presentation.CapturePublished().pixels)
            throw std::runtime_error("resize accepted stale refinement dimensions or frame metadata");
        {
            PrismRenderBuffer tiled(SdfPath("/tiled"),nullptr);
            tiled.Allocate(GfVec3i(65,35,1),HdFormatFloat32Vec4,false);
            tiled.Clear(VtValue(GfVec4f(0)));
            tiled.Publish(frame);
            const auto base=tiled.CapturePublished();
            auto tile=std::make_shared<PrismRenderBuffer::PresentationTile>();
            tile->x=64; tile->y=32; tile->width=1; tile->height=3;
            tile->rgba={.1f,.2f,.3f,.5f,.4f,.5f,.6f,.75f,.7f,.8f,.9f,1};
            auto packet=std::make_shared<PrismRenderBuffer::PresentationSnapshot>();
            packet->base=base; packet->pass=0; packet->revision=1;
            packet->tiles.resize(9); packet->tiles[8]=tile;
            tiled.SetPresentationSnapshot(packet);
            auto state=tiled.CapturePresentationState();
            if (state.snapshot!=packet || state.raw.pixels!=base.pixels ||
                tiled.GetPresentationCopyBytes()!=0)
                throw std::runtime_error("native tile capture materialized or changed raw storage");
            const auto materialized=tiled.CapturePresentation();
            auto const *values=reinterpret_cast<float const *>(materialized.pixels->data());
            for(unsigned y=0;y<35;++y) for(unsigned x=0;x<65;++x) {
                const size_t offset=(size_t(y)*65+x)*4;
                for(size_t c=0;c<4;++c) {
                    float expected=x==64 && y>=32 ? tile->rgba[(y-32)*4+c] : 0;
                    if(values[offset+c]!=expected)
                        throw std::runtime_error("tile materialization changed edges or row orientation");
                }
            }
            const uint64_t copyBytes=tiled.GetPresentationCopyBytes();
            if (copyBytes!=size_t(65)*35*4*sizeof(float) ||
                tiled.CapturePresentation().pixels!=materialized.pixels ||
                tiled.GetPresentationCopyBytes()!=copyBytes)
                throw std::runtime_error("unchanged tile packet was copied more than once");
            auto newer=std::make_shared<PrismRenderBuffer::PresentationSnapshot>(*packet);
            newer->revision=3;
            auto added=std::make_shared<PrismRenderBuffer::PresentationTile>();
            added->x=0; added->y=0; added->width=1; added->height=1;
            added->rgba={1,0,0,1}; newer->tiles[0]=added;
            tiled.SetPresentationSnapshot(newer);
            tiled.SetPresentationSnapshot(packet);
            if (tiled.CapturePresentationState().snapshot!=newer || values[0]!=0)
                throw std::runtime_error("old tile revision replaced or mutated an immutable packet");
            auto malformed=std::make_shared<PrismRenderBuffer::PresentationSnapshot>(*newer);
            malformed->revision=4;
            auto outside=std::make_shared<PrismRenderBuffer::PresentationTile>(*added);
            outside->x=65; malformed->tiles[0]=outside;
            tiled.SetPresentationSnapshot(malformed);
            if (tiled.CapturePresentationState().snapshot!=newer)
                throw std::runtime_error("out-of-bounds tile packet was accepted");
            // PrismRT's own tasks pin without the copy; a host's Map shows the
            // tiles of the pass in flight, and Capture keeps the raw pixels.
            const uint64_t beforePin=tiled.GetPresentationCopyBytes();
            tiled.Pin();
            if (tiled.GetPresentationCopyBytes()!=beforePin)
                throw std::runtime_error("Pin built the mapped tile copy");
            auto const *mapped=static_cast<float const *>(tiled.Map());
            if (mapped[0]!=1 || mapped[1]!=0 || mapped[3]!=1 ||
                mapped[(size_t(32)*65+64)*4]!=tile->rgba[0])
                throw std::runtime_error("Map does not show the tiles of the pass in flight");
            if (reinterpret_cast<float const *>(tiled.Capture().pixels->data())[0]!=0)
                throw std::runtime_error("tile presentation changed the raw pinned pixels");
            if (tiled.Map()!=mapped) throw std::runtime_error("nested Map changed the tile view");
            tiled.Unmap();
            tiled.WriteFloat(0,0,opaque,4,false);
            tiled.Publish(frame); // Same camera/frame, different sample publication.
            auto nextPacket=std::make_shared<PrismRenderBuffer::PresentationSnapshot>(*newer);
            nextPacket->base=tiled.CapturePublished(); nextPacket->pass=1;
            tiled.SetPresentationSnapshot(nextPacket);
            if (tiled.CapturePresentationState().snapshot || tiled.CapturePresentation().pixels!=base.pixels)
                throw std::runtime_error("new-sample tiles were applied to a pinned older raw sample");
            if (mapped[0]!=1) throw std::runtime_error("a later publication changed mapped pixels");
            tiled.Unmap(); tiled.Unmap();
            if(tiled.CapturePresentationState().snapshot!=nextPacket)
                throw std::runtime_error("latest tile packet missing after unmap");
            tiled.ClearPresentationPixels();
            if(tiled.CapturePresentationState().snapshot ||
               tiled.CapturePresentation().pixels!=nextPacket->base.pixels || values[0]!=0)
                throw std::runtime_error("tile cancellation changed a retained immutable view");
            tiled.SetPresentationSnapshot(packet);
            if(tiled.CapturePresentationState().snapshot)
                throw std::runtime_error("stale raw-base tile packet accepted");
            tiled.SetPresentationSnapshot(nextPacket);
            tiled.Allocate(GfVec3i(2,2,1),HdFormatFloat32Vec4,false);
            tiled.SetPresentationSnapshot(nextPacket);
            if(tiled.CapturePresentationState().snapshot)
                throw std::runtime_error("resize retained incompatible tile packet");
        }
        {
            // The denoised display (prism:denoise:enabled): shown for its frame,
            // over refinement tiles and later passes, and mapped as the colour
            // AOV; Capture keeps the raw accumulation.
            PrismRenderBuffer denoised(SdfPath("/denoised"), nullptr);
            denoised.Allocate(GfVec3i(2, 1, 1), HdFormatFloat32Vec4, false);
            auto first = std::make_shared<prism::hydra::PublishedFrame>();
            const float raw[4] = {1, 1, 1, 1};
            for (unsigned x = 0; x < 2; ++x) denoised.WriteFloat(x, 0, raw, 4, false);
            denoised.Publish(first);
            auto shown = std::make_shared<std::vector<uint8_t>>(*denoised.CapturePublished().pixels);
            reinterpret_cast<float *>(shown->data())[0] = .5f;
            auto stale = std::make_shared<prism::hydra::PublishedFrame>();
            denoised.SetDenoisedPresentation(shown, stale);
            if (denoised.HasDenoisedPresentation(first) ||
                denoised.CapturePresentation().pixels != denoised.CapturePublished().pixels)
                throw std::runtime_error("denoised display accepted for another frame");
            denoised.SetDenoisedPresentation(std::make_shared<std::vector<uint8_t>>(4), first);
            if (denoised.HasDenoisedPresentation(first))
                throw std::runtime_error("denoised display of the wrong size accepted");
            denoised.SetDenoisedPresentation(shown, first);
            if (!denoised.HasDenoisedPresentation(first) || denoised.CapturePresentation().pixels != shown ||
                denoised.CapturePresentationState().snapshot)
                throw std::runtime_error("denoised display not presented");
            const auto *mapped = static_cast<const float *>(denoised.Map());
            if (mapped[0] != .5f) throw std::runtime_error("Map did not return the denoised colour");
            if (reinterpret_cast<const float *>(denoised.Capture().pixels->data())[0] != 1)
                throw std::runtime_error("denoised display changed the raw accumulation");
            denoised.Unmap();
            // A later pass of the same accumulation keeps it.
            for (unsigned x = 0; x < 2; ++x) denoised.WriteFloat(x, 0, raw, 4, false);
            denoised.Publish(first);
            if (denoised.CapturePresentation().pixels != shown)
                throw std::runtime_error("a pass of the same accumulation dropped the denoised display");
            // A new accumulation (frame) does not.
            auto second = std::make_shared<prism::hydra::PublishedFrame>();
            for (unsigned x = 0; x < 2; ++x) denoised.WriteFloat(x, 0, raw, 4, false);
            denoised.Publish(second);
            if (denoised.HasDenoisedPresentation(second) || denoised.CapturePresentation().pixels == shown)
                throw std::runtime_error("a new accumulation showed the previous denoised display");
            if (static_cast<const float *>(denoised.Map())[0] != 1)
                throw std::runtime_error("a new accumulation mapped the previous denoised colour");
            denoised.Unmap();
            denoised.SetDenoisedPresentation(std::make_shared<std::vector<uint8_t>>(*shown), second);
            denoised.Allocate(GfVec3i(2, 1, 1), HdFormatFloat32Vec4, false);
            if (denoised.HasDenoisedPresentation(second))
                throw std::runtime_error("reallocation kept the denoised display");
            // A restart of the same frame's accumulation (texture streaming)
            // drops it too.
            for (unsigned x = 0; x < 2; ++x) denoised.WriteFloat(x, 0, raw, 4, false);
            denoised.Publish(second);
            denoised.SetDenoisedPresentation(std::make_shared<std::vector<uint8_t>>(*shown), second);
            denoised.BeginFrame(VtValue(GfVec4f(0)));
            if (denoised.HasDenoisedPresentation(second))
                throw std::runtime_error("a restarted accumulation kept the denoised display");
        }
        {
            // A half colour buffer maps the denoised colour in its own format.
            PrismRenderBuffer half(SdfPath("/halfDenoised"), nullptr);
            half.Allocate(GfVec3i(2, 1, 1), HdFormatFloat16Vec4, false);
            auto frame = std::make_shared<prism::hydra::PublishedFrame>();
            const float raw[4] = {1, 1, 1, 1};
            for (unsigned x = 0; x < 2; ++x) half.WriteFloat(x, 0, raw, 4, false);
            half.Publish(frame);
            const float rgba[8] = {.25f, .5f, .75f, 1, .125f, 0, 2, .5f};
            half.SetDenoisedPresentation(half.EncodeRgba(rgba, 2), frame);
            if (!half.HasDenoisedPresentation(frame))
                throw std::runtime_error("half denoised colour not accepted");
            const auto *mapped = static_cast<const GfHalf *>(half.Map());
            for (int i = 0; i < 8; ++i)
                if (float(mapped[i]) != rgba[i]) throw std::runtime_error("half denoised colour mapped wrongly");
            half.Unmap();
        }
        {
            // A render that made no image publishes the no-image value
            // everywhere, without a frame, while a mapper keeps its pixels.
            PrismRenderBuffer ids(SdfPath("/ids"), nullptr);
            ids.Allocate(GfVec3i(3, 2, 1), HdFormatInt32, false);
            const int id = 7;
            for (unsigned y = 0; y < 2; ++y)
                for (unsigned x = 0; x < 3; ++x) ids.WriteInt(x, y, &id, 1);
            ids.Publish(std::make_shared<prism::hydra::PublishedFrame>());
            const auto *pinned = static_cast<const int *>(ids.Map());
            ids.PublishCleared(VtValue(-1));
            if (pinned[0] != 7) throw std::runtime_error("clearing changed the mapped pixels");
            ids.Unmap();
            const auto view = ids.Capture();
            const auto *cleared = reinterpret_cast<const int *>(view.pixels->data());
            if (view.frame || std::any_of(cleared, cleared + 6, [](int v) { return v != -1; }))
                throw std::runtime_error("PublishCleared left an earlier image");
            PrismRenderBuffer color(SdfPath("/clearedColor"), nullptr);
            color.Allocate(GfVec3i(2, 1, 1), HdFormatFloat32Vec4, false);
            const float rgba[4] = {1, 1, 1, 1};
            for (unsigned x = 0; x < 2; ++x) color.WriteFloat(x, 0, rgba, 4, true);
            auto frame = std::make_shared<prism::hydra::PublishedFrame>();
            color.Publish(frame);
            color.SetDenoisedPresentation(std::make_shared<std::vector<uint8_t>>(*color.CapturePublished().pixels), frame);
            color.PublishCleared(VtValue(GfVec4f(0)));
            const auto shownColor = color.CapturePresentation();
            const auto *values = reinterpret_cast<const float *>(shownColor.pixels->data());
            if (std::any_of(values, values + 8, [](float v) { return v != 0.0f; }))
                throw std::runtime_error("PublishCleared kept a presentation copy of the earlier image");
            // The accumulation starts over.
            for (unsigned x = 0; x < 2; ++x) color.WriteFloat(x, 0, rgba, 4, true);
            color.Publish(frame);
            if (reinterpret_cast<const float *>(color.Capture().pixels->data())[0] != 1.0f)
                throw std::runtime_error("PublishCleared kept the accumulation");
        }
        // Previews publish through the working storage, recycling the image a
        // preview replaced: every pixel of each preview is written, a mapped
        // image is never written, and passes and previews alternate.
        {
            PrismRenderBuffer recycled(SdfPath("/recycledPreview"), nullptr);
            if (!recycled.Allocate(GfVec3i(8, 4, 1), HdFormatFloat32Vec4, false))
                throw std::runtime_error("preview allocation failed");
            auto preview = [&](float v) {
                recycled.PublishPreviewFloat(2, 1, {v, v, v, 1.0f, v, v, v, 1.0f}, 4, {}, true);
            };
            auto shows = [&](float v, const void **where = nullptr) {
                const auto *data = static_cast<const float *>(recycled.Map());
                if (where) *where = data;
                bool same = data != nullptr;
                for (size_t p = 0; same && p < 32; ++p)
                    same = data[p * 4] == v && data[p * 4 + 1] == v && data[p * 4 + 2] == v && data[p * 4 + 3] == 1.0f;
                recycled.Unmap();
                return same;
            };
            const void *first = nullptr, *third = nullptr;
            preview(1.0f);
            if (!shows(1.0f, &first)) throw std::runtime_error("first preview incomplete");
            preview(2.0f);
            if (!shows(2.0f)) throw std::runtime_error("second preview incomplete");
            preview(3.0f);
            if (!shows(3.0f, &third)) throw std::runtime_error("recycled preview incomplete");
            if (third != first) throw std::runtime_error("preview storage was not recycled");
            // A mapped preview stays as it was through later publications.
            const auto *held = static_cast<const float *>(recycled.Map());
            preview(4.0f);
            preview(5.0f);
            preview(6.0f);
            bool intact = true;
            for (size_t p = 0; p < 32; ++p) intact &= held[p * 4] == 3.0f;
            recycled.Unmap();
            if (!intact) throw std::runtime_error("a preview wrote into a mapped image");
            if (!shows(6.0f)) throw std::runtime_error("preview after a mapped one incomplete");
            // A pass after previews writes every pixel; a preview after it too.
            const float pass[4] = {7.0f, 7.0f, 7.0f, 1.0f};
            recycled.BeginFrame(VtValue(), false);
            for (unsigned y = 0; y < 4; ++y) for (unsigned x = 0; x < 8; ++x)
                recycled.WriteFloat(x, y, pass, 4, false);
            recycled.Publish();
            if (!shows(7.0f)) throw std::runtime_error("pass after previews incomplete");
            preview(8.0f);
            if (!shows(8.0f)) throw std::runtime_error("preview after a pass incomplete");
            // Block-expanded previews (ids) cover the buffer too.
            PrismRenderBuffer ids(SdfPath("/recycledIds"), nullptr);
            ids.Allocate(GfVec3i(5, 3, 1), HdFormatInt32, false);
            for (int round = 0; round < 3; ++round) {
                ids.PublishPreviewInt(2, 2, {round, round, round, round}, 1);
                const auto *data = static_cast<const int *>(ids.Map());
                bool all = true;
                for (size_t p = 0; p < 15; ++p) all &= data[p] == round;
                ids.Unmap();
                if (!all) throw std::runtime_error("id preview incomplete");
            }
            // A light AOV (float RGB) magnifies bilinearly to the values the
            // colour AOV's RGB gets from the same preview.
            {
                PrismRenderBuffer rgb(SdfPath("/smoothRgb"), nullptr), rgba(SdfPath("/smoothRgba"), nullptr);
                rgb.Allocate(GfVec3i(7, 5, 1), HdFormatFloat32Vec3, false);
                rgba.Allocate(GfVec3i(7, 5, 1), HdFormatFloat32Vec4, false);
                std::vector<float> three, four;
                for (int p = 0; p < 6; ++p) {
                    for (int c = 0; c < 3; ++c) {
                        three.push_back(float(p * 3 + c) * 0.25f);
                        four.push_back(float(p * 3 + c) * 0.25f);
                    }
                    four.push_back(1.0f);
                }
                rgb.PublishPreviewFloat(3, 2, three, 3, {}, true);
                rgba.PublishPreviewFloat(3, 2, four, 4, {}, true);
                const auto *a = static_cast<const float *>(rgb.Map());
                const auto *b = static_cast<const float *>(rgba.Map());
                bool same = a && b;
                bool varies = false;
                for (size_t p = 0; same && p < 35; ++p)
                    for (size_t c = 0; c < 3; ++c) {
                        same &= a[p * 3 + c] == b[p * 4 + c];
                        varies |= a[p * 3 + c] != a[c];
                    }
                rgb.Unmap();
                rgba.Unmap();
                if (!same || !varies) throw std::runtime_error("an RGB preview magnified unlike the colour's RGB");
            }
            // Full-size previews are encoded in place, without expansion.
            PrismRenderBuffer full(SdfPath("/fullPreview"), nullptr);
            full.Allocate(GfVec3i(3, 2, 1), HdFormatFloat32Vec4, false);
            std::vector<float> fullPixels(24);
            for (size_t i = 0; i < fullPixels.size(); ++i) fullPixels[i] = float(i);
            for (int round = 0; round < 3; ++round) {
                full.PublishPreviewFloat(3, 2, fullPixels, 4, {}, true);
                const auto *data = static_cast<const float *>(full.Map());
                bool same = true;
                for (size_t i = 0; i < fullPixels.size(); ++i) same &= data[i] == fullPixels[i];
                full.Unmap();
                if (!same) throw std::runtime_error("full-size preview differs from its source");
                for (float &v : fullPixels) v += 100.0f;
            }
            PrismRenderBuffer fullIds(SdfPath("/fullIds"), nullptr);
            fullIds.Allocate(GfVec3i(3, 2, 1), HdFormatInt32, false);
            fullIds.PublishPreviewInt(3, 2, {0, 1, 2, 3, 4, 5}, 1);
            {
                const auto *data = static_cast<const int *>(fullIds.Map());
                bool same = true;
                for (int i = 0; i < 6; ++i) same &= data[i] == i;
                fullIds.Unmap();
                if (!same) throw std::runtime_error("full-size id preview differs from its source");
            }
        }
        ImageRevisionPerOperation();
        ImageRevisionOfRandomOperations();
        std::cout << "Mapped storage survives publication, nested maps, and resize\n";
    } catch(const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
