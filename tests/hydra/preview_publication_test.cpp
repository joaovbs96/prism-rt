// The publication of interactive previews. The id outputs a task controller
// binds for picking and selection (primId, instanceId, elementId) keep their
// preview at its own size until something reads them; every other bound
// output is magnified to the view at once. A preview that repeats the last
// one republishes its pixels. Checks:
// - a deferred preview reads back as the bytes the immediate publication
//   writes (Int32 and float formats, block magnification and full size), and
//   is magnified once, at the first read;
// - a preview that stays on the card reads back as the immediate one, once,
//   and a picture the card cannot give leaves the publication before it with
//   its own frame; a host that reads one keeps nobody else waiting;
// - a host's own tasks get the colour and the depth of one preview on the
//   card, and its picks and selections the ids and the depth of that one;
// - a later publication replaces a deferred preview that nobody read;
// - a preview with the last one's values keeps its pixels with a new frame;
// - a filtered preview magnifies no id output unless it is read, and
//   reports the others as published;
// - whichever output a host reads after each preview of a camera move (as
//   it would display it), it holds that preview;
// - after convergence every bound output is bit-identical to a render
//   without a preview.
#include "integration_fixture.h"
#include "hydra/card_copy_check.h"
#include "hydra/card_presentation.h"
#include "hydra/stock_output.h"
#include "device/card_picture.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace pxr;
using namespace prism::hydra;
using namespace prism::hydra::test;

std::vector<uint8_t> Bytes(PrismRenderBuffer const &buffer)
{
    auto const view = buffer.Capture();
    return view.pixels ? *view.pixels : std::vector<uint8_t>{};
}

// The immediate and the deferred publication of the same preview agree.
void DeferredMatchesImmediate()
{
    struct Case {
        unsigned width, height, previewWidth, previewHeight;
    };
    for (Case const c : {Case{37, 23, 9, 6}, Case{32, 32, 16, 16}, Case{20, 12, 20, 12}}) {
        const size_t previewPixels = size_t(c.previewWidth) * c.previewHeight;
        std::vector<int> ids(previewPixels);
        for (size_t i = 0; i < ids.size(); ++i) ids[i] = int(i * 7 % 23) - 1;
        std::vector<float> normals(previewPixels * 3);
        for (size_t i = 0; i < normals.size(); ++i) normals[i] = float(i % 11) * 0.125f - 0.5f;
        for (bool floats : {false, true}) {
            const HdFormat format = floats ? HdFormatFloat32Vec3 : HdFormatInt32;
            PrismRenderBuffer immediate(SdfPath("/immediate"), nullptr), deferred(SdfPath("/deferred"), nullptr);
            immediate.Allocate(GfVec3i(int(c.width), int(c.height), 1), format, false);
            deferred.Allocate(GfVec3i(int(c.width), int(c.height), 1), format, false);
            if (floats) {
                immediate.PublishPreviewFloat(c.previewWidth, c.previewHeight, normals, 3);
                deferred.PublishPreviewFloat(c.previewWidth, c.previewHeight, normals, 3, {}, false, true);
            } else {
                immediate.PublishPreviewInt(c.previewWidth, c.previewHeight, ids, 1);
                deferred.PublishPreviewInt(c.previewWidth, c.previewHeight, ids, 1, {}, true);
            }
            Require(!immediate.HasDeferredPreview() && deferred.HasDeferredPreview(),
                    "a deferred preview was magnified at publication");
            Require(deferred.GetDeferredExpansions() == 0, "a deferred preview was magnified unread");
            const auto expected = Bytes(immediate);
            Require(!expected.empty() && Bytes(deferred) == expected,
                    "a deferred preview reads back other bytes than the immediate one");
            Require(deferred.GetDeferredExpansions() == 1 && !deferred.HasDeferredPreview(),
                    "a read did not magnify the deferred preview once");
            // Later readers (Map included) share that magnification.
            const void *mapped = deferred.Map();
            Require(mapped && std::memcmp(mapped, expected.data(), expected.size()) == 0,
                    "Map of a deferred preview hands out other bytes");
            deferred.Unmap();
            Require(deferred.GetDeferredExpansions() == 1, "a deferred preview was magnified twice");
        }
        // A publication after an unread deferred preview replaces it.
        PrismRenderBuffer buffer(SdfPath("/replaced"), nullptr);
        buffer.Allocate(GfVec3i(int(c.width), int(c.height), 1), HdFormatInt32, false);
        buffer.PublishPreviewInt(c.previewWidth, c.previewHeight, ids, 1, {}, true);
        for (unsigned y = 0; y < c.height; ++y)
            for (unsigned x = 0; x < c.width; ++x) {
                const int value = int(y * c.width + x);
                buffer.WriteInt(x, y, &value, 1);
            }
        buffer.Publish();
        Require(!buffer.HasDeferredPreview(), "a publication kept the deferred preview");
        const auto view = buffer.Capture();
        Require(view.pixels && view.pixels->size() == size_t(c.width) * c.height * sizeof(int32_t),
                "the publication after a deferred preview has the wrong size");
        const auto *values = reinterpret_cast<const int32_t *>(view.pixels->data());
        for (size_t i = 0; i < size_t(c.width) * c.height; ++i)
            Require(values[i] == int32_t(i), "the publication after a deferred preview shows the preview");
        Require(buffer.GetDeferredExpansions() == 0, "a replaced deferred preview was magnified");
    }
}

class HostGeometry final : public prism::device::CardGeometry {
public:
    explicit HostGeometry(std::shared_ptr<const prism::device::CardPixels> pixels) : _pixels(std::move(pixels)) {}
    std::shared_ptr<const prism::device::CardPixels> Read() const override { return _pixels; }

private:
    std::shared_ptr<const prism::device::CardPixels> _pixels;
};

// A picture on a card that is not there: its pixels are given, or refused.
class HostPicture final : public prism::device::CardPicture {
public:
    // `late`: so many reads give nothing before the pixels are there.
    // `geometry`: gives the hits and the depth without a read, as a device does.
    explicit HostPicture(std::shared_ptr<const prism::device::CardPixels> pixels, int late = 0, bool geometry = false)
        : _pixels(std::move(pixels)), _late(late), _geometry(geometry) {}
    Memory const &SharedMemory() const override { return _memory; }
    prism::device::CardSamples const &Samples() const override { return _samples; }
    bool ExportHandles(prism::device::SharedHandle *, prism::device::SharedHandle *, std::string *) const override { return false; }
    bool TakeSignal() override { return false; }
    void Retire() override {}
    std::shared_ptr<const prism::device::CardGeometry> Geometry() const override
    {
        return _geometry ? std::make_shared<const HostGeometry>(_pixels) : nullptr;
    }
    std::shared_ptr<const prism::device::CardPixels> Read(std::string *error) override
    {
        ++reads;
        if (_pixels && _late-- <= 0) return _pixels;
        *error = "refused by the test";
        return nullptr;
    }
    int reads = 0;

private:
    Memory _memory;
    prism::device::CardSamples _samples;
    std::shared_ptr<const prism::device::CardPixels> _pixels;
    int _late;
    bool _geometry;
};

