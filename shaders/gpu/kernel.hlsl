// The render kernel of the GPU devices: one sample of one pixel per thread,
// in the pixel order and with the random-number seeding of the CPU render
// loops. Compiled by DXC for Metal (DXIL, then Metal shader converter) and
// for Vulkan (SPIR-V); resources.hlsl comes from shaders/gpu/metal or
// shaders/gpu/vulkan. The host inserts the generated MDL code at the marker.
//
// With PRISM_CALL_MATERIALS this is the raygen shader of the Vulkan ray
// tracing pipeline instead: no MDL code, the programs are callable shaders
// (gpu/vulkan/material_callable.hlsl). With PRISM_MATERIAL_FUNCTIONS as well
// it stays a compute kernel whose resources.hlsl calls the programs as
// functions (gpu/metal_spirv: Metal visible functions).

#include "shared/prism_gpu_types.h"
#include "cost_profile.hlsl" // PRISM_COST: the Vulkan cost profile variant only
#include "integrator/path_tracer.h"
#include "resources.hlsl"
#include "accessors.hlsl"
#include "gpu/gpu_volumes.hlsl" // PRISM_VOLUME_GRID: kernels with volumes only
#include "geometry.hlsl"
#include "gpu/material/mdl_types.hlsl"
#ifndef PRISM_CALL_MATERIALS
#include "gpu/material/mdl_runtime.hlsl"
#endif
//@PRISM_MDL_CODE@
#include "gpu_backend.hlsl"

typedef PathTracer<GpuBackend, GpuHit, GpuShading> GpuPathTracer;

// Tests of shader failures (PRISM_TEST_BROKEN_SHADER, AssembleShader):
// a name that is not defined, in every kernel (1), in the light AOV
// variants only (2) or in the kernels that hold their materials (3). Never
// defined otherwise.
#if defined(PRISM_TEST_BROKEN_SHADER)
#if PRISM_TEST_BROKEN_SHADER == 1 || (PRISM_TEST_BROKEN_SHADER == 2 && PRISM_LIGHT_AOVS) || \
    (PRISM_TEST_BROKEN_SHADER == 3 && !defined(PRISM_CALL_MATERIALS))
static const uint prismTestBrokenShader = kPrismTestUndefinedName;
#endif
#endif

// The pinhole ray through a pixel's center, for geometric outputs.
PathRay pixelCenterRay(CameraParams camera, uint x, uint y, uint width, uint height)
{
    PathRay center;
    center.ray = cameraRay(camera, float(x) + 0.5f, float(y) + 0.5f, width, height, false, (float2)0.0f);
    center.footprint = emptyFootprint();
    return center;
}

CameraParams frameCamera(GpuFrame frame)
{
    CameraParams camera;
    for (int r = 0; r < 4; ++r) {
        camera.inverseProjection[r] = frame.inverseProjection[r];
        camera.cameraToWorld[r] = frame.cameraToWorld[r];
    }
    camera.nearClip = frame.camera.x;
    camera.farClip = frame.camera.y;
    camera.apertureRadius = frame.camera.z;
    camera.focusDistance = frame.camera.w;
    camera.orthographic = (frame.settings.z & kFrameOrthographic) != 0u;
    return camera;
}

// Debug views of the primary hit (PRISM_GPU_DEBUG): 1 normal, 2 texture
// coordinates, 3 material index, 4 hit distance. No material views: they
// would inline every material a second time.
float3 debugView(inout GpuPathTracer tracer, CameraParams camera, uint x, uint y, uint width, uint height,
                 uint mode)
{
    const GpuHit hit = tracer.backend.intersect(tracer.cameraSample(camera, x, y, width, height, false, kPixelFilterBox));
    if (!hit.surface.valid) return float3(0.0f, 0.0f, 0.2f);
    if (mode == 1u) return hit.surface.n * 0.5f + 0.5f;
    if (mode == 2u) return float3(frac(hit.surface.u), frac(hit.surface.v), 0.0f);
    if (mode == 3u) return float3(float(hit.material % 7u) / 6.0f, float(hit.material % 5u) / 4.0f, 1.0f);
    return (float3)hit.surface.t;
}

