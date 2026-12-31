// CPU render device: the standalone and Hydra render loops, running the
// shared integrator (shaders/integrator) per sample on the CPU backend.

#include "cpu_device.h"
#include "cpu_backend.h"
#include "cpu_trace.h"
#include "worker_priority.h"
#include "device/caustic_scene.h"
#include "device/hair_surfaces.h"
#include "device/mnee_scene.h"
#include "device/motion_time.h"
#include "device/opaque_occluders.h"
#include "device/pixel_center_hit.h"
#include "color/color_management.h"
#include "core/load_profile.h"

#include "core/rng.h"
#include "scene/scene_manager.h"
#include "scene/volume_grid.h"

#include <tbb/blocked_range.h>
#include <tbb/blocked_range2d.h>
#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <optional>
#include <string_view>
#include <thread>

namespace prism::device {

namespace {

// Light selection weighs radiance by the luminance of the scene's working
// space.
float3 WorkingLuminance(SceneManager const& scene)
{
    const auto& w = scene.color().luminanceWeights();
    return float3(w[0], w[1], w[2]);
}

// Count actual ray work once per task, including work abandoned by a stop.
struct WorkCounter {
    std::atomic<uint64_t>* total;
    uint64_t value = 0;
    ~WorkCounter() {
        if (total && value) total->fetch_add(value, std::memory_order_relaxed);
    }
};

std::atomic<int> gMotionPerPass{0};

SampleMotion MotionOf(prism::CameraRayParameters const& camera, CpuSceneState const& state, unsigned seed)
{
    static const bool perPass = [] {
        const char* value = std::getenv("PRISM_MOTION_TIME");
        return value && std::string_view(value) == "pass";
    }();
    SampleMotion motion;
    if (camera.motion.active) {
        motion.camera = &camera;
        motion.layer = state.motion.get();
        motion.perPass = perPass || gMotionPerPass.load(std::memory_order_relaxed) > 0;
        motion.seed = seed;
    }
    return motion;
}

// A blurring render whose light table holds moving lights traces with their
// backend (CpuMovingLightsBackend); every other render with the static one.
SampleResult TraceSample(SceneManager& scene, CpuSceneState const& state, CameraParams const& camera,
                         SampleSettings const& settings, unsigned x, unsigned y, unsigned width,
                         unsigned height, unsigned& seed, unsigned sample, unsigned pixelSeed,
                         bool lightAovs = false, SampleMotion const& motion = {},
                         TraceOverrides const& overrides = {})
{
    if (motion.camera && state.lights && !state.lights->movingOf.empty())
        return TraceMovingLightsSample(scene, state, camera, settings, x, y, width, height, seed, sample, pixelSeed,
                                       lightAovs, motion, overrides);
    return TraceWith<CpuPathTracer>(scene, state, camera, settings, x, y, width, height, seed, sample, pixelSeed,
                                    lightAovs, motion, overrides);
}

uint ShaderPixelFilter(prism::PixelFilter filter)
{
    return filter == prism::PixelFilter::Box ? kPixelFilterBox : kPixelFilterBlackmanHarris;
}

// Whether a frame renders with the caustic pass: the scene's state allows it,
// and the frame has a perspective camera, no motion blur, jittered pixel
// samples and no light AOVs. Light paths add to the colour only: the camera
// paths' diffuse, specular and emission AOVs would miss their share of the
// caustics. The denoising guides (albedo, normal) do not depend on it, so a
// frame that renders only them takes the pass.
bool CausticFrame(SceneManager const& scene, CpuSceneState const& state, CameraParams const& camera,
                  SampleMotion const& motion, bool pixelCenters, bool lightAovs)
{
    if (!state.caustic || !state.lights || state.lights->causticAlias.empty()) return false;
    char const* blocker =
        CausticFrameBlocker(scene.environmentSampling, camera.orthographic, motion.camera != nullptr, pixelCenters, lightAovs);
    WarnCausticPassUnused(scene, blocker);
    return blocker == nullptr;
}

// The mass of the lights that the pass's light paths choose from.
float CausticMass(CpuSceneState const& state)
{
    return state.causticChoice ? state.causticChoice->mass : state.lights->causticMass;
}

// One round of the caustic pass: `paths` light paths of sample index
// `sample` into `film`, for the pixels `traced` marks (null: all). Path t's
// sampler scramble is a hash of t and the render's seed, so renders of
// different seeds trace different light paths.
template <class Stop>
void TraceCausticRound(SceneManager& scene, CpuSceneState const& state, CameraParams const& camera,
                       SampleSettings const& settings, unsigned width, unsigned height, unsigned sample,
                       size_t paths, unsigned seed, uint8_t const* traced, CausticFilm& film, Stop&& stop)
{
    film.reset(size_t(width) * height, traced);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, paths, 256), [&](tbb::blocked_range<size_t> const& range) {
        profiling::Attach profile;
        for (size_t t = range.begin(); t != range.end(); ++t) {
            if ((t & 255u) == 0u && stop()) return;
            const unsigned pathSeed = causticPathSeed(unsigned(t), seed);
            TraceCausticPath(scene, state, camera, settings, width, height, sample, pathSeed, film);
        }
    });
}