// Publishes a preview from the card in one buffer, or in several.
struct CardOutput {
    PrismRenderBuffer *buffer;
    PrismRenderBuffer::CardRole role;
    PrismRenderBuffer::CardValues values;
};
std::shared_ptr<const CardPublication> PublishCards(std::shared_ptr<prism::device::CardPicture> const &picture,
                                                    std::vector<CardOutput> const &outputs,
                                                    std::shared_ptr<CardPresentation> const &presentation,
                                                    PrismRenderBuffer::Frame frame)
{
    auto publication = std::make_shared<CardPublication>();
    publication->serial = presentation->NextSerial();
    publication->frame = std::move(frame);
    publication->geometry = picture->Geometry();
    publication->presentation = presentation;
    for (CardOutput const &output : outputs) {
        publication->outputs.push_back({output.buffer, output.role, output.values});
        if (output.role == PrismRenderBuffer::CardRole::Colour) publication->colour = output.buffer->GetStockOutput();
    }
    for (CardOutput const &output : outputs) output.buffer->PublishCard(picture, publication);
    return publication;
}

// A preview on the card reads back as the immediate publication of its values.
void CardPreviewsMatchImmediate()
{
    using prism::device::CardPixels;
    struct Case {
        unsigned width, height, previewWidth, previewHeight;
    };
    const PrismRenderBuffer::OutputTransform transform =
        std::array<float, 9>{0.5f, 0.25f, 0.25f, 0.0f, 1.0f, 0.0f, 0.125f, 0.0f, 0.875f};
    for (Case const c : {Case{37, 23, 9, 6}, Case{20, 12, 20, 12}}) {
        auto pixels = std::make_shared<CardPixels>();
        pixels->width = c.previewWidth;
        pixels->height = c.previewHeight;
        const size_t count = size_t(c.previewWidth) * c.previewHeight;
        std::vector<int> ids(count);
        for (size_t i = 0; i < count; ++i) {
            for (int k = 0; k < 4; ++k) pixels->colour.push_back(float((i * 5 + k) % 17) * 0.0625f);
            pixels->depth.push_back(float(i % 9) * 0.125f);
            ids[i] = int(i % 7) - 1;
        }
        for (int output = 0; output < 3; ++output) {
            const HdFormat format = output == 0 ? HdFormatFloat32Vec4 : output == 1 ? HdFormatFloat32 : HdFormatInt32;
            PrismRenderBuffer immediate(SdfPath("/immediate"), nullptr), card(SdfPath("/card"), nullptr);
            for (auto *buffer : {&immediate, &card}) {
                buffer->Allocate(GfVec3i(int(c.width), int(c.height), 1), format, false);
                if (output == 0) buffer->SetOutputTransform(transform);
            }
            if (output == 2) immediate.PublishPreviewInt(c.previewWidth, c.previewHeight, ids, 1);
            else immediate.PublishPreviewFloat(c.previewWidth, c.previewHeight, output ? pixels->depth : pixels->colour,
                                               output ? 1 : 4, {}, output == 0);
            auto const values = [&, output](CardPixels const &read, std::vector<float> *floats, std::vector<int> *ints) {
                if (output == 0) *floats = read.colour;
                else if (output == 1) *floats = read.depth;
                else *ints = ids;
            };
            auto const presentation = std::make_shared<CardPresentation>();
            auto const picture = std::make_shared<HostPicture>(pixels);
            auto const frame = std::make_shared<const PublishedFrame>();
            using Role = PrismRenderBuffer::CardRole;
            const Role role = output == 0 ? Role::Colour : output == 1 ? Role::Depth : Role::Id;
            PublishCards(picture, {{&card, role, values}}, presentation, frame);
            auto const view = card.CaptureCard();
            Require(view.picture == picture && view.frame == frame && picture->reads == 0,
                    "a preview on the card was read at its publication");
            const auto expected = Bytes(immediate);
            const void *mapped = card.Map();
            Require(mapped && !expected.empty() && std::memcmp(mapped, expected.data(), expected.size()) == 0,
                    "a preview on the card reads back other bytes than the immediate one");
            card.Unmap();
            Require(picture->reads == 1 && Bytes(card) == expected && !card.CaptureCard().picture,
                    "a preview on the card was read twice, or is still offered after a read");
            // The card gives nothing: the publication before stays, with its own frame, through
            // later previews too.
            auto const lost = std::make_shared<HostPicture>(nullptr);
            for (int i = 0; i < 2; ++i) {
                PublishCards(lost, {{&card, role, values}}, presentation, std::make_shared<const PublishedFrame>());
                const void *shown = card.Map();
                Require(shown && std::memcmp(shown, expected.data(), expected.size()) == 0,
                        "a picture that the card refused changed the pixels");
                Require(card.Capture().frame == frame, "an old view has the frame of a refused picture");
                card.Unmap();
                Require(card.CapturePublished().frame == frame && card.CapturePresentationState().raw.frame == frame,
                        "an old view has the frame of a refused picture");
                Require(card.CaptureCard().picture == lost, "a refused picture is no longer tried");
            }
            // One that comes late is taken at the next read.
            auto const late = std::make_shared<HostPicture>(pixels, 1);
            auto const lateFrame = std::make_shared<const PublishedFrame>();
            PublishCards(late, {{&card, role, values}}, presentation, lateFrame);
            Require(card.Capture().frame == frame, "a late picture was shown before it came");
            Require(card.Capture().frame == lateFrame && Bytes(card) == expected, "a late picture was not taken");
        }
    }
    // A host that maps: the next previews go through host memory, then the card is tried again.
    CardPresentation presentation;
    presentation.Enable(true);
    Require(!presentation.NextPreview(), "a preview stays on the card with no viewport to show it");
    presentation.AddViewport(1);
    Require(presentation.NextPreview() && presentation.Fallback() != "the host reads the previews",
            "previews do not stay on the card");
    presentation.HostRead();
    int mapped = 0;
    while (mapped < 1000 && !presentation.NextPreview()) ++mapped;
    Require(mapped > 0 && mapped < 1000, "a host's Map does not hold the previews back for a while");
    presentation.Fail("a test");
    Require(!presentation.NextPreview() && presentation.Fallback() == "a test",
            "a failure does not end the previews on the card");
    presentation.Enable(true);
    Require(!presentation.NextPreview(), "a failure is forgotten though the setting did not change");
    presentation.Enable(false);
    Require(presentation.Fallback().empty() && !presentation.NextPreview(),
            "a preview stays on the card though the setting is off");
    presentation.Enable(true);
    Require(presentation.NextPreview(), "turning the setting on again does not try again");
    presentation.NotePreview(false, "a refusal");
    Require(presentation.Fallback() == "a refusal", "the device's reason is not reported");
    presentation.NotePreview(false);
    Require(presentation.Fallback() != "a refusal", "an old reason of the device is reported");
    presentation.NotePreview(true);
    Require(presentation.Fallback().empty() && presentation.Path() == std::string("gpu"),
            "a reason is reported for a preview on the card");
    // A device that has no pictures on the card is named before any other reason.
    presentation.NotePreview(false, "a refusal");
    presentation.SetDeviceReason("a device");
    Require(presentation.Fallback() == "a device", "the device is not the first reason");
    presentation.StockEmpty("another reason", true);
    Require(presentation.StockEmptyAnswers().contains("a device"), "an empty answer does not name the device");
    presentation.SetDeviceReason("");
    presentation.StockEmpty("another reason", true);
    Require(presentation.Fallback() == "a refusal" && presentation.StockEmptyAnswers().contains("another reason"),
            "a device that is gone is still the reason");
    presentation.NotePreview(true);
    // A driver that copies wrongly does so for every viewport.
    CardPresentation other;
    other.Enable(true);
    other.AddViewport(1);
    Require(other.NextPreview(), "a second viewport does not get previews on the card");
    presentation.Reject("wrong copies");
    Require(presentation.Fallback() == "wrong copies" && !other.NextPreview() && !other.Fallback().empty(),
            "wrong copies in one viewport leave the others on the card");
    presentation.Enable(false);
    presentation.Enable(true);
    Require(presentation.NextPreview() && other.NextPreview(), "turning the setting on again does not try again");
}

