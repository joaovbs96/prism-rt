#include "stock_cards.h"

#include "card_presentation.h"
#include "card_textures.h"
#include "core/frame_timeline.h"
#include "device/card_picture.h"
#include "screen_pass.h"
#include "stock_output.h"

#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/diagnostic.h>

#include <array>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace prism::hydra {

namespace {

class StockCardOutput final : public StockOutput {
public:
    explicit StockCardOutput(std::shared_ptr<StockCards> cards) : _cards(std::move(cards)) {}
    ~StockCardOutput() override
    {
        // It frees the importer's side of the pictures: never the render thread's to do.
        TF_DEV_AXIOM(!_cards->GetPresentation() || !_cards->GetPresentation()->OnRenderThread());
        _textures.Drop();
        for (HgiTextureHandle *texture : All()) _cards->Leave(*texture);
    }

    void Release() override
    {
        if (CardImporter *importer = _textures.Importer()) importer->Release();
    }
    bool Enabled() const override { return _cards->GetPresentation()->Enabled(); }

    VtValue Colour(PrismRenderBuffer const &buffer) override
    {
        auto const &presentation = _cards->GetPresentation();
        _cards->Sweep();
        if (!presentation->Usable()) {
            _textures.Drop();
            Free();
            return Empty(presentation->Enabled() ? "the previews on the card have failed"
                                                 : "the setting is off", true);
        }
        Hgi *const hgi = _cards->GetHgi();
        if (!hgi) return Empty("the host gave the render index no Hgi", true);
        const PrismRenderBuffer::CardView view = buffer.CaptureCard();
        if (_seen < 2) {
            // A program that asks once, to write a picture, is no viewport.
            if (view.frame && view.frame.get() != std::exchange(_frame, view.frame.get())) ++_seen;
            if (_seen < 2) return Empty("the host has just begun to draw", true);
        }
        std::string reason;
        bool notNow = false;
        if (!_textures.PrepareStock(hgi, presentation, &reason, &notNow)) return Empty(reason, true);
        presentation->SetStock(true);
        if (!view.picture) return Empty("no preview on the card", false);
        const prism::frame_timeline::LabelScope labels(view.labels);
        auto const &shared = view.picture->SharedMemory();
        if (shared.width != buffer.GetWidth() || shared.height != buffer.GetHeight())
            return Empty("a preview of another size", false);
        ScreenPass *const pass = _cards->Colours();
        if (!pass || !_cards->Depths()) {
            presentation->Fail("the shaders that draw the previews do not compile");
            return Empty("the previews on the card have failed", true);
        }
        if (_textures.Show(view.picture, _colour, &_depth) == CardTextures::Shown::No)
            return Empty(presentation->Usable() ? "the card is busy" : "the previews on the card have failed", false);
        // The host's tasks draw into what they are given, and may see the same picture again.
        EnsureViewportTexture(hgi, _workingColour, shared.width, shared.height, HgiFormatFloat32Vec4,
                              HgiTextureUsageBitsColorTarget);
        const GfVec4f none(0.0f);
        pass->Draw(_colour, _workingColour, none.data(), false);
        presentation->stockDraws.fetch_add(1, std::memory_order_relaxed);
        presentation->StockAnswered();
        _idle = 0;
        if (shown.Show(view.publication)) buffer.NoteImageChange();
        if (ComparesTextures()) Compare("colour", _workingColour, buffer.ReadCard(view), false);
        prism::frame_timeline::Mark(prism::frame_timeline::Event::Served, 4, view.labels);
        return VtValue(_workingColour);
    }

    VtValue Depth(PrismRenderBuffer const &buffer) override
    {
        if (!shown.TakeDepth()) return {};
        auto const &size = _depth->GetDescriptor().dimensions;
        EnsureViewportTexture(_cards->GetHgi(), _workingDepth, unsigned(size[0]), unsigned(size[1]),
                              HgiFormatFloat32, HgiTextureUsageBitsDepthTarget);
        const GfVec4f one(1.0f);
        _cards->Depths()->Draw(_depth, _workingDepth, one.data(), false);
        _cards->GetPresentation()->stockDraws.fetch_add(1, std::memory_order_relaxed);
        if (ComparesTextures())
            if (auto const publication = shown.Get())
                Compare("depth", _workingDepth, buffer.ReadGeometry(*publication), true);
        return VtValue(_workingDepth);
    }

private:
    // Draws without a preview from the card before its textures go: a move often goes on.
    static constexpr int kIdleDraws = 8;

    std::array<HgiTextureHandle *, 4> All() { return {&_colour, &_depth, &_workingColour, &_workingDepth}; }

    VtValue Empty(std::string const &reason, bool notNow)
    {
        shown.Show(nullptr);
        _cards->GetPresentation()->StockEmpty(reason, notNow);
        if (_idle < kIdleDraws && ++_idle == kIdleDraws) {
            if (CardImporter *importer = _textures.Importer()) importer->Trim();
            Free();
        }
        return {};
    }
    // The task context has just let go of the handles.
    void Free()
    {
        for (HgiTextureHandle *texture : All())
            if (*texture) _cards->GetHgi()->DestroyTexture(texture);
        _textures.Forget();
    }
    // PRISM_TEST_PRESENTATION: the texture that the host gets against what Map would have given.
    void Compare(char const *what, HgiTextureHandle const &texture, std::vector<uint8_t> const &mapped, bool depth)
    {
        std::vector<float> colours, depths;
        _textures.Importer()->ReadBack(depth ? _workingColour : texture, depth ? texture : HgiTextureHandle(),
                                       &colours, &depths);
        const TextureDifference difference = CompareTexture(depth ? depths : colours, mapped, depth);
        auto const &size = texture->GetDescriptor().dimensions;
        std::fprintf(stderr, "stock preview %dx%d: largest difference %g (%zu above) %s\n", size[0], size[1],
                     difference.largest, difference.above, what);
    }

    std::shared_ptr<StockCards> _cards;
    CardTextures _textures;
    HgiTextureHandle _colour, _depth;               // the picture
    HgiTextureHandle _workingColour, _workingDepth; // what the host's tasks draw into
    void const *_frame = nullptr;                   // the last one seen, until there were two
    int _seen = 0;
    int _idle = 0;
};

} // namespace

StockCards::StockCards() = default;

StockCards::~StockCards() { Sweep(); }

std::shared_ptr<StockOutput> StockCards::MakeOutput()
{
    return std::make_shared<StockCardOutput>(shared_from_this());
}

void StockCards::Leave(HgiTextureHandle &texture)
{
    if (!texture) return;
    std::lock_guard lock(_mutex);
    _left.push_back(std::exchange(texture, {}));
}

void StockCards::Sweep()
{
    std::vector<HgiTextureHandle> left;
    {
        std::lock_guard lock(_mutex);
        left.swap(_left);
    }
    for (HgiTextureHandle &texture : left) _hgi->DestroyTexture(&texture);
}

ScreenPass *StockCards::Colours()
{
    if (!_colours) _colours = MakeCompositor(_hgi);
    return _colours->IsValid() ? _colours.get() : nullptr;
}

ScreenPass *StockCards::Depths()
{
    if (!_depths) _depths = MakeDepthCopier(_hgi);
    return _depths->IsValid() ? _depths.get() : nullptr;
}

} // namespace prism::hydra
