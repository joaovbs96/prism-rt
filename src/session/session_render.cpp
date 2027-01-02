// Session::render: the batch render the CLI drives, its AOVs, material AOVs
// and UV layouts, on the session's device.

#include "session_impl.h"
#include "background_tint.h"
#include "device/cpu/worker_priority.h"
#include "device/denoiser.h"
#include "device/pixel_center_hit.h"

#include <tbb/global_control.h>
#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>

namespace prism {

using namespace session_detail;

RenderResult Session::Impl::render(ProgressCallback const& progressCallback)
{
    using Clock = std::chrono::steady_clock;
    checkNotHosted();
    // Before the render mutex, which a progressive run holds: the thread
    // starts no run while a batch render runs.
    {
        std::lock_guard guard(control);
        if (state == SessionState::Running || state == SessionState::Paused)
            Throw(ErrorCode::InvalidArgument, "a progressive render is active (cancel() and wait() first)");
        ++batchRenders;
    }
    struct BatchEnd {
        Impl& impl;
        ~BatchEnd()
        {
            std::lock_guard guard(impl.control);
            --impl.batchRenders;
        }
    } batchEnd{*this};
    std::lock_guard lock(renderMutex);
    cancelRequested.store(false);
    const SessionOptions options = this->options();
    // The scene's sessions render one at a time (their render settings live
    // on the scene's committed revision); a cancel() while waiting holds.
    detail::RenderLock sceneLock(scene);
    const auto start = Clock::now();
    auto seconds = [&] { return std::chrono::duration<double>(Clock::now() - start).count(); };

    // Validation before any work.
    RenderSettings const& settings = options.settings;
    const ViewSetup setup = Setup(options, scene);
    auto wants = [&](Aov aov) { return std::find(options.aovs.begin(), options.aovs.end(), aov) != options.aovs.end(); };
    const bool lightAovs = setup.lightAovs, traced = setup.traced, denoise = setup.denoise;
    const Window window = setup.window;

    // Diagnostics and progress of deep code go to this renderer.
    progress::Bind progressBinding(&context->progress());
    logging::Bind logBinding(&context->logger());
    SceneManager& manager = sceneForDevice(options);

    CameraRayParameters rays = setup.rays;
    const unsigned width = window.width, height = window.height;
    if (!options.uvLayout) {
        motion::ResolveRender(rays, manager, device->Info(), true, scene.options().timeCodesPerSecond,
                              &detail::SceneAccess::renderMutex(scene));
        DumpCameraRayDiagnostics(rays, width, height, settings.seed, "session");
    }

    // The CPU device's work runs in an arena of its own when it is to leave threads free or to run
    // at another priority, else in the calling thread's, with every thread.
    std::optional<tbb::task_arena> arena;
    std::unique_ptr<tbb::task_scheduler_observer> priorityObserver;  // ends before its arena
    const bool cpu = device->Info().kind == DeviceKind::Cpu;
    if (cpu && (reservedThreads > 0 || workerPriority != CpuWorkerPriority::Normal)) {
        arena.emplace(std::max(1, tbb::this_task_arena::max_concurrency() - reservedThreads));
        priorityObserver = device::ObserveWorkerPriority(*arena, workerPriority);
    }
    auto onRenderThreads = [&](auto&& work) {
        if (arena) arena->execute(work);
        else work();
    };
    onRenderThreads([&] {
        renderThreads.concurrency = std::min(tbb::this_task_arena::max_concurrency(),
            int(tbb::global_control::active_value(tbb::global_control::max_allowed_parallelism)));
    });
    renderThreads.priority = cpu ? workerPriority : CpuWorkerPriority::Normal;

    RenderResult result;
    result.width = options.width;
    result.height = options.height;
    result.dataWindow = window;
    result.traced = traced;
    result.meanSamples = settings.samples;
    result.fractionAtMaxSamples = 1.0;
    const float scale = setup.exposureScale;

    // Progress: a monitor thread polls the device's progress about ten times
    // a second and calls the callback (it may cancel); never the render path.
    device::ImageProgress imageProgress;
    std::mutex monitorMutex;
    std::condition_variable wake;
    bool stop = false;
    std::string phase = "device";
    std::exception_ptr callbackError;
    auto snapshot = [&] {
        ProgressInfo info;
        const bool preparing = phase == "rendering" && !imageProgress.started.load(std::memory_order_relaxed);
        info.phase = preparing ? "device" : phase;
        if (preparing) info.detail = context->progress().Read().detail;
        info.samples = imageProgress.samples.load(std::memory_order_relaxed);
        info.targetSamples = imageProgress.target.load(std::memory_order_relaxed);
        info.activeFraction = imageProgress.activeFraction.load(std::memory_order_relaxed);
        info.fraction = phase == "rendering" ? imageProgress.Fraction() : phase == "done" ? 1.0 : 0.0;
        if (phase == "rendering" && settings.timeLimitSeconds > 0.0)
            info.fraction = std::max(info.fraction, std::min(1.0, seconds() / settings.timeLimitSeconds));
        info.elapsedSeconds = seconds();
        return info;
    };
    auto call = [&](ProgressInfo const& info) {
        try {
            if (!progressCallback(info)) cancelRequested.store(true);
        } catch (...) {
            callbackError = std::current_exception();
            cancelRequested.store(true);
        }
    };
    std::thread monitor;
    if (progressCallback) {
        monitor = std::thread([&] {
            std::unique_lock guard(monitorMutex);
            while (!stop) {
                const ProgressInfo info = snapshot();
                guard.unlock();
                call(info);
                guard.lock();
                wake.wait_for(guard, std::chrono::milliseconds(100), [&] { return stop; });
            }
        });
    }
    auto setPhase = [&](std::string name) {
        std::lock_guard guard(monitorMutex);
        phase = std::move(name);
    };
    struct MonitorStop {
        std::thread& thread;
        std::mutex& mutex;
        std::condition_variable& wake;
        bool& stop;
        void operator()()
        {
            if (!thread.joinable()) return;
            {
                std::lock_guard guard(mutex);
                stop = true;
            }
            wake.notify_all();
            thread.join();
        }
        ~MonitorStop() { (*this)(); }
    } stopMonitor{monitor, monitorMutex, wake, stop};
    auto throwIfCancelled = [&] {
        if (!cancelRequested.load()) return;
        stopMonitor();
        if (callbackError) std::rethrow_exception(callbackError);
        Throw(ErrorCode::Cancelled, "the render was cancelled");
    };

    if (traced) {
        setPhase("rendering");
        device::ImageRequest request;
        request.camera = rays;
        request.width = width;
        request.height = height;
        request.samples = settings.samples;
        request.seed = settings.seed;
        request.sampleClamp = settings.sampleClamp;
        request.directClamp = settings.directClamp;
        request.indirectClamp = settings.indirectClamp;
        request.pixelCenters = settings.pixelSampling == PixelSampling::Center;
        request.pixelFilter = settings.pixelFilter;
        // The colour's alpha: escaped camera rays of a scene with no
        // environment, or whose domes the camera does not see, are
        // transparent, as the Hydra delegate's.
        request.transparentEscapes = manager.noEnvironment || !settings.domeCameraVisibility;
        std::vector<float> coverage;
        request.coverage = &coverage;
        // Glass before a transparent background: its alpha and tint (background_tint.h).
        const bool glass = manager.transparentBackground();
        std::vector<Color3> through;
        float backgroundLight = 0.0f;
        if (glass) {
            request.through = &through;
            request.backgroundLight = &backgroundLight;
        }
        request.adaptive.threshold = settings.adaptiveThreshold;
        request.adaptive.minSamples = settings.adaptiveMinSamples;
        request.contributions = settings.debugContributions;
        request.nee = settings.nee;
        request.meanSamples = &result.meanSamples;
        request.fractionAtMaxSamples = &result.fractionAtMaxSamples;
        request.progress = &imageProgress;
        request.cancel = &cancelRequested;
        if (settings.timeLimitSeconds > 0) {
            request.timeLimitSeconds = settings.timeLimitSeconds;
            request.timeLimitReached = &result.timeLimitReached;
        }
        std::vector<device::LightAovPixel> lightPixels;
        if (lightAovs) request.lightAovs = &lightPixels;
        std::vector<float> denoised;
        if (denoise) {
            request.denoise = options.denoise.value_or(DenoiseSettings{});
            request.denoised = &denoised;
            request.denoiseMilliseconds = &result.denoiseMilliseconds;
            request.denoiser = &result.denoiser;
        }
        std::vector<float> color;
        onRenderThreads([&] { color = device->RenderImage(manager, request); });
        session::WarnVolumeLimits(manager);
        throwIfCancelled();
        // Applied after the sample clamp; adaptive sampling measures its
        // error relative to the image's brightness, so scaling afterwards is
        // the same.
        if (scale != 1.0f)
            for (float& value : color) value *= scale;
        backgroundLight *= scale;
        // RGBA: the colour (premultiplied by its coverage) and the coverage.
        auto adopt = [&](std::vector<float> const& rgb, std::vector<float> const& alpha) {
            Image image(width, height, 4);
            float* dst = image.floats();
            const size_t pixels = size_t(width) * height;
            for (size_t p = 0; p < pixels; ++p) {
                for (int c = 0; c < 3; ++c) dst[4 * p + c] = rgb[3 * p + c];
                dst[4 * p + 3] = p < alpha.size() ? alpha[p] : 1.0f;
            }
            return image;
        };
        if (denoise) {
            // HDR denoising is scale invariant (OIDN scales its input to its
            // training range), so the exposure applies after.
            if (scale != 1.0f)
                for (float& value : denoised) value *= scale;
            // The denoised RGB takes the colour's coverage as its alpha.
            const size_t pixels = size_t(width) * height;
            const bool bounded = coverage.size() == pixels && color.size() == 3 * pixels && denoised.size() == 3 * pixels;
            if (bounded && !glass)
                device::LimitDenoisedToCoverage(color.data(), 3, coverage.data(), 1, denoised.data(), 3, pixels);
            // The shadows and the glass in the alpha are as noisy as the colour's.
            std::vector<float> alpha = coverage;
            if (manager.noisyCoverage() && request.transparentEscapes && bounded) {
                device::DenoiseRequest shadows;
                shadows.width = width;
                shadows.height = height;
                shadows.settings = request.denoise;
                shadows.cancel = &cancelRequested;
                const auto denoiser = device->CreateDenoiser(nullptr);
                try {
                    if (glass)
                        session::TintDenoised(denoiser.get(), shadows, color.data(), 3, &through.front()[0],
                                              backgroundLight, denoised.data(), 3, alpha.data(), 1);
                    else if (denoiser)
                        device::DenoiseCoverage(*denoiser, shadows, alpha.data(), 1);
                } catch (device::DenoiseCancelled const&) {
                }
                throwIfCancelled();
            }
            if (wants(Aov::Denoised)) result.aovs[Aov::Denoised] = adopt(denoised, alpha);
            if (options.denoisedColor) {
                color = std::move(denoised);
                coverage = std::move(alpha);
            }
        }
        if (glass)
            for (size_t p = 0; p < through.size(); ++p) {
                const session::BackgroundTint tint = session::TintOf(through[p], backgroundLight);
                // The light AOVs add up to the noisy colour.
                if (lightAovs && scale != 0.0f) lightPixels[p].specular += tint.color / scale;
                if (denoise && options.denoisedColor) continue;
                coverage[p] = std::clamp(tint.alpha, 0.0f, 1.0f);
                for (int c = 0; c < 3; ++c) color[3 * p + c] += tint.color[c];
            }
        if (wants(Aov::Color)) result.aovs[Aov::Color] = adopt(color, coverage);
        if (lightAovs) {
            // Radiance AOVs take the colour's exposure; the albedo does not.
            for (Aov aov : {Aov::Albedo, Aov::Diffuse, Aov::Specular, Aov::Emission}) {
                if (!wants(aov)) continue;
                Image plane(width, height, 3);
                float* values = plane.floats();
                const float planeScale = aov == Aov::Albedo ? 1.0f : scale;
                for (size_t p = 0; p < lightPixels.size(); ++p) {
                    auto const& a = lightPixels[p];
                    const Color3& value = aov == Aov::Albedo ? a.albedo
                        : aov == Aov::Diffuse ? a.diffuse
                        : aov == Aov::Specular ? a.specular : a.emission;
                    for (int c = 0; c < 3; ++c) values[3 * p + c] = value[c] * planeScale;
                }
                result.aovs[aov] = std::move(plane);
            }
        }
    }

    std::vector<Aov> geometric;
    for (Aov aov : options.aovs)
        if (output::FindAov(KindOf(aov))->geometric && std::find(geometric.begin(), geometric.end(), aov) == geometric.end())
            geometric.push_back(aov);
    MaterialAovPlanes materialPlanes(options.materialAovs, scene, width, height);
    if (!geometric.empty() || !materialPlanes.empty()) {
        setPhase("aovs");
        // Pixel-centre primary hits, as the Hydra delegate resolves its
        // geometric AOVs.
        // (A UV layout has no view: its AOVs need none.)
        const Matrix4d worldToView = options.uvLayout ? Matrix4d() : rays.cameraToWorld.inverse();
        const Matrix4d projection = options.uvLayout ? Matrix4d() : rays.inverseProjection.inverse();
        struct Plane {
            output::AovKind kind;
            bool integer;
            int components;
            Image image;
        };
        std::vector<Plane> planes;
        for (Aov aov : geometric) {
            const output::AovKind kind = KindOf(aov);
            const int components = output::AovComponents(kind);
            const bool integer = output::IntegerAov(kind);
            planes.push_back({kind, integer, components,
                              Image(width, height, unsigned(components), integer ? DataType::Int32 : DataType::Float32)});
        }
        const bool culling = manager.cullsBackFaces();
        // Prim, element and instance ids (-1 on a miss): the instances'
        // primId and instanceId; the face of the mesh (triangle lists: the
        // triangle; spheres: none).
        auto resolveId = [&](output::AovKind kind, RayHit const& hit) -> int32_t {
            if (hit.geomid == int(RTC_INVALID_GEOMETRY_ID)) return -1;
            auto const ids = detail::SceneAccess::placement(scene, unsigned(hit.geomid));
            if (!ids) return -1;
            if (kind == output::AovKind::PrimId) return ids->primId;
            if (kind == output::AovKind::InstanceId) return ids->instanceId;
            return ids->element(hit.primid);
        };
        if (options.uvLayout) {
            // The texel centres' surface points (src/bake/surface_points.h):
            // the loop below does not know which source made them.
            UvLayout const& layout = *options.uvLayout;
            std::unique_ptr<bake::SurfacePointSource> source;
            if (layout.instance) {
                const detail::CommittedRevision revision = detail::SceneAccess::committedRevision(scene);
                const int placement = revision.placementOf(layout.instance);
                bake::PlacementIds ids;
                if (auto const info = revision.placement(unsigned(placement)))
                    ids = {info->primId, info->instanceId,
                           info->coarseFaces ? *info->coarseFaces : mesh::SharedFaceTable(), info->triangleList};
                Check(placement >= 0, "the UV layout's instance is not placed in the committed scene "
                                      "(not committed, hidden or removed)");
                source = std::make_unique<bake::MeshUvLayout>(manager, placement, std::move(ids), layout.uvSet,
                                                              layout.uvMin, layout.uvMax, options.width, options.height);
            } else {
                source = std::make_unique<bake::UvPlane>(detail::SceneAccess::committedMaterial(scene, layout.material),
                                                         layout.uvMin, layout.uvMax, options.width, options.height);
            }
            std::vector<bake::SurfacePoint> points(size_t(width) * height);
            const bake::PointStats stats = source->resolve(window, points);
            result.coveredTexels = stats.covered;
            result.overlappedTexels = stats.overlapped;
            RTCRayHit missQuery{};
            missQuery.hit.geomID = RTC_INVALID_GEOMETRY_ID;
            const RayHit miss(missQuery);
            onRenderThreads([&] { tbb::parallel_for(0u, height, [&](unsigned y) {
                if (cancelRequested.load(std::memory_order_relaxed)) return;
                MaterialAovPlanes::Cursor cursor;
                bake::Surface surface;
                for (unsigned x = 0; x < width; ++x) {
                    const size_t pixel = size_t(y) * width + x;
                    const bool found = source->surface(points[pixel], surface);
                    RayHit const& hit = found ? surface.hit : miss;
                    for (auto& plane : planes) {
                        if (plane.integer) {
                            static_cast<int32_t*>(plane.image.data())[pixel] = !found ? -1
                                : plane.kind == output::AovKind::PrimId ? surface.primId
                                : plane.kind == output::AovKind::InstanceId ? surface.instanceId : surface.elementId;
                        } else {
                            float* values = plane.image.floats() + pixel * size_t(plane.components);
                            output::ResolveGeometricAov(plane.kind, hit, worldToView, projection, values);
                        }
                    }
                    if (found) materialPlanes.evaluate(surface.material, hit, pixel, cursor);
                }
            }); });
        } else onRenderThreads([&] { tbb::parallel_for(0u, height, [&](unsigned y) {
            if (cancelRequested.load(std::memory_order_relaxed)) return;
            MaterialAovPlanes::Cursor cursor;
            for (unsigned x = 0; x < width; ++x) {
                const RayHit hit = device::PixelCenterHit(manager, rays, x, y, width, height, culling);
                const size_t pixel = size_t(y) * width + x;
                for (auto& plane : planes) {
                    if (plane.integer) {
                        static_cast<int32_t*>(plane.image.data())[pixel] = resolveId(plane.kind, hit);
                    } else {
                        float* values = plane.image.floats() + pixel * size_t(plane.components);
                        output::ResolveGeometricAov(plane.kind, hit, worldToView, projection, values);
                    }
                }
                materialPlanes.evaluate(manager, hit, pixel, cursor);
            }
        }); });
        throwIfCancelled();
        for (size_t i = 0; i < geometric.size(); ++i) result.aovs[geometric[i]] = std::move(planes[i].image);
        if (!materialPlanes.empty())
            WarnMaterialAovFailures(*context, materialPlanes.take(result.materialAovs, result.materialAovTypes));
    }
    result.renderSeconds = seconds();
    setPhase("done");
    stopMonitor();
    if (progressCallback) {
        ProgressInfo done = snapshot();
        done.fraction = 1.0;
        call(done);  // the render is complete: a cancel now is too late
    }
    if (callbackError) std::rethrow_exception(callbackError);
    return result;
}

} // namespace prism