void renderThread(uint thread)
{
    const GpuFrame frame = gpu_frame();
    if (thread >= frame.work.x) return;
#ifdef PRISM_SHADER_SALT
    if (thread == PRISM_SHADER_SALT) return; // never: makes the code unique (cold-compile measurements)
#endif
    const uint flags = frame.settings.z;
    const CameraParams camera = frameCamera(frame);
    const SampleSettings settings = {frame.shading.x, frame.clamps.x, frame.clamps.y, frame.shading.y,
                                     (flags & kFrameTransparentEscapes) != 0u,
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
                                     (flags & kFrameTransparentBackground) != 0u,
#endif
                                     frame.counts.w != 0u ? frame.counts.w : kContributionAll,
                                     frame.shading.z, int(frame.shading.w),
                                     (flags & kFrameSpatialLights) != 0u, (flags & kFrameAllLights) != 0u,
                                     (flags & kFrameMediumGuiding) != 0u,
                                     float3(frame.color.x, frame.color.y, frame.color.z), frame.color.w,
#if PRISM_FEATURE_SAMPLING_OPTIONS
                                     (flags & kFramePixelCenters) != 0u,
                                     (flags & kFrameBlackmanHarris) != 0u ? kPixelFilterBlackmanHarris : kPixelFilterBox,
                                     (flags & kFrameSeparateDome) != 0u,
                                     (flags & kFrameRouletteUnclamped) != 0u ? 1u : 0u,
                                     frame.lights.w != 0u ? frame.lights.w : kSobolGroups,
                                     (flags & kFrameDomeFolding) != 0u
#if PRISM_FEATURE_CAUSTIC_PASS
                                     , asuint(frame.clamps.w), frame.clamps.z,
                                     (flags & kFrameCausticPathTracer) != 0u    ? kCausticDebugPathTracer
                                     : (flags & kFrameCausticLightTracer) != 0u ? kCausticDebugLightTracer
                                                                                : 0u
#endif
                                     };
#else
                                     (flags & kFramePixelCenters) != 0u,
                                     (flags & kFrameBlackmanHarris) != 0u ? kPixelFilterBlackmanHarris : kPixelFilterBox
#if PRISM_FEATURE_CAUSTIC_PASS
                                     , asuint(frame.clamps.w), frame.clamps.z,
                                     (flags & kFrameCausticPathTracer) != 0u    ? kCausticDebugPathTracer
                                     : (flags & kFrameCausticLightTracer) != 0u ? kCausticDebugLightTracer
                                                                                : 0u
#endif
                                     };
#endif
    const uint width = frame.size.x;
    const uint height = frame.size.y;
    const uint mode = frame.work.z;
    GpuPathTracer tracer;
#if PRISM_LIGHT_AOVS
    // The light AOV variant of the kernel (PRISM_LIGHT_AOVS): every sample gathers them.
    tracer.aovs = true;
#endif

#if PRISM_FEATURE_CAUSTIC_PASS
    // The caustic pass: thread t traces light path work.y + t of sample index
    // counts.z (caustic.h's seeds), splatting into the film.
    if (mode == kModeCausticResolve) {
        gpu_caustic_resolve(asuint(frame.motion.w), gpu_pixel(thread), (frame.counts.z & 1u) == 0u,
                            settings.sampleClamp, settings.exposureScale);
        return;
    }
    if (mode == kModeCaustic) {
        const uint pathSeed = causticPathSeed(frame.work.y + thread, frame.settings.w);
#if PRISM_FEATURE_SAMPLING_OPTIONS
        const Sampler lightSampler = {frame.counts.z, pathSeed, 0u, settings.sobolGroups};
#else
        const Sampler lightSampler = {frame.counts.z, pathSeed, 0u};
#endif
        tracer.path.sampler = lightSampler;
#if PRISM_FEATURE_VOLUMES
        gpu_volume_begin_path();
#endif
        tracer.backend.rng.state = causticPathRng(pathSeed, frame.counts.z);
        tracer.traceCausticPath(camera, width, height, settings);
#if PRISM_FEATURE_VOLUMES
        gpu_volume_end_path();
#endif
        return;
    }
