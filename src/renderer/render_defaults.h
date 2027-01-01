#pragma once

// Default render settings shared by the front ends: the Hydra delegate's
// prism:* render settings (usdview), prism_hydra_render, the standalone CLI
// and the C++ and Python API. The values are the public ones
// (include/prism/defaults.h); this header adds the environment variables.
// See docs/hydra_settings.md, "Render settings".

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include <prism/defaults.h>
#include <prism/options.h>
#include <prism/settings.h>
#include <prism/backdrop.h>
#include <prism/bvh_quality.h>
#include <prism/curve_acceleration.h>
#include <prism/shared_tangents.h>

#include "color/untagged_color.h"
#include "material/materialx/media_units.h"
#include "core/denoise_memory_limit.h"
#include "core/df_table_filter.h"
#include "core/environment_variables.h"

namespace prism::defaults {

// defaults.h's pixel filter, by its name.
inline constexpr PixelFilter kBuiltInPixelFilter =
    std::string_view(kPixelFilter) == "box" ? PixelFilter::Box : PixelFilter::BlackmanHarris;

// Settings that also have an environment variable. Precedence: command-line
// flag > RenderSettings prism:* > environment variable > built-in default.
struct EnvironmentSettings {
    int subdivisionLevel = kSubdivisionLevel;            // PRISM_SUBDIVISION_LEVEL, 0-6
    int subdivisionMaxFaces = kSubdivisionMaxFaces;      // PRISM_SUBDIVISION_MAX_FACES
    int displacementLevel = kDisplacementLevel;          // PRISM_DISPLACEMENT_LEVEL, 0-6
    int displacementMaxFaces = kDisplacementMaxFaces;    // PRISM_DISPLACEMENT_MAX_FACES
    double defaultCurveWidth = kDefaultCurveWidth;       // PRISM_DEFAULT_CURVE_WIDTH, > 0
    CurveAcceleration curveAcceleration = CurveAcceleration::Balanced;  // PRISM_CURVE_ACCELERATION: compact, balanced, fast
    int subdivisionBudgetFaces = kSubdivisionBudgetFaces;  // PRISM_SUBDIVISION_BUDGET_FACES
    int gpuTextureBudgetMiB = kGpuTextureBudgetMiB;      // PRISM_GPU_TEXTURE_BUDGET_MIB; 0: automatic
    int gpuTexturePrecision = kGpuTexturePrecision;      // PRISM_GPU_TEXTURE_PRECISION: 8 or 16
    GpuTextureFilter gpuTextureFilter = GpuTextureFilter::Hardware;  // PRISM_GPU_TEXTURE_FILTER: hardware, reference
    bool sssFallback = kSssFallback;                     // PRISM_SSS_FALLBACK
    std::string materialxRepairs = kMaterialxRepairs;    // PRISM_MATERIALX_REPAIRS: all, none, -name,+name (PRISM_LAYER_SPLIT=0 adds -layer-split)
    // PRISM_MDL_COMPILE_MODE: auto, class, shared
    MaterialOptions::CompileMode compileMode = MaterialOptions::CompileMode::Auto;
    // PRISM_DF_TABLE_FILTER: sdk (the MDL SDK's filtering), trilinear
    bool dfTableSdkFilter = kDfTableSdkFilter;
    // PRISM_UNTAGGED_COLORS: lin_rec709, working (color/untagged_color.h)
    color::UntaggedColorPolicy untaggedColors = color::kDefaultUntaggedColorPolicy;
    // PRISM_MEDIA_UNITS: scene, auto (material/materialx/media_units.h)
    materials::MediaUnits mediaUnits = materials::kDefaultMediaUnits;
    bool pixelCenters = kPixelCenters;                   // PRISM_PIXEL_CENTERS
    PixelFilter pixelFilter = kBuiltInPixelFilter;       // PRISM_PIXEL_FILTER: blackmanHarris, box
    bool textureStreaming = kTextureStreaming;           // PRISM_GPU_TEXTURE_STREAMING (0: off)
    SharedTangents sharedTangents = SharedTangents::Auto;  // PRISM_SHARED_TANGENTS: off, auto, on
    BvhQuality bvhQuality = BvhQuality::Auto;              // PRISM_BVH_QUALITY: auto, low, medium, high
    MneeMode mnee = MneeMode::Auto;                        // PRISM_MNEE: off, auto, on
    CausticPassMode causticPass = CausticPassMode::Off;    // PRISM_CAUSTIC_PASS: off, auto, on
    BackdropStyle backdrop = BackdropStyle::None;          // PRISM_BACKDROP: none, light, dark
    // PRISM_DEVICE: auto, cpu, vulkan, metal (an unknown name keeps auto).
    DevicePreference device = DevicePreference::Auto;
    // PRISM_CPU_WORKER_PRIORITY: normal, below.
    CpuWorkerPriority cpuWorkerPriority = CpuWorkerPriority::Normal;
    // PRISM_CPU_RESERVED_THREADS: hardware threads a CPU pass leaves free.
    int cpuReservedThreads = kCpuReservedThreads;
    bool cpuReservedThreadsSet = false; // the variable is set, if only to the default
    // PRISM_KEEP_PASS_SCRATCH (0 or 1); -1 when unset: the front end's own
    // default (on in interactive Hydra hosts).
    int keepPassScratch = -1;
    // PRISM_PREVIEW_HOLD_MS, 0-2000; -1 when unset (prism:preview:holdMs).
    int previewHoldMs = -1;
    int denoiseMemoryBudgetMiB = kDenoiseMemoryBudgetMiB;  // PRISM_DENOISE_MEMORY_BUDGET_MIB; 0: no limit
    int textureSizeLimit = kTextureSizeLimit;            // PRISM_TEXTURE_SIZE_LIMIT, in texels; 0: no limit
    // PRISM_VIEWPORT_TEXTURE_SIZE_LIMIT (the Hydra delegate's interactive hosts); 0: textureSizeLimit's.
    int viewportTextureSizeLimit = 0;
};

// Hardware threads a CPU pass leaves free at most (prism:device:cpuReservedThreads).
inline constexpr int kMaxCpuReservedThreads = 1024;
inline int ClampCpuReservedThreads(long long threads)
{
    return int(std::clamp(threads, 0ll, (long long)kMaxCpuReservedThreads));
}

// "auto", "class" or "shared" (PRISM_MDL_COMPILE_MODE, prism:materials:compileMode);
// false for another name.
inline bool ParseCompileMode(std::string_view text, MaterialOptions::CompileMode* out)
{
    if (text == "auto") *out = MaterialOptions::CompileMode::Auto;
    else if (text == "class") *out = MaterialOptions::CompileMode::Class;
    else if (text == "shared") *out = MaterialOptions::CompileMode::Shared;
    else return false;
    return true;
}

inline const char* CompileModeName(MaterialOptions::CompileMode mode)
{
    return mode == MaterialOptions::CompileMode::Class    ? "class"
           : mode == MaterialOptions::CompileMode::Shared ? "shared"
                                                          : "auto";
}

// "auto", "cpu", "vulkan" or "metal" (any case); false for another name.
inline bool ParseDevicePreference(std::string_view text, DevicePreference* out)
{
    std::string lower(text);
    for (char& c : lower) c = char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    if (lower == "auto") *out = DevicePreference::Auto;
    else if (lower == "cpu") *out = DevicePreference::Cpu;
    else if (lower == "vulkan") *out = DevicePreference::Vulkan;
    else if (lower == "metal") *out = DevicePreference::Metal;
    else return false;
    return true;
}

// "hardware" or "reference" (PRISM_GPU_TEXTURE_FILTER, prism:materials:gpuTextureFilter,
// --gpu-texture-filter); false for another name.
inline bool ParseGpuTextureFilter(std::string_view text, GpuTextureFilter* out)
{
    if (text == "hardware") *out = GpuTextureFilter::Hardware;
    else if (text == "reference") *out = GpuTextureFilter::Reference;
    else return false;
    return true;
}

inline const char* GpuTextureFilterName(GpuTextureFilter filter)
{
    return filter == GpuTextureFilter::Reference ? "reference" : "hardware";
}

// "blackmanHarris" or "box" (PRISM_PIXEL_FILTER, prism:sampling:pixelFilter,
// --pixel-filter); false for another name.
inline bool ParsePixelFilter(std::string_view text, PixelFilter* out)
{
    if (text == "blackmanHarris") *out = PixelFilter::BlackmanHarris;
    else if (text == "box") *out = PixelFilter::Box;
    else return false;
    return true;
}

inline const char* PixelFilterName(PixelFilter filter)
{
    return filter == PixelFilter::Box ? "box" : "blackmanHarris";
}

inline constexpr int kMaxSubdivisionLevel = 6;
// The smallest explicit GPU texture budget.
inline constexpr int kMinGpuTextureBudgetMiB = 64;
// Bits per component of the GPU images that have mip levels and whose texels
// are all k/255 or 8-bit sRGB codes (prism:materials:gpuTexturePrecision): 8
// stores them in 8 bits (UNORM or the sRGB format), which rounds their filtered
// levels to a code; 16 takes twice the memory: k/255 images in 16-bit UNORM,
// whose levels are exact to 1/65535, and the decoded sRGB codes as half floats.
inline bool ValidGpuTexturePrecision(long long bits) { return bits == 8 || bits == 16; }

inline int ClampSubdivisionLevel(int level) { return std::clamp(level, 0, kMaxSubdivisionLevel); }
// Curve widths are positive and finite.
inline bool ValidCurveWidth(double width) { return width > 0.0 && width < 1.0e30; }
// Face limits are at least one face.
inline int ClampFaces(long long faces) { return int(std::clamp(faces, 1ll, (long long)INT_MAX)); }
// 0 is automatic (45% of device memory); explicit budgets are at least 64 MiB.
inline int ClampGpuTextureBudgetMiB(long long mib)
{
    return mib <= 0 ? 0 : int(std::clamp(mib, (long long)kMinGpuTextureBudgetMiB, (long long)INT_MAX));
}

// The larger side of a texture in texels; 0 is no limit.
inline int ClampTextureSizeLimit(long long texels) { return int(std::clamp(texels, 0ll, (long long)INT_MAX)); }

// The built-in defaults with the environment variables applied, read once.
inline EnvironmentSettings const& FromEnvironment()
{
    static const EnvironmentSettings settings = [] {
        environment::WarnUnsupportedOverrides();
        EnvironmentSettings result;
        auto text = [](const char* name) -> const char* {
            const char* value = std::getenv(name);
            return value && *value ? value : nullptr;
        };
        if (const char* v = text("PRISM_SUBDIVISION_LEVEL")) result.subdivisionLevel = ClampSubdivisionLevel(std::atoi(v));
        if (const char* v = text("PRISM_SUBDIVISION_MAX_FACES")) result.subdivisionMaxFaces = ClampFaces(std::atoll(v));
        if (const char* v = text("PRISM_DISPLACEMENT_LEVEL")) result.displacementLevel = ClampSubdivisionLevel(std::atoi(v));
        if (const char* v = text("PRISM_DISPLACEMENT_MAX_FACES")) result.displacementMaxFaces = ClampFaces(std::atoll(v));
        if (const char* v = text("PRISM_DEFAULT_CURVE_WIDTH")) {
            if (ValidCurveWidth(std::atof(v))) result.defaultCurveWidth = std::atof(v);
            else std::fprintf(stderr, "PrismRT: PRISM_DEFAULT_CURVE_WIDTH must be a positive width; using %g\n",
                              kDefaultCurveWidth);
        }
        if (const char* v = text("PRISM_CURVE_ACCELERATION"); v && !ParseCurveAcceleration(v, &result.curveAcceleration))
            std::fprintf(stderr, "PrismRT: PRISM_CURVE_ACCELERATION must be compact, balanced or fast; using %s\n",
                         CurveAccelerationName(result.curveAcceleration));
        if (const char* v = text("PRISM_SUBDIVISION_BUDGET_FACES")) result.subdivisionBudgetFaces = ClampFaces(std::atoll(v));
        if (const char* v = text("PRISM_GPU_TEXTURE_BUDGET_MIB")) result.gpuTextureBudgetMiB = ClampGpuTextureBudgetMiB(std::atoll(v));
        if (const char* v = text("PRISM_GPU_TEXTURE_PRECISION")) {
            if (ValidGpuTexturePrecision(std::atoll(v))) result.gpuTexturePrecision = int(std::atoll(v));
            else std::fprintf(stderr, "PrismRT: PRISM_GPU_TEXTURE_PRECISION must be 8 or 16; using 8\n");
        }
        if (const char* v = text("PRISM_GPU_TEXTURE_FILTER"); v && !ParseGpuTextureFilter(v, &result.gpuTextureFilter))
            std::fprintf(stderr, "PrismRT: PRISM_GPU_TEXTURE_FILTER must be hardware or reference; using %s\n",
                         kGpuTextureFilter);
        if (const char* v = text("PRISM_SSS_FALLBACK")) result.sssFallback = std::string_view(v) != "0";
        // Parsed (and unknown names reported) by the renderer.
        if (const char* v = text("PRISM_MATERIALX_REPAIRS")) result.materialxRepairs = v;
        // PRISM_LAYER_SPLIT=0: without the layer-split repair (on by default), 1: with it.
        if (const char* v = text("PRISM_LAYER_SPLIT"))
            result.materialxRepairs += std::string_view(v) == "0" ? ",-layer-split" : ",+layer-split";
        if (const char* v = text("PRISM_MDL_COMPILE_MODE"); v && !ParseCompileMode(v, &result.compileMode))
            std::fprintf(stderr, "PrismRT: PRISM_MDL_COMPILE_MODE must be auto, class or shared; using auto\n");
        result.dfTableSdkFilter = core::DfTableSdkFilter();
        if (const char* v = text("PRISM_UNTAGGED_COLORS"); v && !color::ParseUntaggedColorPolicy(v, &result.untaggedColors))
            std::fprintf(stderr, "PrismRT: PRISM_UNTAGGED_COLORS must be lin_rec709 or working; using %s\n",
                         color::UntaggedColorPolicyName(result.untaggedColors).data());
        if (const char* v = text("PRISM_MEDIA_UNITS"); v && !materials::ParseMediaUnits(v, &result.mediaUnits))
            std::fprintf(stderr, "PrismRT: PRISM_MEDIA_UNITS must be scene or auto; using %s\n",
                         materials::MediaUnitsName(result.mediaUnits).data());
        if (const char* v = text("PRISM_PIXEL_CENTERS")) result.pixelCenters = std::string_view(v) != "0";
        if (const char* v = text("PRISM_PIXEL_FILTER"); v && !ParsePixelFilter(v, &result.pixelFilter))
            std::fprintf(stderr, "PrismRT: PRISM_PIXEL_FILTER must be blackmanHarris or box; using %s\n", kPixelFilter);
        if (const char* v = text("PRISM_GPU_TEXTURE_STREAMING")) result.textureStreaming = std::string_view(v) != "0";
        if (const char* v = text("PRISM_SHARED_TANGENTS")) ParseSharedTangents(v, &result.sharedTangents);
        if (const char* v = text("PRISM_MNEE"); v && !ParseMneeMode(v, &result.mnee))
            std::fprintf(stderr, "PrismRT: PRISM_MNEE must be off, auto or on; using auto\n");
        if (const char* v = text("PRISM_CAUSTIC_PASS"); v && !ParseCausticPassMode(v, &result.causticPass))
            std::fprintf(stderr, "PrismRT: PRISM_CAUSTIC_PASS must be off, auto or on; using off\n");
        if (const char* v = text("PRISM_BVH_QUALITY"); v && !ParseBvhQuality(v, &result.bvhQuality))
            std::fprintf(stderr, "PrismRT: PRISM_BVH_QUALITY must be auto, low, medium or high; using %s\n",
                         BvhQualityName(result.bvhQuality));
        if (const char* v = text("PRISM_BACKDROP")) {
            const std::string_view name(v);
            if (name == "none") result.backdrop = BackdropStyle::None;
            else if (name == "light") result.backdrop = BackdropStyle::Light;
            else if (name == "dark") result.backdrop = BackdropStyle::Dark;
            else std::fprintf(stderr, "PrismRT: PRISM_BACKDROP must be none, light or dark; using none\n");
        }
        if (const char* v = text("PRISM_DEVICE"); v && !ParseDevicePreference(v, &result.device))
            std::fprintf(stderr, "PrismRT: PRISM_DEVICE must be auto, cpu, vulkan or metal; using auto\n");
        if (const char* v = text("PRISM_CPU_WORKER_PRIORITY"); v && !ParseCpuWorkerPriority(v, &result.cpuWorkerPriority))
            std::fprintf(stderr, "PrismRT: PRISM_CPU_WORKER_PRIORITY must be normal or below; using normal\n");
        if (const char* v = text("PRISM_CPU_RESERVED_THREADS")) {
            result.cpuReservedThreads = ClampCpuReservedThreads(std::atoll(v));
            result.cpuReservedThreadsSet = true;
        }
        if (const char* v = text("PRISM_KEEP_PASS_SCRATCH")) result.keepPassScratch = std::string_view(v) != "0";
        if (const char* v = text("PRISM_DENOISE_MEMORY_BUDGET_MIB")) {
            char* end = nullptr;
            const long long mib = std::strtoll(v, &end, 10);
            if (end != v && !*end && mib >= 0) result.denoiseMemoryBudgetMiB = ClampDenoiseMemoryBudgetMiB(mib);
            else std::fprintf(stderr, "PrismRT: PRISM_DENOISE_MEMORY_BUDGET_MIB must be 0 (no limit) or a number of MiB; using %d\n",
                              kDenoiseMemoryBudgetMiB);
        }
        const auto textureSizeLimit = [&](const char* name, int* limit) {
            const char* v = text(name);
            if (!v) return;
            char* end = nullptr;
            const long long texels = std::strtoll(v, &end, 10);
            if (end != v && !*end && texels >= 0) *limit = ClampTextureSizeLimit(texels);
            else std::fprintf(stderr, "PrismRT: %s must be 0 (no limit) or a number of texels; using %d\n", name, *limit);
        };
        textureSizeLimit("PRISM_TEXTURE_SIZE_LIMIT", &result.textureSizeLimit);
        textureSizeLimit("PRISM_VIEWPORT_TEXTURE_SIZE_LIMIT", &result.viewportTextureSizeLimit);
        if (const char* v = text("PRISM_PREVIEW_HOLD_MS")) result.previewHoldMs = int(std::clamp(std::atoll(v), 0ll, 2000ll));
        return result;
    }();
    return settings;
}

} // namespace prism::defaults