// Previews change between the card and host memory in the middle of a move: the setting is turned
// off and on, a CPU that rendered for the GPU hands over, or the device is lost.
void PreviewsChangeTheirWay()
{
    auto const presentation = std::make_shared<CardPresentation>();
    PrismRenderBuffer buffer(SdfPath("/way"), nullptr);
    buffer.Allocate(GfVec3i(16, 8, 1), HdFormatFloat32Vec4, false);
    auto frameOf = [](uint64_t revision) {
        auto frame = std::make_shared<PublishedFrame>();
        frame->cameraRevision = revision;
        return frame;
    };
    auto host = [&](float value, uint64_t revision) {
        buffer.PublishPreviewFloat(4, 2, std::vector<float>(32, value), 4, frameOf(revision), true);
    };
    auto card = [&](float value, uint64_t revision, bool lost = false) {
        auto pixels = std::make_shared<prism::device::CardPixels>();
        pixels->width = 4;
        pixels->height = 2;
        pixels->colour.assign(32, value);
        auto const picture = std::make_shared<HostPicture>(lost ? nullptr : pixels);
        PublishCards(picture, {{&buffer, PrismRenderBuffer::CardRole::Colour,
                                [](prism::device::CardPixels const &read, std::vector<float> *floats,
                                   std::vector<int> *) { *floats = read.colour; }}}, presentation, frameOf(revision));
        Require(buffer.CaptureCard().picture == picture && picture->reads == 0, "a preview on the card is not offered");
        return std::weak_ptr<HostPicture>(picture);
    };
    auto shows = [&](float value, uint64_t revision) {
        const auto view = buffer.Capture();
        const auto state = buffer.CapturePresentationState();
        return view.frame->cameraRevision == revision && state.raw.frame == view.frame &&
            *reinterpret_cast<const float *>(view.pixels->data()) == value;
    };
    host(1.0f, 1);
    Require(shows(1.0f, 1) && !buffer.CaptureCard().picture, "a preview in host memory");
    const auto drawn = card(2.0f, 2);
    host(3.0f, 3);
    Require(drawn.expired() && !buffer.CaptureCard().picture, "a preview in host memory keeps the card's before it");
    Require(shows(3.0f, 3), "a preview in host memory after one on the card");
    (void)card(4.0f, 4);
    Require(shows(4.0f, 4), "a preview on the card after one in host memory");
    const auto lost = card(5.0f, 5, true);
    Require(shows(4.0f, 4), "a lost card's preview changes what is shown");
    host(6.0f, 6);
    Require(shows(6.0f, 6) && lost.expired(), "the preview after a lost card");
    // The first pass of the full render.
    const auto last = card(7.0f, 7);
    buffer.BeginFrame(VtValue(GfVec4f(0.0f)), true);
    const float values[4] = {8.0f, 8.0f, 8.0f, 1.0f};
    for (unsigned y = 0; y < 8; ++y)
        for (unsigned x = 0; x < 16; ++x) buffer.WriteFloat(x, y, values, 4, false);
    buffer.Publish(frameOf(7));
    Require(shows(8.0f, 7) && last.expired(), "the first pass after a preview on the card");
}

// A host's own tasks: the read score, up to one read among three previews on the card.
void ReadsAreScored()
{
    // `unread` previews that nobody maps after each one that a host maps.
    auto host = [](int unread) {
        CardReadScore score;
        int through = 0, previews = 0;
        for (int round = 0; round < 60; ++round)
            for (int i = 0; i <= unread; ++i) {
                if (i == 0) score.Read();
                score.Next();
                through += score.Host();
                ++previews;
            }
        return double(through) / previews;
    };
    Require(host(0) > 0.9, "a host that reads every preview keeps them on the card");
    Require(host(1) > 0.8, "a host that reads every other preview keeps them on the card");
    Require(host(2) == 0.0 && host(3) == 0.0, "a host that reads one preview of three gets them through host memory");
    CardReadScore score;
    auto previews = [&](int count, bool read) {
        for (int i = 0; i < count; ++i) {
            if (read) for (int again = 0; again < 5; ++again) score.Read();
            score.Next();
        }
    };
    previews(2, true);
    Require(!score.Host(), "two reads end the previews on the card");
    previews(1, true);
    Require(score.Host(), "three reads in a row leave the previews on the card");
    previews(1000, true);
    previews(CardReadScore::kMost - 1, false);
    Require(score.Host(), "the previews go back to the card too early");
    previews(1, false);
    Require(!score.Host(), "a long time of reads is held against a host that has stopped");
}