#endif

    // One call site of renderSample (and of the primary-hit intersection):
    // DXC inlines every call, so each extra site duplicates every material.
    const bool preview = mode == kModePreview;
    uint x, y;
    uint pixel = 0u;
    bool replicated = false;
    uint sampleIndex = 0u;
    if (preview) {
        if (frame.work.y != 0u) thread = gpu_pixel(thread); // a part of the preview
        const uint previewWidth = frame.size.z;
        const uint previewHeight = frame.size.w;
        const uint px = thread % previewWidth;
        const uint py = thread / previewWidth;
        y = min(height - 1u, ((2u * py + 1u) * height) / (2u * previewHeight));
        x = min(width - 1u, ((2u * px + 1u) * width) / (2u * previewWidth));
        tracer.backend.rng.state = seedPreview(px, py, previewWidth, frame.settings.w);
#if PRISM_FEATURE_SAMPLING_OPTIONS
        const Sampler previewSampler = {0u, tracer.backend.rng.state, 0u, kSobolGroups};
#else
        const Sampler previewSampler = {0u, tracer.backend.rng.state, 0u};
#endif
        tracer.path.sampler = previewSampler;
    } else {
        // Image mode with work.y listed pixels traces several samples of each in
        // parallel: thread t takes sample counts.z + t / work.y of pixel t % work.y
        // and writes its own output slots, which the host adds up.
        replicated = mode == kModeImage && frame.work.y != 0u;
        const uint replica = replicated ? thread / frame.work.y : 0u;
        pixel = gpu_pixel(replicated ? thread % frame.work.y : thread);
        x = pixel % width;
        y = pixel / width;
        if (mode == kModePrimary) {
            gpu_store_primary_hit(pixel, width * height,
                                  tracer.backend.intersect(pixelCenterRay(camera, x, y, width, height)).surface);
            return;
        }
        sampleIndex = frame.counts.z + replica;
        // The sampler's sequence is indexed by the sample number, scrambled per pixel.
        const Sampler sampler = {sampleIndex,
                                 mode == kModeImage ? seedImage(x, y, width, frame.settings.w)
                                                    : seedPass(x, y, width, frame.settings.w),
#if PRISM_FEATURE_SAMPLING_OPTIONS
                                 0u, kSobolGroups};
#else
                                 0u};
#endif
        tracer.path.sampler = sampler;
        if ((flags & kFrameSeedRng) != 0u)
            tracer.backend.rng.state = mode == kModeImage ? seedImage(x, y, width, frame.settings.w)
                                                          : seedPass(x, y, width, frame.settings.w);
        else if (replicated)
            tracer.backend.rng.state = hashCombine(sampler.seed, hashUint(sampleIndex));
        else
            tracer.backend.rng.state = gpu_load_rng(pixel);
    }
#if defined(PRISM_TEXTURE_STREAMING) && PRISM_FEATURE_TEXTURE_FEEDBACK
    // Texture feedback: one pixel of each stride x stride block records the
    // levels its lookups ask for; the phase moves it from pass to pass.
    if ((flags & kFrameTextureFeedback) != 0u) {
        const uint s = max(frame.streaming.w, 1u);
        g_prism_feedback = (x % s) + (y % s) * s == frame.streaming.z % (s * s) ? 1u : 0u;
    }
#endif
    // Image mode without listed pixels may trace work.w consecutive samples of
    // the thread's pixel (the host's sample batch): each is accumulated as its
    // own dispatch would, in sample order, and the white-noise state carries
    // from one to the next as it does through the RNG buffer, so the sums are
    // bit-identical to one dispatch per sample. A thread whose path ends early
    // starts its next sample instead of idling until its warp finishes.
    // (PRISM_SAMPLE_BATCHES: the Vulkan compute kernel; elsewhere one sample.)
