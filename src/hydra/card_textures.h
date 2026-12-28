#pragma once

// Previews from the graphics card in the textures of a viewport (prism:hydra:gpuPresentation): used by
// PrismRT's presentation task and, for a host's own Hydra tasks, by the colour buffers.

#include "vulkan_to_gl.h"

#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/texture.h>

#include <functional>
#include <memory>
#include <string>

namespace prism::hydra {

class CardPresentation;
class ScreenPass;

// Draws a colour over the background that its constant (vec4) gives; alpha 0 leaves every value as it is.
std::unique_ptr<ScreenPass> MakeCompositor(pxr::Hgi *hgi);
// Copies a depth texture into another one of its size, for later tasks to draw into: a draw, or on
// HgiMetal a copy that keeps every bit.
class DepthCopier final {
public:
    explicit DepthCopier(pxr::Hgi *hgi);
    ~DepthCopier();
    // False when the shader does not compile.
    bool IsValid() const;
    bool Copy(pxr::HgiTextureHandle const &from, pxr::HgiTextureHandle const &to);

private:
    pxr::Hgi *_hgi;
    std::unique_ptr<ScreenPass> _pass; // null on HgiMetal
};

pxr::HgiTextureHandle MakeViewportTexture(pxr::Hgi *hgi, unsigned width, unsigned height, pxr::HgiFormat format,
                                          pxr::HgiTextureUsageBits usage, void const *pixels = nullptr,
                                          size_t bytes = 0);
// Makes `texture` again when it has another size or format.
void EnsureViewportTexture(pxr::Hgi *hgi, pxr::HgiTextureHandle &texture, unsigned width, unsigned height,
                           pxr::HgiFormat format, pxr::HgiTextureUsageBits usage);

// Copies pictures into one viewport's textures and knows which one they hold. On the thread that draws.
class CardTextures final {
public:
    CardTextures() = default;
    ~CardTextures() { Drop(); }
    CardTextures(CardTextures const &) = delete;
    CardTextures &operator=(CardTextures const &) = delete;

    // Makes the importer. A failure ends the previews on the card (CardPresentation::Fail).
    bool Prepare(pxr::Hgi *hgi, std::shared_ptr<CardPresentation> const &presentation);
    // The same for a host's own tasks. Without a context, in another one or with another graphics API,
    // the viewport takes no previews for now: false with `notNow`, and nothing has failed.
    bool PrepareStock(pxr::Hgi *hgi, std::shared_ptr<CardPresentation> const &presentation, std::string *reason,
                      bool *notNow);

    enum class Shown {
        New,  // the textures hold the picture since now
        Same, // since an earlier call
        No,   // the picture goes through host memory
    };
    // `depth` null: without one. `beforeCopy` runs when the textures are about to be made or written.
    Shown Show(std::shared_ptr<prism::device::CardPicture> const &picture, pxr::HgiTextureHandle &colour,
               pxr::HgiTextureHandle *depth, std::function<void()> const &beforeCopy = {});
    // The textures hold something else.
    void Forget() { _picture.reset(); }

    CardImporter *Importer() const { return _importer.get(); }
    void Drop();

private:
    void Count(bool counted);

    pxr::Hgi *_hgi = nullptr;
    std::shared_ptr<CardPresentation> _presentation;
    std::unique_ptr<CardImporter> _importer;
    bool _counted = false; // among the viewports that take previews
    std::weak_ptr<prism::device::CardPicture> _picture;
    std::weak_ptr<prism::device::CardPicture> _late; // whose copy the card had not ended in time
};

// Test hook PRISM_TEST_PRESENTATION=1: the largest difference between a texture's values and the pixels
// that Map gives, relative above 1, and the number above 1e-3. `depth`: OpenGL clamps it. -1 without pixels.
struct TextureDifference {
    float largest = 0.0f;
    size_t above = 0;
};
bool ComparesTextures();
TextureDifference CompareTexture(std::vector<float> const &texture, std::vector<uint8_t> const &mapped, bool depth);

} // namespace prism::hydra