// Stands for the textures of a colour buffer (stock_cards.h): gives an int as the resource.
class CountedOutput final : public StockOutput {
public:
    explicit CountedOutput(std::shared_ptr<CardPresentation> presentation) : _presentation(std::move(presentation)) {}
    VtValue Colour(PrismRenderBuffer const &buffer) override
    {
        auto const view = buffer.CaptureCard();
        shown.Show(refuse ? nullptr : view.publication);
        return view.picture && !refuse ? VtValue(1) : VtValue();
    }
    VtValue Depth(PrismRenderBuffer const &) override { return shown.TakeDepth() ? VtValue(2) : VtValue(); }
    bool Enabled() const override { return _presentation->Enabled(); }
    bool refuse = false;

private:
    std::shared_ptr<CardPresentation> _presentation;
};

// GetResource as a host's tasks call it, and what a pick or a selection maps between two draws.
void StockTasksGetOnePicture()
{
    using prism::device::CardPixels;
    using Role = PrismRenderBuffer::CardRole;
    auto const presentation = std::make_shared<CardPresentation>();
    presentation->Enable(true);
    presentation->AddViewport(1);
    presentation->SetStock(true);
    auto const output = std::make_shared<CountedOutput>(presentation);
    PrismRenderBuffer colour(SdfPath("/colour"), nullptr, nullptr, output), depth(SdfPath("/depth"), nullptr),
        ids(SdfPath("/ids"), nullptr);
    colour.Allocate(GfVec3i(8, 4, 1), HdFormatFloat32Vec4, false);
    depth.Allocate(GfVec3i(8, 4, 1), HdFormatFloat32, false);
    ids.Allocate(GfVec3i(8, 4, 1), HdFormatInt32, false);
    std::shared_ptr<HostPicture> picture;
    // The picture `value` has that colour and depth, and that id in every pixel. `outputs`: how many of
    // the three are published yet.
    std::vector<CardOutput> outputs{
        {&colour, Role::Colour, [](CardPixels const &read, std::vector<float> *floats, std::vector<int> *) { *floats = read.colour; }},
        {&depth, Role::Depth, [](CardPixels const &read, std::vector<float> *floats, std::vector<int> *) { *floats = read.depth; }},
        {&ids, Role::Id, [](CardPixels const &read, std::vector<float> *, std::vector<int> *ints) {
             ints->assign(read.hits.size() / 2, int(read.hits[0]));
         }}};
    auto make = [&](int value) {
        auto pixels = std::make_shared<CardPixels>();
        pixels->width = 4;
        pixels->height = 2;
        pixels->colour.assign(32, float(value));
        pixels->depth.assign(8, float(value));
        pixels->hits.assign(16, uint32_t(value));
        picture = std::make_shared<HostPicture>(pixels, 0, true);
        return picture;
    };
    auto publish = [&](int value) {
        auto const last = picture;
        PublishCards(make(value), outputs, presentation, std::make_shared<const PublishedFrame>());
        presentation->NotePreview(true);
        Require(!last || last->reads == 0, "a preview was read from the card");
    };
    auto draw = [&] {
        colour.Resolve();
        depth.Resolve();
        const bool first = !colour.GetResource(false).IsEmpty();
        return std::pair{first, !depth.GetResource(false).IsEmpty()};
    };
    auto id = [&] {
        const int value = *static_cast<const int *>(ids.Map());
        ids.Unmap();
        return value;
    };
    auto distance = [&] {
        const float value = *static_cast<const float *>(depth.Map());
        depth.Unmap();
        return int(value);
    };
    Require(!draw().first, "a texture before the first preview");
    publish(1);
    Require(depth.GetResource(false).IsEmpty(), "the depth gives a texture though the colour gave none");
    Require(draw() == std::pair(true, true) && draw() == std::pair(true, true), "a preview gives no textures");
    Require(depth.GetResource(false).IsEmpty(), "the depth of one answer is given twice");
    Require(!colour.GetResource(false).IsEmpty(), "the colour gives no texture");
    depth.Resolve();
    Require(depth.GetResource(false).IsEmpty(), "the depth shown alone gets the texture meant for another draw");
    distance(); // the map after an answer without a texture

    // A pick resolves before it maps, and the render thread is one preview ahead.
    draw();
    publish(2);
    ids.Resolve();
    depth.Resolve();
    Require(id() == 1 && distance() == 1 && id() == 1, "a pick reads another preview than the viewport shows");
    draw();
    Require(id() == 2 && distance() == 2, "a pick reads the preview before the shown one");
    Require(id() == 2, "a second map differs");
    publish(3);
    Require(id() == 2 && distance() == 2, "a preview that was read already is mixed with the next one");
    publish(4);
    Require(id() == 4 && distance() == 4, "a viewport that draws no more holds the ids back");
    draw();

    // The colour is published first: a draw between the outputs.
    {
        auto publication = std::make_shared<CardPublication>();
        publication->serial = presentation->NextSerial();
        publication->frame = std::make_shared<const PublishedFrame>();
        publication->geometry = make(5)->Geometry();
        publication->presentation = presentation;
        for (CardOutput const &o : outputs) publication->outputs.push_back({o.buffer, o.role, o.values});
        publication->colour = output;
        colour.PublishCard(picture, publication);
        Require(draw() == std::pair(true, true), "a preview whose depth is not published yet gives no depth");
        Require(id() == 5 && distance() == 5, "the ids are not those of the colour that is shown");
        depth.PublishCard(picture, publication);
        ids.PublishCard(picture, publication);
        Require(id() == 5 && distance() == 5, "the ids change with their own publication");
    }

    // A finished pass: whatever is shown, its own ids.
    publish(6);
    draw();
    publish(7);
    ids.BeginFrame(VtValue());
    for (unsigned y = 0; y < 4; ++y)
        for (unsigned x = 0; x < 8; ++x) {
            const int value = 70;
            ids.WriteInt(x, y, &value, 1);
        }
    ids.Publish(std::make_shared<const PublishedFrame>());
    Require(id() == 70, "the ids of a pass are hidden behind a preview's");
    Require(distance() == 6, "the depth is not that of the shown preview");

    // No texture for the colour: the task maps for itself, which is no read by the host.
    publish(8);
    output->refuse = true;
    const uint64_t read = presentation->read.load();
    for (int i = 9; i < 29; ++i) {
        PublishCards(make(i), outputs, presentation, std::make_shared<const PublishedFrame>());
        presentation->NotePreview(true);
        Require(draw() == std::pair(false, false), "a refused colour gives a texture");
        Require(*static_cast<const float *>(colour.Map()) == float(i), "a refused colour maps another preview");
        colour.Unmap();
        Require(distance() == i && id() == i, "the outputs differ after a refused colour");
    }
    Require(presentation->NextPreview() && presentation->read.load() == read + 20,
            "a task's own maps count as reads of the host");
    output->refuse = false;
    for (int i = 0; i < 3; ++i) {
        PublishCards(make(30 + i), outputs, presentation, std::make_shared<const PublishedFrame>());
        presentation->NotePreview(true);
        draw();
        for (int pick = 0; pick < 3; ++pick) (void)id(), (void)distance();
        Require(presentation->NextPreview(), "picks send the previews through host memory");
        colour.Map();
        colour.Unmap();
    }
    presentation->NotePreview(true);
    Require(!presentation->NextPreview() && presentation->Fallback() == "the host reads the previews",
            "a host that maps each preview's colour keeps them on the card");

    // The setting off, a new size: nothing is shown any more.
    presentation->Enable(false);
    presentation->Enable(true);
    picture.reset();
    publish(40);
    draw();
    publish(41);
    Require(id() == 40, "the shown preview is forgotten");
    presentation->Enable(false);
    Require(id() == 41, "with the setting off the ids are still the shown preview's");
    presentation->Enable(true);
    publish(42);
    draw();
    publish(43);
    colour.Allocate(GfVec3i(8, 4, 1), HdFormatFloat32Vec4, false);
    Require(id() == 43, "a colour buffer of a new size still shows a preview");
    Require(depth.GetResource(false).IsEmpty(), "the depth of a colour buffer that was made again gives a texture");
    // Pinned by PrismRT's own task.
    publish(44);
    colour.Pin();
    Require(colour.GetResource(false).IsEmpty(), "a pinned colour gives a texture");
    colour.Unmap();
    picture.reset();
    publish(45);
    Require(!colour.GetResource(false).IsEmpty(), "a colour gives no texture after its pin");
}

