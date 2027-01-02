#pragma once

// The built-in defaults (defaults.h) with the PRISM_* environment variables
// every front end reads applied, read once per process. SceneOptions,
// SessionOptions and RenderSettings start from these values, so a field the
// caller assigns always wins, even when it assigns the built-in default: an
// explicit setting, then the variable, then the default. Their BuiltIn()
// functions give the built-in defaults alone (hosts that must not depend on
// the process environment). Standard library types only.

#include "bvh_quality.h"
#include "curve_acceleration.h"
#include "export.h"
#include "settings.h"
#include "shared_tangents.h"

#include <cstdint>

namespace prism {

struct EnvironmentDefaultValues {
    int subdivisionLevel = 0;              // PRISM_SUBDIVISION_LEVEL
    uint64_t subdivisionMaxFaces = 0;      // PRISM_SUBDIVISION_MAX_FACES
    uint64_t subdivisionBudgetFaces = 0;   // PRISM_SUBDIVISION_BUDGET_FACES
    int displacementLevel = 0;             // PRISM_DISPLACEMENT_LEVEL
    uint64_t displacementMaxFaces = 0;     // PRISM_DISPLACEMENT_MAX_FACES
    SharedTangents sharedTangents = SharedTangents::Auto;  // PRISM_SHARED_TANGENTS
    BvhQuality bvhQuality = BvhQuality::Auto;  // PRISM_BVH_QUALITY
    MneeMode mnee = MneeMode::Auto;        // PRISM_MNEE
    CausticPassMode causticPass = CausticPassMode::Off;  // PRISM_CAUSTIC_PASS
    bool pixelCenters = false;             // PRISM_PIXEL_CENTERS
    PixelFilter pixelFilter = PixelFilter::BlackmanHarris;  // PRISM_PIXEL_FILTER
    int gpuTextureBudgetMiB = 0;           // PRISM_GPU_TEXTURE_BUDGET_MIB
    int gpuTexturePrecision = 8;           // PRISM_GPU_TEXTURE_PRECISION
    GpuTextureFilter gpuTextureFilter = GpuTextureFilter::Hardware;  // PRISM_GPU_TEXTURE_FILTER
    DevicePreference device = DevicePreference::Auto;  // PRISM_DEVICE
    bool textureStreaming = true;          // PRISM_GPU_TEXTURE_STREAMING
    CpuWorkerPriority cpuWorkerPriority = CpuWorkerPriority::Normal;  // PRISM_CPU_WORKER_PRIORITY
    int cpuReservedThreads = 2;            // PRISM_CPU_RESERVED_THREADS
    bool keepPassScratch = false;          // PRISM_KEEP_PASS_SCRATCH
    double defaultCurveWidth = 1.0;        // PRISM_DEFAULT_CURVE_WIDTH
    CurveAcceleration curveAcceleration = CurveAcceleration::Balanced;  // PRISM_CURVE_ACCELERATION
    int denoiseMemoryBudgetMiB = 1024;     // PRISM_DENOISE_MEMORY_BUDGET_MIB
    int textureSizeLimit = 0;              // PRISM_TEXTURE_SIZE_LIMIT
};

PRISM_API EnvironmentDefaultValues const& EnvironmentDefaults();

} // namespace prism
