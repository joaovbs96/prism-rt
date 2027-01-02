#pragma once

// The built-in defaults of every front end (docs/sdk.md, "Defaults"): the
// command line, the Hydra delegate, the C++ API (RenderSettings,
// SessionOptions, SceneOptions, RendererOptions) and the Python package all
// start from these values. Where an environment variable exists the
// precedence is the same everywhere: an explicit setting, then the
// environment variable (the FromEnvironment() functions; Python's
// Renderer(env=True)), then this default. Standard library types only.

namespace prism::defaults {

// Sampling. With adaptive sampling the samples per pixel are the per-pixel
// maximum; a pixel stops once its error estimate is below the threshold
// (checked from kAdaptiveMinSamples on; docs/hydra_settings.md, "Adaptive sampling and time limit").
inline constexpr int kSamplesPerPixel = 2048;
inline constexpr float kAdaptiveThreshold = 0.01f;
inline constexpr int kAdaptiveMinSamples = 64;
// Render time limit in seconds; 0 renders until the samples or the
// threshold stop it.
inline constexpr double kTimeLimitSeconds = 0.0;
inline constexpr int kMaxDepth = 32;
inline constexpr int kRouletteDepth = 4;
// Scattering events in volumes per path (density grids, not the media of
// surfaces).
inline constexpr int kMaxVolumeDepth = 1024;
inline constexpr unsigned kSeed = 0;
// Radiance clamps (0: off, the default for all three; docs/hydra_settings.md,
// "Clamps"). Light that reaches the camera after two or more scattering
// events (indirect) and light seen directly or reaching the first hit
// (direct) is scaled down per contribution so that its brightest channel is
// at most these; the sample clamp limits the whole camera sample the same
// way. A clamp trades energy (bias) for fewer fireflies.
inline constexpr float kIndirectClamp = 0.0f;
inline constexpr float kDirectClamp = 0.0f;
inline constexpr float kSampleClamp = 0.0f;
// Exposure in stops.
inline constexpr float kExposure = 0.0f;
// Camera rays through the pixel centre (PRISM_PIXEL_CENTERS).
inline constexpr bool kPixelCenters = false;
// The pixel filter (PRISM_PIXEL_FILTER).
inline constexpr const char* kPixelFilter = "blackmanHarris";

// The image size of front ends that own it (the CLI, the C++ and Python
// sessions; Hydra hosts size their own viewports).
inline constexpr unsigned kWidth = 1280;
inline constexpr unsigned kHeight = 720;

// Colour (docs/color_management.md). The working space, an OpenColorIO
// colour space name or alias: linear Rec.709 (the space USD and MaterialX
// author untagged colours and lights in). Linear outputs (EXR files, the
// C++ and Python images, Hydra AOVs) are in the working space unless an
// output space is set; 8-bit files go through the configuration's display
// and view.
inline constexpr const char* kWorkingSpace = "lin_rec709";
// What colours authored without a colour space are read as
// (PRISM_UNTAGGED_COLORS): lin_rec709 or working.
inline constexpr const char* kUntaggedColors = "lin_rec709";
// How the lengths and coefficients of media are read (PRISM_MEDIA_UNITS;
// docs/site/media_units.md): "scene" (scene units, no conversion) or "auto" (each
// value in its specification's unit, converted with the scene's metres per
// unit).
inline constexpr const char* kMediaUnits = "scene";

// A scene with no lights, emissive geometry or environment is lit by USD's
// default dome (the CLI, C++ and Python; Hydra hosts decide themselves); its
// texture is hdx's StinsonBeach.hdr when USD is present, else PrismRT's own
// (resources/default_dome; prism::DefaultDomeTexture).
inline constexpr bool kDefaultDome = true;

// Light sampling (NeeSettings, prism:paths:*). Emissive analytic spheres are
// sampled as lights (emissiveSphereNee), and a dome is sampled at every
// vertex where one other light is chosen (separateDome). Both leave the
// converged image as it is; a scene without such spheres, or without a dome
// beside other lights, renders as with them off.
inline constexpr bool kEmissiveSphereNee = true;
inline constexpr bool kSeparateDome = true;

// Denoising: the Hydra delegate's viewport (prism:denoise:enabled) shows the
// colour denoised; final renders (the CLI, prism_hydra_render, the C++ and
// Python sessions) stay raw unless denoising is asked for.
inline constexpr bool kViewportDenoise = true;
inline constexpr bool kFinalDenoise = false;
// Motion blur renders over an open shutter (the camera's, or an explicit
// one) at a numeric time.
inline constexpr bool kMotionBlur = true;

// Mesh conversion (PRISM_SUBDIVISION_LEVEL and the others below).
inline constexpr int kSubdivisionLevel = 2;
inline constexpr int kSubdivisionMaxFaces = 1 << 16;
inline constexpr int kSubdivisionBudgetFaces = 24 << 20;
inline constexpr int kDisplacementLevel = 4;
inline constexpr int kDisplacementMaxFaces = 1 << 18;
// The width of curves without widths, in scene units (PRISM_DEFAULT_CURVE_WIDTH).
inline constexpr double kDefaultCurveWidth = 1.0;
// How finely cubic curves are divided for tracing (PRISM_CURVE_ACCELERATION,
// prism:geometry:curveAcceleration; compact, balanced, fast; curve_acceleration.h).
inline constexpr const char* kCurveAcceleration = "balanced";

// The most texels on a texture's larger side (PRISM_TEXTURE_SIZE_LIMIT,
// prism:materials:textureSizeLimit; 0: no limit).
inline constexpr int kTextureSizeLimit = 0;

// GPU textures: the budget in MiB (0: automatic, PRISM_GPU_TEXTURE_BUDGET_MIB)
// and the bits per component of 8-bit mip-mapped images (8 or 16,
// PRISM_GPU_TEXTURE_PRECISION).
inline constexpr int kGpuTextureBudgetMiB = 0;
inline constexpr int kGpuTexturePrecision = 8;
inline constexpr bool kTextureStreaming = true;
// GPU texture filtering (hardware or reference; PRISM_GPU_TEXTURE_FILTER).
inline constexpr const char* kGpuTextureFilter = "hardware";

// The working memory of Open Image Denoise's filters in MiB (0: no limit;
// PRISM_DENOISE_MEMORY_BUDGET_MIB, prism:denoise:memoryBudgetMiB).
inline constexpr int kDenoiseMemoryBudgetMiB = 1024;

// The CPU device's passes leave this many hardware threads to the host and
// the render loop (PRISM_CPU_RESERVED_THREADS, prism:device:cpuReservedThreads).
inline constexpr int kCpuReservedThreads = 2;

// The CPU device's BVH build quality (PRISM_BVH_QUALITY,
// prism:geometry:bvhQuality; auto, low, medium, high; bvh_quality.h). Auto is
// high for static geometry in the final-render front ends and medium in the
// Hydra delegate and for deforming meshes.
inline constexpr const char* kBvhQuality = "auto";

// Materials.
inline constexpr bool kSssFallback = false;               // PRISM_SSS_FALLBACK
inline constexpr const char* kMaterialxRepairs = "all";   // PRISM_MATERIALX_REPAIRS
// Material compilation (PRISM_MDL_COMPILE_MODE, prism:materials:compileMode):
// "auto" folds the class parameters no material of a batch rebinds; "class"
// keeps them runtime arguments; "shared" compiles one program per MDL class,
// folding what its materials agree on.
inline constexpr const char* kCompileMode = "auto";
// The BSDF data tables of the MDL runtime are filtered as the MDL SDK's
// runtime filters them (smootherstep weights across the angle and roughness
// axes; PRISM_DF_TABLE_FILTER=sdk), not trilinearly
// (PRISM_DF_TABLE_FILTER=trilinear).
inline constexpr bool kDfTableSdkFilter = true;

// Persistent caches (docs/caches.md, docs/cache_internals.md). The files
// fall into two pools with budgets of their own, so that neither evicts the
// other: the scene pool (prepared textures, their GPU copies, published
// material sources and their digest records) and the installation pool
// (SPIR-V, pipeline caches, Metal caches, GPU programs, link units, generated
// MDL). A budget counts only files no running PrismRT process uses; running
// processes are never limited by it. The default budgets and the free-space
// floor scale with the total size of the cache's volume (not its free space,
// which the cache itself uses up): VolumeScaledGiB(volume, cap, share,
// minimum). An explicit value replaces the formula. Every value here is
// process-wide: the first renderer's.
//
// Scene pool budget (PRISM_DISK_CACHE_GB): min(16 GiB, 5% of the volume), at
// least 4 GiB.
inline constexpr double kCacheBudgetMaxGiB = 16.0;
inline constexpr double kCacheBudgetVolumeShare = 0.05;
inline constexpr double kCacheBudgetMinGiB = 4.0;
// Installation pool budget (PRISM_SHADER_CACHE_GB): min(8 GiB, 2.5% of the
// volume), at least 2 GiB.
inline constexpr double kShaderCacheBudgetMaxGiB = 8.0;
inline constexpr double kShaderCacheBudgetVolumeShare = 0.025;
inline constexpr double kShaderCacheBudgetMinGiB = 2.0;
// Files no running process uses and unused for this many days are removed by
// every trim, within budget or not (PRISM_CACHE_MAX_AGE_DAYS,
// PRISM_SHADER_CACHE_MAX_AGE_DAYS; 0: no age limit).
inline constexpr int kCacheMaxAgeDays = 30;
inline constexpr int kShaderCacheMaxAgeDays = 60;
// Budget eviction skips files used within this many hours, so that running
// the same over-budget scene again soon does not prepare its files again
// (PRISM_CACHE_RECENT_USE_HOURS; 0: no grace). Age expiry and the free-space
// floor ignore it.
inline constexpr int kCacheRecentUseHours = 24;
// Bytes one process may write into the scene pool before further entries are
// kept only until it exits (PRISM_SESSION_CACHE_GB; 0: no cap, the default).
// Cache hits and installation pool writes do not count.
inline constexpr double kSessionCacheGiB = 0.0;
// Free space the caches leave on their volume (PRISM_CACHE_MIN_FREE_GB):
// min(10 GiB, 10% of the volume), at least 2 GiB. Before a write would cross
// it, unused cache files go first; when none are left, optional entries
// (GPU copies, shaders, pipeline caches, GPU programs) are no longer written.
inline constexpr double kCacheMinFreeMaxGiB = 10.0;
inline constexpr double kCacheMinFreeVolumeShare = 0.10;
inline constexpr double kCacheMinFreeMinGiB = 2.0;
// Below this much free space even required cache writes fail cleanly.
inline constexpr double kCacheHardMinFreeGiB = 1.0;
// Pipeline caches of a driver no device of this cache has used for this many
// days are removed by every trim.
inline constexpr int kDriverTagUnseenDays = 7;

// min(cap, share * volume), at least `minimum`; an unknown volume size (0)
// gives the cap.
inline constexpr double VolumeScaledGiB(double volumeGiB, double cap, double share, double minimum)
{
    if (!(volumeGiB > 0.0)) return cap;
    const double scaled = share * volumeGiB < cap ? share * volumeGiB : cap;
    return scaled > minimum ? scaled : minimum;
}

} // namespace prism::defaults