// Outputs whose first preview is on its way, and a device that gives the ids and the depth only with a read.
void OutputsJoinAPreview()
{
    using prism::device::CardPixels;
    using Role = PrismRenderBuffer::CardRole;
    auto pixels = std::make_shared<CardPixels>();
    pixels->width = 4;
    pixels->height = 2;
    pixels->colour.assign(32, 1.0f);
    pixels->depth.assign(8, 1.0f);
    pixels->hits.assign(16, 1u);
    for (bool geometry : {true, false}) {
        auto const presentation = std::make_shared<CardPresentation>();
        presentation->Enable(true);
        presentation->AddViewport(1);
        presentation->SetStock(true);
        auto const output = std::make_shared<CountedOutput>(presentation);
        PrismRenderBuffer colour(SdfPath("/colour"), nullptr, nullptr, output), depth(SdfPath("/depth"), nullptr),
            ids(SdfPath("/ids"), nullptr);
        colour.Allocate(GfVec3i(8, 4, 1), HdFormatFloat32Vec4, false);
        depth.Allocate(GfVec3i(8, 4, 1), HdFormatFloat32, false);
        ids.Allocate(GfVec3i(8, 4, 1), HdFormatInt32, false);
        auto publish = [&](bool all) {
            auto const picture = std::make_shared<HostPicture>(pixels, 0, geometry);
            auto publication = std::make_shared<CardPublication>();
            publication->serial = presentation->NextSerial();
            publication->frame = std::make_shared<const PublishedFrame>();
            publication->geometry = picture->Geometry();
            publication->presentation = presentation;
            publication->colour = output;
            publication->outputs = {
                {&colour, Role::Colour, [](CardPixels const &read, std::vector<float> *floats, std::vector<int> *) { *floats = read.colour; }},
                {&depth, Role::Depth, [](CardPixels const &read, std::vector<float> *floats, std::vector<int> *) { *floats = read.depth; }},
                {&ids, Role::Id, [](CardPixels const &read, std::vector<float> *, std::vector<int> *ints) {
                     ints->assign(read.hits.size() / 2, int(read.hits[0]));
                 }}};
            for (PrismRenderBuffer *buffer : {&colour, &depth, &ids}) buffer->JoinCard(*publication);
            for (PrismRenderBuffer *buffer : {&colour, &depth, &ids})
                if (all || buffer == &colour) buffer->PublishCard(picture, publication);
        };
        publish(false);
        colour.Resolve();
        depth.Resolve();
        Require(!colour.GetResource(false).IsEmpty() && !depth.GetResource(false).IsEmpty(),
                "a new depth buffer gives no texture while its first preview is on its way");
        // Maps at every preview: without a read of the card they may go on, with one they may not.
        for (PrismRenderBuffer *buffer : {&ids, &depth}) {
            for (int i = 0; i < 12; ++i) {
                publish(true);
                presentation->NotePreview(true);
                Require(buffer->Map() != nullptr, "an output has no pixels");
                buffer->Unmap();
            }
            Require(presentation->NextPreview() == geometry,
                    geometry ? "maps that read nothing from the card end the previews there"
                             : "maps that read the card each time keep the previews there");
            // In host memory as well they go on being counted.
            for (int i = 0; !geometry && i < 12; ++i) {
                const std::vector<int> values(8, 1);
                const std::vector<float> distances(8, 1.0f);
                if (buffer == &ids) ids.PublishPreviewInt(4, 2, values, 1);
                else depth.PublishPreviewFloat(4, 2, distances, 1);
                presentation->NotePreview(false);
                buffer->Map();
                buffer->Unmap();
                Require(!presentation->NextPreview(), "a host that maps each preview gets the card back");
            }
            for (int i = 0; i < 12; ++i) presentation->NotePreview(false);
            Require(presentation->NextPreview(), "a host that maps no more does not get the card back");
        }
    }
}

