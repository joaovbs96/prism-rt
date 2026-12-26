#pragma once

// The progressive loop's low-resolution preview render.

#include "progressive_engine.h"

#include <atomic>
#include <cstdint>
#include <vector>

class SceneManager;

namespace prism::session {

struct PreviewResult {
    unsigned int width = 0;
    unsigned int height = 0;
    bool published = false;
    double publicationMilliseconds = 0.0;
    // Tracing time without scene preparation (GPU devices upload the scene
    // on their first render), with the host's per-preview buffers.
    double traceMilliseconds = 0.0;
    uint64_t publishedBytes = 0;
    uint64_t tracedPixels = 0;
    uint64_t boundAovCount = 0;
    bool denoised = false;
    double denoiseMilliseconds = 0.0;  // included in traceMilliseconds
};

// How one preview renders (the engine decides).
struct PreviewOptions {
    bool direct = false;   // device::PreviewRequest::directOnly
    bool approximate = false; // device::PreviewRequest::approximate
    bool denoise = false;  // denoise the colour with the albedo and normal guides
    bool card = true;      // an approximate one may stay on the device (device/card_picture.h)
};

// Buffers kept across previews: a full-resolution preview would otherwise
// allocate and fault in every output's image at every camera move.
struct PreviewScratch {
    std::vector<std::vector<float>> floats;
    std::vector<std::vector<int>> ints;
    std::vector<float> denoise;  // colour RGBA, albedo, normal (kDenoiseFloats per pixel)
    std::vector<float> denoised; // RGBA
    ApproximateFilterScratch filter;            // the approximate preview's (FilterApproximatePreview)
    std::vector<ApproximateGuidePixel> guides;  // its guides
};

PreviewResult RenderPreview(SceneManager &scene, ProgressiveView const &view, ProgressiveSettings const &settings,
                            int previewMaxDimension, std::vector<ProgressiveOutput> const &outputs,
                            ProgressiveTarget &target, Frame const &frame, std::atomic<uint64_t> &colorTracedPixels,
                            device::RenderDevice &renderDevice, PreviewOptions const &options = {},
                            PreviewScratch *scratch = nullptr);

} // namespace prism::session
