#pragma once

// The progressive loop's low-resolution preview render.

#include "progressive_engine.h"

#include "device/device.h"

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
    // An approximate preview's filter (or denoise), included in
    // traceMilliseconds (their cost follows the traced size).
    double filterMilliseconds = 0.0;
    const char *filterPath = ""; // PRISM_TMP: "atrous", "oidn1", "oidn2" (PRISM_TMP_PREVIEW_LOG)
    // An approximate preview below the view's size: its colour is upsampled
    // to the view (UpsamplePreview); the guides' trace and the upsample,
    // included in publicationMilliseconds (their cost follows the view).
    bool upsampled = false;
    double upsampleMilliseconds = 0.0;
};

// How one preview renders (the engine decides).
struct PreviewOptions {
    bool direct = false;   // device::PreviewRequest::directOnly
    bool approximate = false; // device::PreviewRequest::approximate
    bool denoise = false;  // denoise the colour with the albedo and normal guides
    // An approximate preview traced below the view's size is upsampled to it,
    // guided by the view's primary hits (UpsamplePreview). The guides are
    // traced on the host's scene, so a GPU device leaves this off: there the
    // host pass costs more than the smaller trace saves, and the preview is
    // magnified as published.
    bool guidedUpsample = true;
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
    std::vector<device::PrimaryGuide> viewGuides; // the view's primary hits (UpsamplePreview)
    std::vector<float> upsampled;                 // the upsampled colour, RGBA
};

PreviewResult RenderPreview(SceneManager &scene, ProgressiveView const &view, ProgressiveSettings const &settings,
                            int previewMaxDimension, std::vector<ProgressiveOutput> const &outputs,
                            ProgressiveTarget &target, Frame const &frame, std::atomic<uint64_t> &colorTracedPixels,
                            device::RenderDevice &renderDevice, PreviewOptions const &options = {},
                            PreviewScratch *scratch = nullptr);

} // namespace prism::session