LightAovPixel ToLightAovs(LightAovSample const& a)
{
    return {ToFloat3(a.albedo), ToFloat3(a.diffuse), ToFloat3(a.specular), ToFloat3(a.emission),
            ToFloat3(a.normal)};
}

void Add(LightAovPixel& sum, LightAovSample const& a)
{
    sum.albedo += ToFloat3(a.albedo);
    sum.diffuse += ToFloat3(a.diffuse);
    sum.specular += ToFloat3(a.specular);
    sum.emission += ToFloat3(a.emission);
    sum.normal += ToFloat3(a.normal);
}

} // namespace

void CpuDevice::SceneChanged(SceneManager& scene)
{
    std::lock_guard lock(m_stateMutex);
    m_stateOf = nullptr;
    m_state.reset();
    m_motionState.reset();
    {
        std::lock_guard aim(m_aimMutex);
        m_aimOf.reset();
        m_aimed.reset();
    }
    // An edited scene's layer may hold geometry the edit changed.
    scene.dropMotionLayer();
}

std::shared_ptr<const CpuSceneState> CpuDevice::PreparedScene(SceneManager& scene, prism::CameraMotion const* motion)
{
    std::lock_guard lock(m_stateMutex);
    if (m_stateOf != &scene || !m_state) {
        // Loading timeline spans of the parts below (PRISM_LOAD_PROFILE).
        prism::load_profile::Scope total("cpu.scene");
        std::optional<prism::load_profile::Scope> part;
        auto beginPart = [&](std::string_view name) {
            part.reset();
            if (prism::load_profile::Enabled()) part.emplace(name);
        };
        auto state = std::make_shared<CpuSceneState>();
        beginPart("cpu.scene.occluders");
        state->culling = scene.cullsBackFaces();
        // Cutouts, shadow links and culled back faces let shadow rays
        // through some primitives: OpaqueOccluders tells them apart.
        state->occluders = std::make_shared<const OpaqueOccluders>(OpaqueOccluders::Build(scene, state->culling));
        beginPart("cpu.scene.lights");
        auto lights = std::make_shared<LightTable>(BuildCpuLightTable(scene));
        state->caustic = CausticPassSceneEnabled(scene, lights.get()) && BuildCausticAlias(*lights);
        state->lights = std::move(lights);
        WarnHairOnSurfaces(scene);
#if PRISM_FEATURE_VOLUMES
        if (prism::volume::HasVolumes(scene.volumes)) state->volumes = CpuVolumes::Build(scene.volumes);
#endif
        beginPart("cpu.scene.mnee");
        state->mnee = MneeSceneEnabled(scene, state->lights.get());
        if (state->mnee) state->mneeGlass = std::make_shared<const MneeGlassBounds>(MneeGlassBoxes(scene));
        part.reset();
        m_state = std::move(state);
        m_motionState.reset();
        m_stateOf = &scene;
    }
    if (!motion || !motion->active || !scene.hasMotion()) return m_state;
    std::shared_ptr<const prism::motion::Layer> layer = scene.motionLayer(motion->shutter);
    if (!layer) return m_state;
    layer->commit();
    if (!m_motionState || m_motionState->motion != layer) {
        auto state = std::make_shared<CpuSceneState>(*m_state);
        state->motion = layer;
        // Moving emitters and lights are sampled where they are at each
        // path's time (LightTable::moving).
        if (!layer->movingIds.empty() || !layer->lights.empty())
            state->lights = std::make_shared<LightTable>(BuildCpuLightTable(scene, layer));
        m_motionState = std::move(state);
    }
    return m_motionState;
}

