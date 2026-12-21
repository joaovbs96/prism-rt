#pragma once

// One sample of the CPU device's path tracer, shared by the render loop
// (cpu_device.cpp, the static backend) and cpu_moving_lights.cpp (the
// backend of light tables with moving lights). The two path tracer
// instantiations live in separate translation units: in one, the second
// cost the static path some speed (its code generation).

#include "cpu_backend.h"
#include "cpu_device.h"
#include "device/motion_time.h"
#include "core/rng.h"

#include <optional>

namespace prism::device {

// A render's motion blur (CameraMotion::active): its camera and layer.
struct SampleMotion {
    prism::CameraRayParameters const* camera = nullptr;  // null: no motion blur
    prism::motion::Layer const* layer = nullptr;         // null: nothing in the scene moves
    // PRISM_MOTION_TIME=pass (diagnostics): every pixel of a sample index at
    // one instant, the GPU devices' (PassShutterFraction of the render's seed).
    bool perPass = false;
    unsigned seed = 0;
};

// Per-call changes to how a sample is traced. The direct-light preview limits
// the path to the camera's hit and one scattering vertex (depthLimit 2): light
// seen directly and light reaching the first surface, with both strategies of
// that vertex (next-event estimation and the BSDF sample) and nothing after
// them; manifold NEE is off, since it also weighs the emission a path meets.
// The approximate preview (approximate) is a short path trace with several
// light samples at its sharp vertices (PathTracer::approx).
struct TraceOverrides {
    int depthLimit = 0;  // 0: the scene's maximum depth
    bool noMnee = false;
    bool approximate = false;
    // PRISM_TMP: comparison switches (CpuBackend::approximateShadowSamples...).
    uint32_t approximateShadows = 1u;
    bool approximatePastSharp = false;
};

// One sample of the shared path tracer; seed carries the pixel's random state.
// The sampler's sequence is indexed by `sample`, scrambled per pixel.
template <class Tracer>
SampleResult TraceWith(SceneManager& scene, CpuSceneState const& state, CameraParams const& camera,
                       SampleSettings const& settings, unsigned x, unsigned y, unsigned width,
                       unsigned height, unsigned& seed, unsigned sample, unsigned pixelSeed,
                       bool lightAovs, SampleMotion const& motion, TraceOverrides const& overrides = {})
{
    Tracer tracer;
    tracer.aovs = lightAovs;
    tracer.backend.scene = &scene;
    tracer.backend.occluders = state.occluders.get();
    tracer.backend.lights = state.lights.get();
    tracer.backend.placements = state.placements.get();
    tracer.backend.lobes = state.lights && state.lights->lobes;
    tracer.backend.culling = state.culling;
    tracer.backend.mnee = state.mnee && !overrides.noMnee;
    tracer.backend.depthLimit = overrides.depthLimit;
    tracer.backend.approximate = overrides.approximate;
    tracer.backend.approximateShadows = overrides.approximateShadows;
    tracer.backend.approximatePastSharp = overrides.approximatePastSharp;
    tracer.backend.mneeGlass = state.mneeGlass.get();
#if PRISM_FEATURE_VOLUMES
    tracer.backend.volumes = state.volumes.get();
#endif
    tracer.backend.rng.state = seed;
    tracer.path.sampler = {sample, pixelSeed, 0u, kSobolGroups};
    std::optional<CameraParams> movedCamera;
    if (motion.camera) {
        // The sample's time, fixed along its path: the camera there, the
        // layer's ray time and MDL's animation time.
        prism::CameraMotion const& cameraMotion = motion.camera->motion;
        const float u = motion.perPass ? PassShutterFraction(sample, motion.seed) : ShutterFraction(sample, pixelSeed);
        const double time = prism::motion::TimeAt(cameraMotion.shutter, double(u));
        if (cameraMotion.cameraToWorld.size() > 1) {
            const prism::Matrix4d toWorld = prism::motion::TransformAt(cameraMotion.cameraToWorld, time);
            movedCamera = ToCameraParams(*motion.camera, &toWorld);
        }
        tracer.backend.motion = motion.layer;
        tracer.backend.time = motion.layer ? motion.layer->rayTime(time) : 0.0f;
        tracer.backend.animationTime = float(time / cameraMotion.timeCodesPerSecond);
    }
    profiling::Scope timer(profiling::Sample);
    const SampleResult result = tracer.renderSample(movedCamera ? *movedCamera : camera, x, y, width, height, settings);
    seed = tracer.backend.rng.state;
    return result;
}

// One light path of the caustic pass (PathTracer::traceCausticPath) for
// sample index `sample`, splatted into `film`. `pathSeed` scrambles the
// path's sampler and seeds its white noise; the static backend only (the
// pass is off with motion blur).
inline void TraceCausticPath(SceneManager& scene, CpuSceneState const& state, CameraParams const& camera,
                             SampleSettings const& settings, unsigned width, unsigned height, unsigned sample,
                             unsigned pathSeed, CausticFilm& film)
{
    CpuPathTracer tracer;
    tracer.aovs = false;
    tracer.backend.scene = &scene;
    tracer.backend.occluders = state.occluders.get();
    tracer.backend.lights = state.lights.get();
    tracer.backend.placements = state.placements.get();
    tracer.backend.lobes = state.lights && state.lights->lobes;
    tracer.backend.culling = state.culling;
    tracer.backend.mnee = state.mnee;
    tracer.backend.mneeGlass = state.mneeGlass.get();
    tracer.backend.causticFilm = &film;
    tracer.backend.rng.state = causticPathRng(pathSeed, sample);
    tracer.path.sampler = {sample, pathSeed, 0u, kSobolGroups};
#if PRISM_FEATURE_SAMPLING_OPTIONS
    tracer.path.sampler.sobolGroups = settings.sobolGroups;
#endif
    profiling::Scope timer(profiling::Sample);
    tracer.traceCausticPath(camera, width, height, settings);
}

// TraceWith<CpuMovingLightsPathTracer> (cpu_moving_lights.cpp).
SampleResult TraceMovingLightsSample(SceneManager& scene, CpuSceneState const& state, CameraParams const& camera,
                                     SampleSettings const& settings, unsigned x, unsigned y, unsigned width,
                                     unsigned height, unsigned& seed, unsigned sample, unsigned pixelSeed,
                                     bool lightAovs, SampleMotion const& motion,
                                     TraceOverrides const& overrides = {});

} // namespace prism::device