#ifdef PRISM_SAMPLE_BATCHES
    const uint batch = (!preview && !replicated && mode == kModeImage && frame.counts.y == 0u)
        ? max(frame.work.w & 0x7fffffffu, 1u) : 1u;
    [loop] for (uint batchSample = 0u; batchSample < batch; ++batchSample) {
    if (batchSample > 0u) {
        // Same pixel seed (and Sobol group count): a fresh sample number and group.
        tracer.path.sampler.index = sampleIndex + batchSample;
        tracer.path.sampler.dimension = 0u;
    }
#endif
    SampleResult result;
    if (!preview && frame.counts.y != 0u) {
        result.color = debugView(tracer, camera, x, y, width, height, frame.counts.y);
        result.coverage = 1.0f;
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
        result.through = (float3)0.0f;
#endif
#if PRISM_LIGHT_AOVS
        result.aovs.albedo = (float3)0.0f;
        result.aovs.diffuse = (float3)0.0f;
        result.aovs.specular = (float3)0.0f;
        result.aovs.emission = (float3)0.0f;
        result.aovs.normal = (float3)0.0f;
#endif
    } else {
        PRISM_COST_BEGIN_SAMPLE(costSample);
#if PRISM_FEATURE_VOLUMES
        gpu_volume_begin_path();
#endif
        result = tracer.renderSample(camera, x, y, width, height, settings);
#if PRISM_FEATURE_VOLUMES
        gpu_volume_end_path();
#endif
        PRISM_COST_END_SAMPLE(costSample);
    }
    PRISM_COST_STORE(!preview && mode == kModeImage && frame.counts.y == 0u, pixel);
#if PRISM_LIGHT_AOVS
    // Denoising without light AOV outputs stores only its guides. Read from
    // the frame here, after the path, so it adds no state live across it.
    const bool guides = (gpu_frame().settings.z & kFrameGuidesOnly) != 0u;
#endif
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
    const bool through = (gpu_frame().settings.z & kFrameTransparentBackground) != 0u;
#if PRISM_LIGHT_AOVS
    const uint aovEntries = guides ? 2u : 4u;
#else
    const uint aovEntries = 0u;
#endif
#endif
    if (replicated) {
        gpu_store_output(2u * thread, float4(result.color, result.coverage));
#if PRISM_FEATURE_SHADOW_CATCHER || PRISM_FEATURE_TRANSPARENT_BACKGROUND
        gpu_store_output(2u * thread + 1u, (sampleIndex & 1u) == 0u ? float4(result.color, result.coverage) : (float4)0.0f);
#else
        gpu_store_output(2u * thread + 1u, (sampleIndex & 1u) == 0u ? float4(result.color, 0.0f) : (float4)0.0f);
#endif
#if PRISM_LIGHT_AOVS
        gpu_store_aovs(2u * frame.work.x, thread, frame.work.x, result.aovs, guides);
#endif
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
        if (through) gpu_store_output((2u + aovEntries) * frame.work.x + thread, float4(result.through, 0.0f));
#endif
        return;
    }
    if (preview) gpu_store_output(thread, float4(result.color, result.coverage));
#if PRISM_LIGHT_AOVS
    if (preview) gpu_store_aovs(frame.size.z * frame.size.w, thread, frame.size.z * frame.size.w, result.aovs, guides);
#endif
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
    if (preview && through)
        gpu_store_output((1u + aovEntries) * frame.size.z * frame.size.w + thread, float4(result.through, 0.0f));
#endif
    if ((preview || mode == kModePass) && (flags & kFramePrimaryHits) != 0u)
        gpu_store_primary_hit(preview ? thread : pixel, preview ? frame.size.z * frame.size.w : width * height,
                              tracer.backend.intersect(pixelCenterRay(camera, x, y, width, height)).surface);
    if (preview) return;
#ifdef PRISM_SAMPLE_BATCHES
    if (batchSample + 1u == batch) gpu_store_rng(pixel, tracer.backend.rng.state);
    if (mode == kModeImage) gpu_accumulate(pixel, result.color, result.coverage, ((frame.counts.z + batchSample) & 1u) == 0u);
#else
    gpu_store_rng(pixel, tracer.backend.rng.state);
    if (mode == kModeImage) gpu_accumulate(pixel, result.color, result.coverage, (frame.counts.z & 1u) == 0u);
#endif
    else gpu_store_output(pixel, float4(result.color, result.coverage));
#if PRISM_LIGHT_AOVS
    if (mode == kModeImage) gpu_accumulate_aovs(2u * width * height, pixel, width * height, result.aovs, guides);
    else gpu_store_aovs(width * height, pixel, width * height, result.aovs, guides);
#endif
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
    if (through && mode == kModeImage)
        gpu_accumulate_through((2u + aovEntries) * width * height + pixel, result.through);
    else if (through)
        gpu_store_output((1u + aovEntries) * width * height + pixel, float4(result.through, 0.0f));
#endif
#ifdef PRISM_SAMPLE_BATCHES
    }