std::shared_ptr<const CpuSceneState> CpuDevice::AimedScene(SceneManager& scene,
                                                           std::shared_ptr<const CpuSceneState> const& state,
                                                           std::function<bool()> const& stop)
{
    if (CausticAimMode() == CausticAim::Off) return state;
    std::unique_lock lock(m_aimMutex, std::defer_lock);
    while (!lock.try_lock_for(std::chrono::milliseconds(5)))
        if (stop()) return nullptr;
    if (m_aimOf != state) {
        prism::load_profile::Scope part("cpu.scene.caustic");
        auto targets = FrameCausticTargets(scene, state->lights->records, stop);
        if (!targets) return nullptr;
        auto aimed = std::make_shared<CpuSceneState>(*state);
        if (!targets->empty() && asuint(targets->front().w) != 0u)
            aimed->causticChoice = std::make_shared<const CausticChoice>(ChooseCausticLights(state->lights->records, *targets));
        aimed->causticPathsPerSample = CausticPathsPerSample(state->lights->records, *targets);
        if (!targets->empty()) aimed->causticAim = std::make_shared<const std::vector<float4>>(std::move(*targets));
        m_aimed = std::move(aimed);
        m_aimOf = state;
    }
    return m_aimed;
}

DeviceInfo CpuDevice::Info() const
{
    DeviceInfo info;
    info.kind = DeviceKind::Cpu;
    info.motionBlur = true;
    info.volumes = prism::volume::Supported();
    const unsigned threads = std::max(1u, std::thread::hardware_concurrency());
    info.name = "CPU (Embree, " + std::to_string(threads) + " threads)";
    info.hardwareRayTracing = false;
    return info;
}

