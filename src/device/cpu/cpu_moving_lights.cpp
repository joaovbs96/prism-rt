// The CPU path tracer over light tables with moving lights
// (CpuMovingLightsBackend), in a translation unit of its own (cpu_trace.h).

#include "cpu_trace.h"

namespace prism::device {

SampleResult TraceMovingLightsSample(SceneManager& scene, CpuSceneState const& state, CameraParams const& camera,
                                     SampleSettings const& settings, unsigned x, unsigned y, unsigned width,
                                     unsigned height, unsigned& seed, unsigned sample, unsigned pixelSeed,
                                     bool lightAovs, SampleMotion const& motion, TraceOverrides const& overrides)
{
    return TraceWith<CpuMovingLightsPathTracer>(scene, state, camera, settings, x, y, width, height, seed, sample,
                                               pixelSeed, lightAovs, motion, overrides);
}

} // namespace prism::device