// A viewport draws and picks while the render thread publishes. Each map gives one whole picture, and
// never an older one than the map before.
void DrawsRunAgainstPublications()
{
    using prism::device::CardPixels;
    using Role = PrismRenderBuffer::CardRole;
    constexpr int kPreviews = 3000;
    auto const presentation = std::make_shared<CardPresentation>();
    presentation->Enable(true);
    presentation->AddViewport(1);
    presentation->SetStock(true);
    auto const output = std::make_shared<CountedOutput>(presentation);
    PrismRenderBuffer colour(SdfPath("/colour"), nullptr, nullptr, output), depth(SdfPath("/depth"), nullptr),
        ids(SdfPath("/ids"), nullptr);
    colour.Allocate(GfVec3i(8, 4, 1), HdFormatFloat32Vec4, false);
    depth.Allocate(GfVec3i(8, 4, 1), HdFormatFloat32, false);
    ids.Allocate(GfVec3i(8, 4, 1), HdFormatInt32, false);
    const std::vector<CardOutput> outputs{
        {&colour, Role::Colour, [](CardPixels const &read, std::vector<float> *floats, std::vector<int> *) { *floats = read.colour; }},
        {&depth, Role::Depth, [](CardPixels const &read, std::vector<float> *floats, std::vector<int> *) { *floats = read.depth; }},
        {&ids, Role::Id, [](CardPixels const &read, std::vector<float> *, std::vector<int> *ints) {
             ints->assign(read.hits.size() / 2, int(read.hits[0]));
         }}};
    std::atomic<bool> done{false};
    std::thread render([&] {
        for (int value = 1; value <= kPreviews; ++value) {
            auto pixels = std::make_shared<CardPixels>();
            pixels->width = 4;
            pixels->height = 2;
            pixels->colour.assign(32, float(value));
            pixels->depth.assign(8, float(value));
            pixels->hits.assign(16, uint32_t(value));
            PublishCards(std::make_shared<HostPicture>(pixels, 0, true), outputs, presentation,
                         std::make_shared<const PublishedFrame>());
            presentation->NotePreview(true);
        }
        done.store(true);
    });
    std::string wrong;
    int last = 0;
    float lastDepth = 0.0f;
    for (bool end = false; !end;) {
        end = done.load();
        colour.Resolve();
        depth.Resolve();
        (void)colour.GetResource(false);
        (void)depth.GetResource(false);
        auto const *id = static_cast<const int *>(ids.Map());
        if (id && std::any_of(id, id + 32, [&](int one) { return one != id[0]; })) wrong = "the ids are of two pictures";
        if (id && id[0] < last) wrong = "the ids go back to an older picture";
        if (id) last = id[0];
        ids.Unmap();
        auto const *distance = static_cast<const float *>(depth.Map());
        if (distance && std::any_of(distance, distance + 32, [&](float one) { return one != distance[0]; }))
            wrong = "the depth is of two pictures";
        if (distance && distance[0] < lastDepth) wrong = "the depth goes back to an older picture";
        if (distance) lastDepth = distance[0];
        depth.Unmap();
    }
    render.join();
    Require(wrong.empty(), wrong.c_str());
    Require(last == kPreviews && lastDepth == float(kPreviews), "the last preview is not the one that is mapped");
}

// Which copies of pictures are checked, and against what (card_copy_check.h).
void CopiesAreChecked()
{
    using prism::device::CardSamples;
    using prism::hydra::CardCopyCheck;
    for (unsigned size : {1u, 5u, 16u, 270u, 3840u})
        for (unsigned i = 0; i < CardSamples::kSide; ++i)
            Require(CardSamples::Place(i, size) < size && (i == 0 || CardSamples::Place(i - 1, size) <= CardSamples::Place(i, size)),
                    "a sample lies outside the picture");
    auto samples = [](float colour, float depth) {
        CardSamples result;
        result.colour.fill(colour);
        result.depth.fill(depth);
        return result;
    };
    CardCopyCheck moving;
    Require(moving.Due(samples(1.0f, 0.5f), true) && moving.Fresh(), "a new memory is not checked");
    moving.Passed(samples(1.0f, 0.5f), true);
    Require(moving.Due(samples(1.0f, 0.5f), true) && !moving.Fresh(), "a memory's second picture is not checked");
    moving.Passed(samples(2.0f, 0.25f), true);
    Require(!moving.Due(samples(3.0f, 0.75f), true), "the check does not end");
    // A light that moves changes the colour alone: the depth is proven when the camera moves.
    CardCopyCheck still;
    for (float colour : {1.0f, 2.0f}) still.Passed(samples(colour, 1.5f), true);
    for (int i = 0; i < 100; ++i)
        Require(!still.Due(samples(float(3 + i), i % 2 ? 1.5f : 1.0f), true), "a picture of the same depth is checked");
    Require(still.Due(samples(200.0f, 0.5f), true), "the first other depth is not checked");
    Require(!still.Due(samples(200.0f, 0.5f), false), "a depth that is not copied is checked");
    still.Passed(samples(200.0f, 0.5f), true);
    Require(!still.Due(samples(201.0f, 0.25f), true), "the check of a view that was still does not end");
    // The depth comes later.
    CardCopyCheck later;
    for (float colour : {1.0f, 2.0f}) later.Passed(samples(colour, 0.5f), false);
    Require(!later.Due(samples(3.0f, 0.5f), false) && later.Due(samples(3.0f, 0.5f), true), "a new depth is not checked");
    // Whatever the depths are, one is left that none of them has.
    CardSamples depths;
    for (size_t i = 0; i < depths.depth.size(); ++i) depths.depth[i] = (float(i) + 0.5f) / float(depths.depth.size() + 1);
    const float none = CardCopyCheck::NoDepth(depths);
    Require(none > 0.0f && none < 1.0f, "the depth before a copy lies outside the range");
    for (float depth : depths.depth)
        Require(!CardCopyCheck::Holds(std::array{depth}, std::array{none}, true), "a sample has the depth before a copy");
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    Require(CardCopyCheck::Holds(std::array{1.0f, nan, inf, -0.25f}, std::array{1.0f, nan, inf, -0.25f}, false),
            "an unchanged copy fails the check");
    Require(CardCopyCheck::Holds(std::array{-0.25f, 0.5f, 1.5f}, std::array{0.0f, 0.5f, 1.0f}, true),
            "a clamped depth fails the check");
    for (float wrong : {0.999f, nan, CardCopyCheck::kNoColour})
        Require(!CardCopyCheck::Holds(std::array{1.0f}, std::array{wrong}, false), "a changed copy passes the check");
    prism::hydra::LateCopies late;
    Require(!late.Late() && !late.Late(), "a late copy or two end the copies on the card");
    late.InTime();
    Require(!late.Late() && !late.Late() && late.Late(), "the third late copy in a row does not end them");
}

// A picture of one colour whose first read takes until the test lets it end.
class SlowPicture final : public prism::device::CardPicture {
public:
    explicit SlowPicture(float value, bool held = false) : _free(!held)
    {
        _pixels->width = _pixels->height = 4;
        _pixels->colour.assign(64, value);
    }
    Memory const &SharedMemory() const override { return _memory; }
    prism::device::CardSamples const &Samples() const override { return _samples; }
    bool ExportHandles(prism::device::SharedHandle *, prism::device::SharedHandle *, std::string *) const override { return false; }
    bool TakeSignal() override { return false; }
    void Retire() override {}
    std::shared_ptr<const prism::device::CardPixels> Read(std::string *) override
    {
        reading.store(true);
        while (!_free.load()) std::this_thread::yield();
        return _pixels;
    }
    void Free() { _free.store(true); }
    std::atomic<bool> reading{false};

private:
    Memory _memory;
    prism::device::CardSamples _samples;
    std::shared_ptr<prism::device::CardPixels> _pixels = std::make_shared<prism::device::CardPixels>();
    std::atomic<bool> _free;
};

