// Runs the progressive loop's denoise jobs (docs/denoising.md) on a worker
// thread, the latest submitted first.

#include "denoise_worker.h"

#include "background_tint.h"
#include "progressive_engine.h"

#include "camera/camera_ray_diagnostics.h"
#include "core/exit_guard.h"
#include "core/load_profile.h"
#include "core/progress.h"
#include "core/render_profile.h"
#include "renderer/renderer_context.h"
#include "scene/scene_manager.h"

#include <tbb/blocked_range2d.h>
#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string_view>
#include <thread>
#include <tuple>

namespace prism::session {

namespace {

void ExecuteDenoise(DenoiseJob &job)
{
    const size_t pixels = static_cast<size_t>(job.width) * job.height;
    device::DenoiseRequest request;
    request.width = job.width;
    request.height = job.height;
    auto tint = [&](device::Denoiser *denoiser) {
        if (!job.through.empty())
            TintDenoised(denoiser, request, job.input.data(), kDenoiseFloats, job.through.data(), job.backgroundLight,
                         job.output.data(), 4, job.output.data() + 3, 4);
    };
    auto rawColor = [&] {
        job.output.resize(pixels * 4);
        for (size_t p = 0; p < pixels; ++p)
            std::copy_n(job.input.data() + p * kDenoiseFloats, 4, job.output.data() + 4 * p);
    };
    rawColor();
    if (!job.denoiser) return tint(nullptr);
    if (job.cancel.load(std::memory_order_relaxed)) {
        job.cancelled = true;
        return;
    }
    const auto start = std::chrono::steady_clock::now();
    request.color = {job.input.data(), unsigned(kDenoiseFloats)};
    request.albedo = {job.input.data() + 4, unsigned(kDenoiseFloats)};
    request.normal = {job.input.data() + 7, unsigned(kDenoiseFloats)};
    // In the RGB of the RGBA output; alpha stays the coverage, which then
    // bounds the RGB (LimitDenoisedToCoverage) and, where shadow catchers put
    // shadows in it, is denoised by itself. Glass before a transparent
    // background gives both (TintDenoised).
    request.output = job.output.data();
    request.outputStride = 4;
    request.settings = job.settings;
    request.cancel = &job.cancel;
    try {
        job.denoiser->Denoise(request);
        if (job.through.empty()) {
            device::LimitDenoisedToCoverage(job.input.data(), kDenoiseFloats, job.output.data(), 4, pixels);
            if (job.coverage) device::DenoiseCoverage(*job.denoiser, request, job.output.data() + 3, 4);
        }
        tint(job.denoiser.get());
    } catch (device::DenoiseCancelled const &) {
        job.cancelled = true;
    } catch (std::exception const &error) {
        job.error = error.what();
        rawColor();
        tint(nullptr);
    }
    job.milliseconds = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
}

} // namespace

DenoiseWorker::~DenoiseWorker()
{
    {
        std::lock_guard lock(m_mutex);
        m_stop = true;
    }
    m_wake.notify_all();
    if (m_thread.joinable()) m_thread.join();
}

void DenoiseWorker::Submit(std::shared_ptr<DenoiseJob> job)
{
    std::lock_guard lock(m_mutex);
    if (!m_thread.joinable()) m_thread = std::thread([this] { Run(); });
    // A job not started yet is replaced (its accumulation moved on).
    if (m_pending) m_pending->done.store(true, std::memory_order_release);
    m_pending = std::move(job);
    m_wake.notify_all();
}

void DenoiseWorker::Run()
{
    for (;;) {
        std::shared_ptr<DenoiseJob> job;
        {
            std::unique_lock lock(m_mutex);
            m_wake.wait(lock, [&] { return m_stop || m_pending; });
            if (m_stop) return;
            job = std::move(m_pending);
        }
        {
            const exit_guard::Work work(exit_guard::Hosted());
            if (exit_guard::Hosted() && exit_guard::Exiting()) job->cancel.store(true, std::memory_order_relaxed);
            profiling::Attach profile;
            profiling::Scope timer(profiling::Denoise);
            const frame_timeline::LabelScope labels(job->timeline);
            const frame_timeline::Scope span(frame_timeline::Event::Denoise, job->samples);
            ExecuteDenoise(*job);
        }
        job->done.store(true, std::memory_order_release);
    }
}

} // namespace prism::session