std::vector<float> CpuDevice::RenderImage(SceneManager& scene, ImageRequest const& request)
{
    const int width = static_cast<int>(request.width);
    const int height = static_cast<int>(request.height);
    std::vector<float> pixels(size_t(width)*height*3);
    if (request.meanSamples) *request.meanSamples = request.samples;
    ImageProgress* const progress = request.progress;
    if (progress) {
        progress->target.store(std::max(1, request.samples), std::memory_order_relaxed);
        progress->started.store(true, std::memory_order_relaxed);
        progress->samples.store(0.0, std::memory_order_relaxed);
        progress->activeFraction.store(1.0, std::memory_order_relaxed);
    }
    const CameraParams camera = ToCameraParams(request.camera);
    auto state = PreparedScene(scene, &request.camera.motion);
    const SampleMotion motion = MotionOf(request.camera, *state, request.seed);
    profiling::Attach profile;
    SampleSettings settings = {request.sampleClamp, request.directClamp, request.indirectClamp, 1.0f,
        request.transparentEscapes, scene.transparentBackground(), request.contributions,
        request.nee.probabilityMin, request.nee.fromDepth, request.nee.spatialLights, request.nee.allLights,
        request.nee.mediumGuiding, WorkingLuminance(scene), scene.metersPerUnit, request.pixelCenters,
        ShaderPixelFilter(request.pixelFilter), request.nee.separateDome,
        uint(request.nee.rouletteMode), uint(std::max(4, request.nee.sobolGroups)), request.nee.domeFolding};
    auto cancelled = [&] { return request.cancel && request.cancel->load(std::memory_order_relaxed); };
    const bool caustic = CausticFrame(scene, *state, camera, motion, request.pixelCenters, request.lightAovs != nullptr);
    if (caustic) {
        state = AimedScene(scene, state, cancelled);
        if (!state) return {};
        settings.causticMass = CausticMass(*state);
        settings.causticDebug = CausticDebugMode();
    }
    CausticFilm causticFilm;
    const AdaptiveSettings& adaptive = request.adaptive;
    const size_t count = size_t(width) * height;
    std::vector<unsigned> seeds(count);
    std::vector<Color3> sums(count, Color3(0));
    std::vector<float> coverageSums(request.coverage ? count : 0, 0.0f);
    std::vector<Color3> evenSums(adaptive.Enabled() ? count : 0, Color3(0));
    // The shadows of catchers and the glass in the coverage are noisy too.
    const bool adaptiveCoverage = adaptive.Enabled() && scene.noisyCoverage() && request.coverage;
    std::vector<float> evenCoverageSums(adaptiveCoverage ? count : 0, 0.0f);
    const bool through = request.through && scene.transparentBackground();
    std::vector<Color3> throughSums(through ? count : 0, Color3(0));
    std::vector<int> samples(count, 0);
    // Denoising needs the albedo and normal guides of the light AOVs.
    const bool lightAovs = request.lightAovs != nullptr || request.denoised != nullptr;
    std::vector<LightAovPixel> aovSums(lightAovs ? count : 0);
    ActivePixels active;
    active.Reset(unsigned(width), unsigned(height));
    // Without adaptive sampling or a time limit this is one round of all
    // samples per pixel. A time limit renders one sample per round, so it is
    // checked at every sample boundary; the samples are the same.
    const bool timed = request.timeLimitSeconds > 0.0;
    const auto start = std::chrono::steady_clock::now();
    if (request.timeLimitReached) *request.timeLimitReached = false;
    int done = 0;
    while (done < request.samples) {
        if (cancelled()) return {};
        if (timed && done > 0 &&
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() >=
                request.timeLimitSeconds) {
            if (request.timeLimitReached) *request.timeLimitReached = true;
            break;
        }
        const int next = timed ? done + 1
            : adaptive.Enabled()
            ? std::min(request.samples, done < adaptive.minSamples ? adaptive.minSamples : done + adaptive.step)
            : request.samples;
        // Progress: the round's traced pixel-samples, added once per row.
        const uint64_t roundWork = uint64_t(active.Count()) * uint64_t(next - done);
        std::atomic<uint64_t> roundDone{0};
        // The caustic pass traces its light paths once per sample index.
        if (caustic) settings.causticPaths = uint(CausticPathCount(active.Count(), state->causticPathsPerSample));
        tbb::parallel_for(0, height, [&](int y) {
            if (cancelled()) return;
            profiling::Attach rowProfile;
            uint64_t rowWork = 0;
            for (int x = 0; x < width; ++x) {
                const size_t pixel = size_t(y) * width + x;
                if (!active.Active(pixel)) continue;
                rowWork += uint64_t(next - done);
                unsigned& seed = seeds[pixel];
                // The pixel's sampler scramble (64 TEA rounds), the same for
                // all its samples: hashed once per pixel and round, not per sample.
                const unsigned pixelSeed = seedImage(unsigned(x), unsigned(y), unsigned(width), request.seed);
                if (done == 0) seed = tea<64>(unsigned(y*width) ^ request.seed, unsigned(x));
                for (int sample = done; sample < next; ++sample) {
                    // A cancelled render's pixels are dropped: stop within
                    // a pixel's samples too (one round may be all of them).
                    if ((sample & 15) == 15 && cancelled()) return;
                    const auto result = TraceSample(scene, *state, camera, settings, unsigned(x),
                        unsigned(y), unsigned(width), unsigned(height), seed, unsigned(sample),
                        pixelSeed, lightAovs, motion);
                    sums[pixel] += ToFloat3(result.color);
                    if (request.coverage) coverageSums[pixel] += result.coverage;
                    if (through) throughSums[pixel] += ToFloat3(result.through);
                    if (lightAovs) Add(aovSums[pixel], result.aovs);
                    if (adaptive.Enabled() && sample % 2 == 0) evenSums[pixel] += ToFloat3(result.color);
                    if (adaptiveCoverage && sample % 2 == 0) evenCoverageSums[pixel] += result.coverage;
                }
                samples[pixel] = next;
            }
            if (progress && rowWork && roundWork) {
                const uint64_t finished = roundDone.fetch_add(rowWork, std::memory_order_relaxed) + rowWork;
                progress->samples.store(done + double(next - done) * double(finished) / double(roundWork),
                                        std::memory_order_relaxed);
            }
        });
        if (cancelled()) return {};
        if (caustic) {
            for (int sample = done; sample < next; ++sample) {
                TraceCausticRound(scene, *state, camera, settings, unsigned(width), unsigned(height),
                                  unsigned(sample), settings.causticPaths, request.seed, active.Mask(), causticFilm,
                                  cancelled);
                if (cancelled()) return {};
                tbb::parallel_for(0, height, [&](int y) {
                    for (int x = 0; x < width; ++x) {
                        const size_t pixel = size_t(y) * width + x;
                        if (!active.Active(pixel)) continue;
                        const Color3 value = ToFloat3(
                            causticClampSample(causticFilm.value(pixel), settings.sampleClamp, settings.exposureScale));
                        sums[pixel] += value;
                        if (adaptive.Enabled() && sample % 2 == 0) evenSums[pixel] += value;
                    }
                });
            }
        }
        done = next;
        if (progress) progress->samples.store(double(done), std::memory_order_relaxed);
        if (done < request.samples && adaptive.CheckAfter(done)) {
            profiling::Scope checkTimer(profiling::AdaptiveCheck);
            const float scale = ImageScale(count, [&](size_t pixel) {
                return (sums[pixel].x() + sums[pixel].y() + sums[pixel].z()) / float(samples[pixel]);
            });
            active.Update(adaptive.threshold, [&](size_t pixel) {
                    const float sum[4] = {sums[pixel].x(), sums[pixel].y(), sums[pixel].z(),
                                          adaptiveCoverage ? coverageSums[pixel] : 0.0f};
                    const float even[4] = {evenSums[pixel].x(), evenSums[pixel].y(), evenSums[pixel].z(),
                                           adaptiveCoverage ? evenCoverageSums[pixel] : 0.0f};
                    return adaptiveCoverage ? AdaptiveErrorOver(sum, even, done, scale)
                                            : AdaptiveError(sum, even, done, scale);
                });
            if (progress) progress->activeFraction.store(double(active.Count()) / double(count), std::memory_order_relaxed);
            if (active.Count() == 0) break;
        }
    }
    profiling::Scope filmTimer(profiling::Film);
    double total = 0.0;
    size_t atMax = 0;
    for (size_t pixel = 0; pixel < count; ++pixel) {
        Color3 value = sums[pixel];
        value /= float(samples[pixel]);
        for (int c = 0; c < 3; ++c) pixels[3 * pixel + c] = value[c];
        if (through) throughSums[pixel] /= float(samples[pixel]);
        if (lightAovs) {
            LightAovPixel& a = aovSums[pixel];
            const float scale = 1.0f / float(samples[pixel]);
            a.albedo *= scale;
            a.diffuse *= scale;
            a.specular *= scale;
            a.emission *= scale;
            a.normal *= scale;
        }
        total += samples[pixel];
        atMax += samples[pixel] >= request.samples;
    }
    if (request.meanSamples) *request.meanSamples = total / double(count);
    if (request.fractionAtMaxSamples) *request.fractionAtMaxSamples = count ? double(atMax) / double(count) : 0.0;
    filmTimer.stop();
    {
        profiling::Scope denoiseTimer(profiling::Denoise);
        DenoiseRenderedImage(*this, request, pixels, aovSums);
    }
    if (request.lightAovs) *request.lightAovs = std::move(aovSums);
    if (request.coverage) {
        request.coverage->resize(count);
        for (size_t pixel = 0; pixel < count; ++pixel)
            (*request.coverage)[pixel] = std::clamp(coverageSums[pixel] / float(samples[pixel]), 0.0f, 1.0f);
    }
    if (through) {
        *request.through = std::move(throughSums);
        *request.backgroundLight = state->lights->backgroundLight;
    }
    return pixels;
}