void ReadsFromTheCardLeaveTheBufferFree()
{
    auto const presentation = std::make_shared<CardPresentation>();
    auto const values = [](prism::device::CardPixels const &read, std::vector<float> *floats, std::vector<int> *) {
        *floats = read.colour;
    };
    PrismRenderBuffer buffer(SdfPath("/slow"), nullptr);
    buffer.Allocate(GfVec3i(16, 16, 1), HdFormatFloat32Vec4, false);
    auto publish = [&](std::shared_ptr<SlowPicture> const &picture, uint64_t revision) {
        auto frame = std::make_shared<PublishedFrame>();
        frame->cameraRevision = revision;
        PublishCards(picture, {{&buffer, PrismRenderBuffer::CardRole::Colour, values}}, presentation, frame);
    };
    auto const first = std::make_shared<SlowPicture>(1.0f, true);
    publish(first, 1);
    auto reader = std::async(std::launch::async, [&] {
        const float value = *static_cast<const float *>(buffer.Map());
        buffer.Unmap();
        return value;
    });
    while (!first->reading.load()) std::this_thread::yield();
    // A draw looks at the publication meanwhile, and the render thread publishes the next one.
    auto others = std::async(std::launch::async, [&] {
        const bool same = buffer.CaptureCard().picture == first;
        publish(std::make_shared<SlowPicture>(2.0f), 2);
        return same;
    });
    const bool free = others.wait_for(std::chrono::seconds(20)) == std::future_status::ready;
    first->Free();
    Require(others.get(), "a draw sees another picture while a host reads one");
    Require(free, "a read from the card keeps the draw and the render thread waiting");
    Require(reader.get() == 2.0f, "a host maps an older picture than the newest");
    // Pictures come faster than a host reads them: it always gets one with its own frame.
    std::atomic<bool> done{false};
    auto writer = std::async(std::launch::async, [&] {
        for (int i = 3; i < 2000; ++i) publish(std::make_shared<SlowPicture>(float(i)), uint64_t(i));
        done.store(true);
    });
    for (bool last = false; !last;) {
        last = done.load();
        const float value = *static_cast<const float *>(buffer.Map());
        auto const frame = buffer.Capture().frame;
        buffer.Unmap();
        Require(frame && float(frame->cameraRevision) == value, "pixels came with another picture's frame");
    }
    writer.get();
}

// A preview with the values of the last one keeps its pixels; any other
// publication in between, or other values, makes new ones.
void UnchangedPreviewsKeepTheirPixels()
{
    const unsigned width = 40, height = 24, previewWidth = 10, previewHeight = 6;
    std::vector<float> colour(size_t(previewWidth) * previewHeight * 4);
    for (size_t i = 0; i < colour.size(); ++i) colour[i] = float(i % 13) * 0.0625f;
    std::vector<float> depth(size_t(previewWidth) * previewHeight, 0.5f);
    struct Output {
        HdFormat format;
        std::vector<float> const &values;
        size_t components;
        bool smooth;
    };
    for (Output const output : {Output{HdFormatFloat32Vec4, colour, 4, true}, Output{HdFormatFloat32, depth, 1, false}}) {
        PrismRenderBuffer buffer(SdfPath("/unchanged"), nullptr);
        buffer.Allocate(GfVec3i(int(width), int(height), 1), output.format, false);
        auto frame = [] { return std::make_shared<const PublishedFrame>(); };
        auto const first = frame(), second = frame(), third = frame(), fourth = frame();
        buffer.PublishPreviewFloat(previewWidth, previewHeight, output.values, output.components, first,
                                   output.smooth);
        auto const before = buffer.Capture();
        buffer.PublishPreviewFloat(previewWidth, previewHeight, output.values, output.components, second,
                                   output.smooth);
        auto const after = buffer.Capture();
        Require(buffer.GetUnchangedPreviews() == 1 && after.pixels == before.pixels && after.frame == second,
                "an unchanged preview did not keep its pixels with the new frame");
        // A pass's publication in between: the same values are magnified again.
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x) {
                const float value[4] = {1, 1, 1, 1};
                buffer.WriteFloat(x, y, value, 4, false);
            }
        buffer.Publish(third);
        buffer.PublishPreviewFloat(previewWidth, previewHeight, output.values, output.components, fourth,
                                   output.smooth);
        auto const again = buffer.Capture();
        Require(buffer.GetUnchangedPreviews() == 1 && again.pixels != before.pixels && *again.pixels == *before.pixels,
                "a preview after a pass did not magnify its values again");
        // Other values: other pixels.
        std::vector<float> other = output.values;
        other[0] += 1.0f;
        buffer.PublishPreviewFloat(previewWidth, previewHeight, other, output.components, frame(), output.smooth);
        Require(buffer.GetUnchangedPreviews() == 1 && *buffer.Capture().pixels != *before.pixels,
                "a changed preview kept the last one's pixels");
    }
}

void Move(Fixture &fixture, double z) { fixture.camera.worldToView.SetTranslate(GfVec3d(0, 0, z)); }

struct Outputs {
    PrismRenderBuffer depth{SdfPath("/depth"), nullptr};
    PrismRenderBuffer instance{SdfPath("/instance"), nullptr};
    PrismRenderBuffer element{SdfPath("/element"), nullptr};
    PrismRenderBuffer normal{SdfPath("/normal"), nullptr};
    PrismRenderBuffer cameraDepth{SdfPath("/cameraDepth"), nullptr};
};

std::vector<std::vector<uint8_t>> ReadAll(std::vector<PrismRenderBuffer *> const &buffers)
{
    std::vector<std::vector<uint8_t>> result;
    for (auto *buffer : buffers) result.push_back(Bytes(*buffer));
    return result;
}

