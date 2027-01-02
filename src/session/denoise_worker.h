#pragma once

// The progressive loop's denoises: a job per denoise of the accumulation and
// the worker thread that runs them off the render thread.

#include "progressive_engine.h"

#include "core/frame_timeline.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace prism::session {

// Per pixel: the colour's RGBA sums, then the albedo's and the normal's.
constexpr size_t kDenoiseFloats = 10;

// One denoise of the accumulation (docs/denoising.md): its means, copied
// when it starts, and the denoised colour, top row first.
struct DenoiseJob {
    unsigned int width = 0, height = 0;
    uint64_t samples = 0;
    Frame frame;
    device::DenoiseSettings settings;
    // Denoises the alpha as well: it holds the shadows of shadow catchers.
    bool coverage = false;
    // Glass before a transparent background (background_tint.h): the means of what gets
    // through to it (three floats per pixel; else empty) and the light of its tint.
    std::vector<float> through;
    float backgroundLight = 0.0f;
    // Null: the build has no denoiser and the output is the raw colour.
    std::shared_ptr<device::Denoiser> denoiser;
    // RGBA colour, then albedo and normal (kDenoiseFloats per pixel).
    std::vector<float> input;
    std::vector<float> output; // RGBA
    std::string error;
    double milliseconds = 0.0;
    std::atomic<bool> done{false};
    // Set when its accumulation ends (a camera move, a stop): the denoise
    // stops early (DenoiseRequest::cancel), `cancelled` is set and the job
    // is never published.
    std::atomic<bool> cancel{false};
    bool cancelled = false;
    bool published = false; // render thread only
    // The denoised image's own picture on the frame timeline.
    frame_timeline::Labels timeline;
};

// Runs denoise jobs off the render thread, the latest submitted first: the
// render thread never waits for a denoise (it publishes finished jobs at
// pass boundaries). The thread starts with the first job and coordinates
// only; OIDN's CPU device runs on the process's oneTBB.
class DenoiseWorker {
public:
    ~DenoiseWorker();
    void Submit(std::shared_ptr<DenoiseJob> job);

private:
    void Run();
    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::shared_ptr<DenoiseJob> m_pending;
    bool m_stop = false;
    std::thread m_thread;
};

} // namespace prism::session