#endif
}

// Persistent image dispatches (PRISM_PERSISTENT_THREADS; work.w bit 31 set
// by the host, which launches fewer threads): each thread takes the next
// pixel from a counter until none are left, so a lane whose paths end early
// starts another pixel instead of idling until its warp finishes. Each pixel
// is still traced by one thread, its samples in order: the same sums.
#ifdef PRISM_PERSISTENT_THREADS
#ifdef PRISM_CALL_MATERIALS
bool persistentDispatch() { return (gpu_frame().work.w & 0x80000000u) != 0u; }

void renderThreads(uint thread)
{
    // Nothing is kept live from one iteration to the next: the item is taken
    // at the top and the dispatch's flag read again from the frame. Keeping
    // the flag or the next item live across renderThread, the NVIDIA Linux
    // driver's raygen shader lost values live across the material calls, and
    // most pixels returned without accumulating.
    [loop] for (;;) {
        const uint item = persistentDispatch() ? gpu_next_item() : thread;
        if (item >= gpu_frame().work.x) break;
        renderThread(item);
        if (!persistentDispatch()) break;
    }
}
#else
// The compute kernel makes no calls; this form compiles to faster code there.
void renderThreads(uint thread)
{
    const bool persistent = (gpu_frame().work.w & 0x80000000u) != 0u;
    uint item = persistent ? gpu_next_item() : thread;
    [loop] while (item < gpu_frame().work.x) {
        renderThread(item);
        if (!persistent) break;
        item = gpu_next_item();
    }
}
#endif
#endif

// Dispatches of scenes with volumes run in ranges of threads, one submission
// each (frame.dispatch: y the first thread, z the end).
#if PRISM_FEATURE_VOLUMES
#define PRISM_RANGE_FIRST + gpu_frame().dispatch.y
#define PRISM_RANGE_END(thread) if (thread >= gpu_frame().dispatch.z) return;
#else
#define PRISM_RANGE_FIRST
#define PRISM_RANGE_END(thread)
#endif

#if defined(PRISM_CALL_MATERIALS) && !defined(PRISM_MATERIAL_FUNCTIONS)
[shader("raygeneration")]
void raygen()
{
    // Launches wider than the device allows continue in further rows; the
    // indices past the thread count (work.x) return.
    const uint thread = DispatchRaysIndex().x + DispatchRaysIndex().y * DispatchRaysDimensions().x PRISM_RANGE_FIRST;
    PRISM_RANGE_END(thread)
#ifdef PRISM_PERSISTENT_THREADS
    renderThreads(thread);
#else
    renderThread(thread);
#endif
}
#else
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    // Dispatches with more groups than the device allows in x continue in
    // further rows of dispatch.x threads; the indices past the thread count
    // (work.x) return.
    const uint thread = id.x + id.y * gpu_frame().dispatch.x PRISM_RANGE_FIRST;
    PRISM_RANGE_END(thread)
#ifdef PRISM_PERSISTENT_THREADS
    renderThreads(thread);
#else
    renderThread(thread);
#endif
}
#endif
