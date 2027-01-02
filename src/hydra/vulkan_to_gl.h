#pragma once

// Copies pictures of a render device (device/card_picture.h) into a viewport's textures on the
// graphics card: a Vulkan device's into OpenGL's on Windows and Linux (vulkan_to_gl.cpp), the Metal
// device's into HgiMetal's (metal_to_hgi.mm). Elsewhere Create gives null.

#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/texture.h>

#include <memory>
#include <string>
#include <vector>

namespace prism::device { class CardPicture; }

namespace prism::hydra {

// Used on the thread that draws the viewport (OpenGL: whose context is the viewport's).
class CardImporter {
public:
    // Null with the reason when nothing can be imported into textures of `hgi`. `notNow` (may be
    // null): whether that is because this thread has no graphics context, or `hgi` is another API's.
    static std::unique_ptr<CardImporter> Create(pxr::Hgi *hgi, std::string *reason, bool *notNow = nullptr);
    virtual ~CardImporter() = default;

    // The thread's graphics context is the one that the importer was made in.
    virtual bool InContext() const { return true; }

    enum class Result {
        Copied,
        Taken,       // another viewport took this picture
        OtherDevice, // with the reason: this viewport draws on another card, which is no fault
        Failed,      // with the reason: nothing further can be imported
        Wrong,       // with the reason: the driver does not copy pictures as they are
        Late,        // the card is busy: this picture goes through host memory, the next may not
    };
    // Copies the picture into textures of its size (Float32Vec4, and Float32 depth or none).
    // The picture is held until the card has copied it. The first copies from each memory are
    // checked (card_copy_check.h).
    virtual Result Copy(std::shared_ptr<prism::device::CardPicture> const &picture,
                        pxr::HgiTextureHandle const &colour, pxr::HgiTextureHandle const &depth,
                        std::string *reason) = 0;
    // Lets go of the pictures that the card has copied, and of memory that the device gave back.
    virtual void Release() = 0;
    // Lets go of all memory: the viewport shows no such pictures for now.
    virtual void Trim() = 0;
    // The textures' pixels (tests).
    virtual void ReadBack(pxr::HgiTextureHandle const &colour, pxr::HgiTextureHandle const &depth,
                          std::vector<float> *colourPixels, std::vector<float> *depthPixels) = 0;
};

} // namespace prism::hydra