// A pass is one sample of every pixel, and short passes are common (a small
// image): what does not change between them is kept. The pixels'
// seeds are 64 rounds of TEA each (a large share of a cheap scene's time when
// hashed again for every sample), and a new task arena per pass has to gather its
// workers again.
struct CpuDevice::PassCache {
    std::mutex mutex;
    unsigned width = 0, height = 0, seed = 0;
    std::shared_ptr<const std::vector<unsigned>> pixelSeeds;
    int concurrency = 0;
    std::shared_ptr<tbb::task_arena> arena;
    // The workers' priority in `arena` (destroyed before it).
    CpuWorkerPriority priority = CpuWorkerPriority::Normal;
    std::unique_ptr<tbb::task_scheduler_observer> priorityObserver;
};

MotionTimePerPass::MotionTimePerPass() { ++gMotionPerPass; }
MotionTimePerPass::~MotionTimePerPass() { --gMotionPerPass; }

CpuDevice::CpuDevice() : m_pass(std::make_unique<PassCache>()) {}
CpuDevice::~CpuDevice() = default;

void CpuDevice::RenderPass(SceneManager& scene, PassRequest const& request)
{
    using Clock = std::chrono::steady_clock;
    const unsigned width = request.width;
    const unsigned height = request.height;
    const bool tracePrimary = request.tracePrimary && request.resolvePrimary;
    auto abandoned = [&] { return request.abandoned && request.abandoned(); };
    auto paused = [&] { return request.paused && request.paused(); };
    const CameraParams camera = ToCameraParams(request.camera);
    auto state = PreparedScene(scene, &request.camera.motion);
    const SampleMotion motion = MotionOf(request.camera, *state, request.seed);
    SampleSettings settings = {request.shading.sampleClamp,
        request.shading.directClamp, request.shading.indirectClamp,
        request.shading.exposureScale, request.shading.transparentEscapes, scene.transparentBackground(), kContributionAll,
        request.shading.nee.probabilityMin, request.shading.nee.fromDepth,
        request.shading.nee.spatialLights, request.shading.nee.allLights,
        request.shading.nee.mediumGuiding, WorkingLuminance(scene), scene.metersPerUnit,
        request.shading.pixelCenters, ShaderPixelFilter(request.shading.pixelFilter),
        request.shading.nee.separateDome, uint(request.shading.nee.rouletteMode),
        uint(std::max(4, request.shading.nee.sobolGroups)), request.shading.nee.domeFolding};
    // The caustic pass: at most one light path per pixel the pass traces
    // (CausticPathCount), all traced before the tiles and added to their pixels.
    const bool caustic = request.traceColor && !request.tiles.empty() &&
                         CausticFrame(scene, *state, camera, motion, request.shading.pixelCenters,
                                      request.lightAovs != nullptr && !request.lightAovGuidesOnly);
    std::vector<uint8_t> causticTraced;
    size_t causticPaths = 0;
    if (caustic) {
        state = AimedScene(scene, state, abandoned);
        if (!state) return;
        causticTraced.assign(size_t(width) * height, 0);
        for (PixelTile const& tile : request.tiles)
            for (unsigned y = tile.y; y < tile.y + tile.height; ++y)
                for (unsigned x = tile.x; x < tile.x + tile.width; ++x) {
                    const size_t pixel = size_t(y) * width + x;
                    if (request.activePixels && !request.activePixels[pixel]) continue;
                    causticPaths += causticTraced[pixel] == 0;
                    causticTraced[pixel] = 1;
                }
        causticPaths = CausticPathCount(causticPaths, state->causticPathsPerSample);
        settings.causticPaths = uint(causticPaths);
        settings.causticMass = CausticMass(*state);
        settings.causticDebug = CausticDebugMode();
    }
    CausticFilm causticFilm;
    const bool through = request.through && scene.transparentBackground();
    if (through) *request.backgroundLight = state->lights->backgroundLight * settings.exposureScale;

    std::shared_ptr<tbb::task_arena> arena;
    std::shared_ptr<const std::vector<unsigned>> pixelSeedsOwner;
    {
        std::lock_guard lock(m_pass->mutex);
        const int concurrency = std::max(1, request.concurrency);
        if (!m_pass->arena || m_pass->concurrency != concurrency) {
            m_pass->priorityObserver.reset();
            m_pass->arena = std::make_shared<tbb::task_arena>(concurrency);
            m_pass->concurrency = concurrency;
            m_pass->priority = CpuWorkerPriority::Normal;
        }
        if (m_pass->priority != request.workerPriority) {
            m_pass->priorityObserver.reset();
            m_pass->priorityObserver = ObserveWorkerPriority(*m_pass->arena, request.workerPriority);
            m_pass->priority = request.workerPriority;
        }
        arena = m_pass->arena;
        if (!m_pass->pixelSeeds || m_pass->width != width || m_pass->height != height ||
            m_pass->seed != request.seed) {
            auto seeds = std::make_shared<std::vector<unsigned>>(size_t(width) * height);
            arena->execute([&] {
                tbb::parallel_for(tbb::blocked_range<unsigned>(0u, height, 16u),
                    [&](tbb::blocked_range<unsigned> const& rows) {
                        for (unsigned y = rows.begin(); y != rows.end(); ++y)
                            for (unsigned x = 0; x < width; ++x)
                                (*seeds)[size_t(y) * width + x] = seedPass(x, y, width, request.seed);
                    });
            });
            m_pass->pixelSeeds = std::move(seeds);
            m_pass->width = width; m_pass->height = height; m_pass->seed = request.seed;
        }
        pixelSeedsOwner = m_pass->pixelSeeds;
    }
    const unsigned* const pixelSeeds = pixelSeedsOwner->data();
    tbb::task_arena& renderArena = *arena;
    // Tiles are claimed in the order of request.tiles (a cursor), not by
    // position in the range each task holds: TBB splits the range in halves,
    // so tasks would start at positions such as n/2 and n/4, whose tiles the
    // refinement schedule (session/refinement_tiles.h) places next to the
    // image origin, and early tiles would cluster in one corner. Claimed in
    // order, the tiles done at any moment are the schedule's prefix except
    // for those in flight. Every tile traces its own pixels with their own
    // random streams, so the order does not change the image.
    if (caustic && causticPaths > 0) {
        // A sample index may be split between passes over different tiles:
        // the first tile's position joins the seed, so they trace different
        // light paths.
        const PixelTile& first = request.tiles.front();
        const unsigned seed = CausticPassSeed(request.seed, first.y * width + first.x);
        renderArena.execute([&] {
            TraceCausticRound(scene, *state, camera, settings, width, height, unsigned(request.sample),
                              causticPaths, seed, causticTraced.data(), causticFilm, abandoned);
        });
        if (abandoned()) return;
    }
    std::atomic<size_t> nextTile{0};
    renderArena.execute([&] {
        tbb::parallel_for(tbb::blocked_range<size_t>(0, request.tiles.size(), 1),
            [&](tbb::blocked_range<size_t> const &range) {
                profiling::Attach profile;
                WorkCounter colorWork{request.colorPixels};
                WorkCounter geometricWork{request.geometricOnlyPixels};
                WorkCounter rayTime{request.rayNanoseconds};
                WorkCounter primaryTime{request.primaryNanoseconds};
                for (size_t claim = range.begin(); claim != range.end(); ++claim) {
                    while (paused()) {
                        if (abandoned()) return;
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    }
                    const size_t tileIndex = nextTile.fetch_add(1, std::memory_order_relaxed);
                    auto const &tile = request.tiles[tileIndex];
                    auto rayStart = Clock::now();
                    for (unsigned y = tile.y; y < tile.y + tile.height; ++y) {
                        if (abandoned()) return;
                        for (unsigned x = tile.x; x < tile.x + tile.width; ++x) {
                            const size_t pixel = static_cast<size_t>(y) * width + x;
                            if (!request.traceColor) continue;
                            if (request.activePixels && !request.activePixels[pixel]) continue;
                            unsigned int &seed = request.rngStates[pixel];
                            // seedImage is seedPass: the pixel's seed starts its stream too.
                            if (request.sample == 0) seed = pixelSeeds[pixel];
                            const auto result = TraceSample(scene, *state, camera, settings, x, y, width,
                                height, seed, unsigned(request.sample), pixelSeeds[pixel],
                                request.lightAovs != nullptr, motion);
                            ++colorWork.value;
                            request.colors[pixel] = ToFloat3(result.color);
                            if (caustic)
                                request.colors[pixel] += ToFloat3(causticClampSample(
                                    causticFilm.value(pixel), settings.sampleClamp, settings.exposureScale));
                            request.coverage[pixel] = result.coverage;
                            if (through) request.through[pixel] = ToFloat3(result.through);
                            if (request.lightAovs) request.lightAovs[pixel] = ToLightAovs(result.aovs);
                        }
                    }
                    auto primaryStart = Clock::now();
                    rayTime.value += std::chrono::duration_cast<std::chrono::nanoseconds>(
                        primaryStart-rayStart).count();
                    if (tracePrimary) {
                        for (unsigned y = tile.y; y < tile.y + tile.height; ++y) {
                            if (abandoned()) return;
                            for (unsigned x = tile.x; x < tile.x + tile.width; ++x) {
                                if (!request.traceColor) ++geometricWork.value;
                                request.resolvePrimary(x, y,
                                    PixelCenterHit(scene, request.camera, x, y, width, height, state->culling));
                            }
                        }
                    }
                    primaryTime.value += std::chrono::duration_cast<std::chrono::nanoseconds>(
                        Clock::now()-primaryStart).count();
                    if (request.tileFinished) request.tileFinished(tileIndex);
                }
            });
    });
}

