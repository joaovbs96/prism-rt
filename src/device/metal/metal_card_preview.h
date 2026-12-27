#pragma once

// Approximate previews that stay on the Metal device (device/card_picture.h): filtered and finished
// there (shaders/gpu/metal/preview_present.hlsl), into a buffer that a host's Metal viewport on the
// same device copies into its textures. Objective-C++.

#include "device/card_picture.h"
#include "metal_preview_filter.h"

#include <chrono>
#include <memory>
#include <string>

namespace prism::device::metal {

// What the device traced for one preview, top row first.
struct CardPreviewInput {
    id<MTLBuffer> colour = nil, hits = nil;
    unsigned previewWidth = 0, previewHeight = 0; // of the traced picture
    unsigned width = 0, height = 0;               // of the view
};

class MetalCardPreview {
public:
    // `device`: the filter's, with the pipeline of CardPreviewSource.
    explicit MetalCardPreview(PreviewFilterDevice device);
    ~MetalCardPreview();

    // Takes memory for the next picture, and the filter's. False with the reason: none is free or fits.
    bool Reserve(unsigned previewWidth, unsigned previewHeight, unsigned width, unsigned height, int filterPasses,
                 MetalPreviewFilter& filter, std::string* error);
    // Filters and finishes the preview in the reserved memory and waits for it; the picture, or null
    // with the reason. A picture may outlive the device.
    std::shared_ptr<CardPicture> Finish(CardPreviewInput const& input, CardPreview const& how,
                                        MetalPreviewFilter& filter, std::string* error);
    // Lets go of the memory that no picture uses.
    void Free();
    // The same, unless a preview was made within `unused`. False: some memory is left, for a picture
    // in use or as too recent.
    bool Trim(std::chrono::milliseconds unused);
    // The GPU time of the last picture, milliseconds.
    double LastGpuMilliseconds() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// The shader's source.
bool CardPreviewSource(std::string* source, std::string* error);

} // namespace prism::device::metal
