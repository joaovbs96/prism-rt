#pragma once

// Gives a host's own Hydra tasks (HdxAovInputTask, or a program that asks itself) the previews on the
// graphics card as textures: the answers to PrismRenderBuffer::GetResource.

#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/texture.h>

#include <memory>
#include <mutex>
#include <vector>

namespace prism::hydra {

class CardPresentation;
class DepthCopier;
class ScreenPass;
class StockOutput;

// What the colour buffers of one delegate share. It ends with the delegate, whose render index the host
// destroys before its Hgi, as Hydra's own tasks need it too.
class StockCards final : public std::enable_shared_from_this<StockCards> {
public:
    StockCards();
    ~StockCards();
    // The host's Hgi, from the render index's drivers; null without one. The first one stays.
    void SetHgi(pxr::Hgi *hgi);
    pxr::Hgi *GetHgi() const { return _hgi; }
    void SetPresentation(std::shared_ptr<CardPresentation> presentation) { _presentation = std::move(presentation); }
    std::shared_ptr<CardPresentation> const &GetPresentation() const { return _presentation; }

    std::shared_ptr<StockOutput> MakeOutput();

    // Textures of a render buffer that is gone. A task context may name them until the next answer,
    // when Sweep destroys them.
    void Leave(pxr::HgiTextureHandle &texture);
    void Sweep();
    // Null when a shader does not compile.
    ScreenPass *Colours();
    DepthCopier *Depths();

private:
    pxr::Hgi *_hgi = nullptr;
    std::shared_ptr<CardPresentation> _presentation;
    std::unique_ptr<ScreenPass> _colours;
    std::unique_ptr<DepthCopier> _depths;
    std::mutex _mutex; // a host may remove buffers on another thread than the one that draws
    std::vector<pxr::HgiTextureHandle> _left;
};

} // namespace prism::hydra