bool CpuDevice::RenderPreview(SceneManager& scene, PreviewRequest const& request)
{
    auto const traceStart = std::chrono::steady_clock::now();
    struct ReportTime {
        PreviewRequest const& request;
        std::chrono::steady_clock::time_point start;
        ~ReportTime() {
            if (request.traceMilliseconds)
                *request.traceMilliseconds = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - start).count();
        }
    } reportTime{request, traceStart};
    const unsigned width = request.width, height = request.height;
    const unsigned previewWidth = request.previewWidth, previewHeight = request.previewHeight;
    std::atomic<bool> cancelled{false};
    auto stopRequested = [&] { return request.stopRequested && request.stopRequested(); };
    const CameraParams camera = ToCameraParams(request.camera);
    const auto state = PreparedScene(scene, &request.camera.motion);
    const SampleMotion motion = MotionOf(request.camera, *state, request.seed);
    const SampleSettings settings = {request.shading.sampleClamp,
        request.shading.directClamp, request.shading.indirectClamp,
        request.shading.exposureScale, request.shading.transparentEscapes, scene.transparentBackground(), kContributionAll,
        request.shading.nee.probabilityMin, request.shading.nee.fromDepth,
        request.shading.nee.spatialLights, request.shading.nee.allLights,
        request.shading.nee.mediumGuiding, WorkingLuminance(scene), scene.metersPerUnit,
        request.shading.pixelCenters, ShaderPixelFilter(request.shading.pixelFilter),
        request.shading.nee.separateDome, uint(request.shading.nee.rouletteMode),
        uint(std::max(4, request.shading.nee.sobolGroups)), request.shading.nee.domeFolding};
    const bool through = request.writeThrough && scene.transparentBackground();
    if (through) *request.backgroundLight = state->lights->backgroundLight * settings.exposureScale;
    TraceOverrides overrides;
    if (request.filtered) {
        // A short path trace (direct light and the first bounces), filtered
        // by the session (FilterPreviewOnHost).
        overrides.depthLimit = kFilteredPreviewDepth;
        overrides.noMnee = true;
    }
    tbb::parallel_for(
        tbb::blocked_range2d<unsigned int>(
            0, previewHeight, 4, 0, previewWidth, 8),
        [&](tbb::blocked_range2d<unsigned int> const &range) {
    WorkCounter colorWork{request.colorPixels};
    profiling::Attach profile;
    if (cancelled.load(std::memory_order_relaxed)) return;
    for (unsigned int py = range.rows().begin();
         py != range.rows().end(); ++py) {
        if (stopRequested()) {
            cancelled.store(true, std::memory_order_relaxed);
            return;
        }
        const unsigned int y = std::min(height - 1,
            static_cast<unsigned int>((static_cast<uint64_t>(2 * py + 1) *
                                       height) / (2 * previewHeight)));
        for (unsigned int px = range.cols().begin();
             px != range.cols().end(); ++px) {
            const unsigned int x = std::min(width - 1,
                static_cast<unsigned int>((static_cast<uint64_t>(2 * px + 1) *
                                           width) / (2 * previewWidth)));
            unsigned int seed = tea<64>(
                ((py * previewWidth + px) ^ request.seed) ^ 0x9e3779b9u,
                (px + 0x85ebca6bu) ^ (py * 0xc2b2ae35u));
            const RTCRay center = prism::MakeCameraRayWithLens(request.camera,
                static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f,
                width, height, nullptr);
            if (!request.traceColor) {
                if (request.tracePrimary) {
                    const RayHit primary = scene.castRayCulled(center, state->culling);
                    request.writePixel(px, py, Color3(0.0f), 0.0f, &primary);
                } else {
                    request.writePixel(px, py, Color3(0.0f), 0.0f, nullptr);
                }
                continue;
            }
            const auto result = TraceSample(scene, *state, camera, settings, x, y, width, height,
                                            seed, 0u, seed, bool(request.writeLightAovs), motion, overrides);
            const Color3 color = ToFloat3(result.color);
            const float coverage = result.coverage;
            ++colorWork.value;
            if (request.tracePrimary) {
                const RayHit primary = scene.castRayCulled(center, state->culling);
                request.writePixel(px, py, color, coverage, &primary);
            } else {
                request.writePixel(px, py, color, coverage, nullptr);
            }
            if (request.writeLightAovs) request.writeLightAovs(px, py, ToLightAovs(result.aovs));
            if (through) request.writeThrough(px, py, ToFloat3(result.through));
        }
    }
        });
    // A stop after the last row leaves a complete preview.
    return !cancelled.load(std::memory_order_relaxed);
}

RTCRayHit CpuDevice::Intersect(SceneManager& scene, prism::PathRay const& ray)
{
    return scene.intersectRaw(ray);
}

} // namespace prism::device