void PreviewsPublishWhatIsRead()
{
    // The outputs outlive the fixture's render thread.
    Outputs outputs;
    Fixture fixture;
    const unsigned size = Fixture::Size;
    auto bind = [&](PrismRenderBuffer &buffer, TfToken const &name, HdFormat format, VtValue clear) {
        buffer.Allocate(GfVec3i(int(size), int(size), 1), format, false);
        HdRenderPassAovBinding binding;
        binding.aovName = name;
        binding.renderBuffer = &buffer;
        binding.clearValue = std::move(clear);
        fixture.bindings.push_back(binding);
    };
    bind(outputs.depth, HdAovTokens->depth, HdFormatFloat32, VtValue(1.0f));
    bind(outputs.instance, HdAovTokens->instanceId, HdFormatInt32, VtValue(-1));
    bind(outputs.element, HdAovTokens->elementId, HdFormatInt32, VtValue(-1));
    bind(outputs.normal, HdAovTokens->normal, HdFormatFloat32Vec3, VtValue(GfVec3f(0.0f)));
    bind(outputs.cameraDepth, HdAovTokens->cameraDepth, HdFormatFloat32, VtValue(0.0f));
    std::vector<PrismRenderBuffer *> const all{&fixture.color, &outputs.depth, &fixture.prim, &outputs.instance,
                                               &outputs.element, &outputs.normal, &outputs.cameraDepth};
    std::vector<PrismRenderBuffer *> const ids{&fixture.prim, &outputs.instance, &outputs.element};

    auto settings = fixture.bridge->GetSettings();
    settings.device = prism::device::DevicePreference::Cpu;
    settings.samples = 4;
    settings.previewMode = RenderSettings::PreviewMode::Filtered;
    fixture.bridge->SetSettings(settings);
    fixture.scene->AddPrims({{SdfPath("/Plane"), HdPrimTypeTokens->mesh, Plane()},
                             {SdfPath("/Back"), HdPrimTypeTokens->mesh, Plane(0.9f)},
                             {SdfPath("/Dome"), HdPrimTypeTokens->domeLight, Dome()}});
    fixture.Render();

    // A camera move: the preview (16 pixels, the fixture's maximum, on a
    // 32-pixel view) magnifies every output but the ids.
    Move(fixture, -2.7);
    std::vector<uint64_t> expansions;
    for (auto *buffer : ids) expansions.push_back(buffer->GetDeferredExpansions());
    fixture.Preview();
    auto stats = fixture.bridge->GetStats();
    Require(Stat(stats, "previewMode") == 1, "the preview was not filtered");
    Require(Stat(stats, "previewWidth") == 16, "the preview is not smaller than the view");
    Require(Stat(stats, "previewBoundAovCount") == int64_t(all.size()), "the preview did not trace every output");
    const int64_t publishedBytes = int64_t(size) * size * sizeof(float) * (4 + 1 + 3 + 1);
    Require(Stat(stats, "previewPublishedBytes") == publishedBytes,
            ("the preview published " + std::to_string(Stat(stats, "previewPublishedBytes")) +
             " bytes at the view's size, not " + std::to_string(publishedBytes))
                .c_str());
    for (auto *buffer : all) {
        const bool id = std::find(ids.begin(), ids.end(), buffer) != ids.end();
        Require(buffer->HasDeferredPreview() == id, id ? "an id output was magnified unread"
                                                       : "an output other than the ids was deferred");
    }
    for (size_t i = 0; i < ids.size(); ++i)
        Require(ids[i]->GetDeferredExpansions() == expansions[i], "an unread deferred preview was magnified");
    // Read, every output holds the preview's frame and pixels.
    auto const frame = fixture.color.Capture().frame;
    Require(frame != nullptr, "the preview has no frame");
    for (auto *buffer : all) {
        auto const view = buffer->Capture();
        Require(view.frame == frame, "an output holds another frame than the preview's");
        Require(view.pixels && view.pixels->size() == size_t(size) * size * HdDataSizeOfFormat(buffer->GetFormat()),
                "an output's preview has the wrong size");
    }
    for (size_t i = 0; i < ids.size(); ++i)
        Require(ids[i]->GetDeferredExpansions() == expansions[i] + 1 && !ids[i]->HasDeferredPreview(),
                "a read did not magnify a deferred preview");
    {
        auto const view = fixture.prim.Capture();
        const auto *values = reinterpret_cast<const int32_t *>(view.pixels->data());
        int hits = 0;
        for (size_t i = 0; i < size_t(size) * size; ++i) hits += values[i] >= 0;
        Require(hits > 0, "the deferred prim ids show no prim");
    }

    // The host switches the output it displays during the interaction: each
    // preview of the move, the one it reads holds that preview.
    const std::vector<PrismRenderBuffer *> shown{&outputs.normal, &fixture.prim, &outputs.depth,
                                                 &outputs.cameraDepth, &outputs.element, &fixture.color};
    for (size_t step = 0; step < shown.size(); ++step) {
        Move(fixture, -2.65 + 0.05 * double(step));
        fixture.Preview();
        auto const view = shown[step]->Capture();
        Require(view.frame && view.frame == fixture.color.CapturePublished().frame,
                ("the displayed output " + std::to_string(step) + " does not hold the preview").c_str());
        Require(view.frame != frame, "the displayed output holds an earlier preview");
    }

    // The same view previewed again (an edit that changes nothing it shows):
    // the depth keeps its pixels with the new frame.
    {
        auto const before = outputs.depth.Capture();
        const uint64_t unchanged = outputs.depth.GetUnchangedPreviews();
        fixture.Preview();
        auto const after = outputs.depth.Capture();
        Require(outputs.depth.GetUnchangedPreviews() == unchanged + 1 && after.pixels == before.pixels &&
                    after.frame != before.frame,
                "a repeated preview magnified the unchanged depth again");
    }

    // After convergence every output is the render's without a preview.
    settings = fixture.bridge->GetSettings();
    settings.refinementDelayMs = 0;
    fixture.bridge->SetSettings(settings);
    Move(fixture, -2.7);
    fixture.Render();
    for (auto *buffer : ids) Require(!buffer->HasDeferredPreview(), "a converged output kept the preview");
    const auto withPreview = ReadAll(all);
    settings.previewEnabled = false;
    fixture.bridge->SetSettings(settings);
    Move(fixture, -3.0);
    fixture.Render();
    Move(fixture, -2.7);
    fixture.Render();
    const auto withoutPreview = ReadAll(all);
    for (size_t i = 0; i < all.size(); ++i)
        Require(!withPreview[i].empty() && withPreview[i] == withoutPreview[i],
                ("output " + std::to_string(i) + " differs after convergence from a render without a preview")
                    .c_str());
}

} // namespace

int RunPreviewPublicationTests()
{
    try {
        DeferredMatchesImmediate();
        CardPreviewsMatchImmediate();
        ReadsAreScored();
        StockTasksGetOnePicture();
        OutputsJoinAPreview();
        DrawsRunAgainstPublications();
        CopiesAreChecked();
        PreviewsChangeTheirWay();
        ReadsFromTheCardLeaveTheBufferFree();
        UnchangedPreviewsKeepTheirPixels();
        PreviewsPublishWhatIsRead();
    } catch (std::exception const &error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    std::cout << "preview publication tests passed\n";
    return 0;
}
