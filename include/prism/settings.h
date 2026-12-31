#pragma once

// Small value types shared by render settings and the renderer's internals
// (docs/sdk.md): devices, texture filtering, light
// sampling and denoising. Standard library types only.

#include "defaults.h"
#include "export.h"

#include <string>
#include <string_view>

namespace prism {

enum class DeviceKind { Cpu, Vulkan, Metal };

// Auto prefers the platform's GPU device and falls back to the CPU device.
enum class DevicePreference { Auto, Cpu, Vulkan, Metal };

struct DeviceInfo {
    DeviceKind kind = DeviceKind::Cpu;
    std::string name;
    bool hardwareRayTracing = false;
    // The device renders motion blur (docs/motion_blur.md); without it a
    // moving scene renders the frame time's instant.
    bool motionBlur = false;
    // The device renders volumes. A GPU device without them leaves a scene
    // with volumes to the CPU device, or fails where it was asked for.
    bool volumes = false;
};

// How a camera's aperture is fitted to an image of another aspect ratio
// (UsdRenderSettings aspectRatioConformPolicy, named after its tokens).
enum class ConformPolicy {
    ExpandAperture,          // fit: the aperture grows to the image's aspect
    CropAperture,            // fill: the aperture shrinks
    AdjustApertureWidth,     // keep the vertical aperture
    AdjustApertureHeight,    // keep the horizontal aperture
    AdjustPixelAspectRatio,  // no change (the pixels stretch)
};

// Texture lookups: filtered by the ray footprint, or bilinear at level 0.
enum class TextureFiltering { Filtered, Bilinear };

// How GPU devices filter texture lookups (prism:materials:gpuTextureFilter).
// Hardware: the device's anisotropic sampler, close to the CPU's filter but
// not equal. Reference: the CPU's filter (OpenImageIO's anisotropic lookup)
// in software, which matches the CPU to its rounding and renders textured
// scenes slower; for tests and comparisons. The CPU device always uses
// its own.
enum class GpuTextureFilter { Hardware, Reference };

// How the camera samples of a pixel are spread (prism:sampling:pixelFilter):
// BlackmanHarris around its centre, 3 pixels wide; Box evenly over the pixel.
// Without effect with PixelSampling::Center.
enum class PixelFilter { BlackmanHarris, Box };

// Manifold next-event estimation (prism:paths:mnee): connects surfaces to small
// lights (sphere, disk and rect lights, emissive meshes) through smooth solid
// glass, such as a bulb inside a glass globe. Auto: used when the scene has
// smooth solid glass and such a light. On: also where the automatic choice
// would skip it. Off: never. The dome, distant and point lights are not
// connected this way.
enum class MneeMode { Auto, On, Off };

// "off", "auto", "on" (also true/false and 1/0); false when the text is none of them.
inline bool ParseMneeMode(std::string_view text, MneeMode* out)
{
    if (text == "off" || text == "false" || text == "0") *out = MneeMode::Off;
    else if (text == "auto") *out = MneeMode::Auto;
    else if (text == "on" || text == "true" || text == "1") *out = MneeMode::On;
    else return false;
    return true;
}

inline const char* MneeModeName(MneeMode mode)
{
    return mode == MneeMode::On ? "on" : mode == MneeMode::Auto ? "auto" : "off";
}

// The caustic pass (prism:paths:causticPass): light paths from small lights
// (on the CPU from distant lights too) through smooth mirrors and glass are
// connected to the camera and weighed against the path tracer. Auto and On:
// used when the scene has such a light and a smooth material. Off: never.
// Devices without a light-tracing kernel render as Off.
enum class CausticPassMode { Auto, On, Off };

// "off", "auto", "on" (also true/false and 1/0); false when the text is none of them.
inline bool ParseCausticPassMode(std::string_view text, CausticPassMode* out)
{
    if (text == "off" || text == "false" || text == "0") *out = CausticPassMode::Off;
    else if (text == "auto") *out = CausticPassMode::Auto;
    else if (text == "on" || text == "true" || text == "1") *out = CausticPassMode::On;
    else return false;
    return true;
}

inline const char* CausticPassModeName(CausticPassMode mode)
{
    return mode == CausticPassMode::On ? "on" : mode == CausticPassMode::Auto ? "auto" : "off";
}

// The CPU render threads' priority during a pass (prism:device:cpuWorkerPriority).
// Below: below normal, so other programs keep their cores; Windows only.
enum class CpuWorkerPriority { Normal, Below };

// "normal" or "below"; false for another name.
inline bool ParseCpuWorkerPriority(std::string_view text, CpuWorkerPriority* out)
{
    if (text == "normal") *out = CpuWorkerPriority::Normal;
    else if (text == "below") *out = CpuWorkerPriority::Below;
    else return false;
    return true;
}

inline const char* CpuWorkerPriorityName(CpuWorkerPriority priority)
{
    return priority == CpuWorkerPriority::Below ? "below" : "normal";
}

// Probabilistic next-event estimation: from fromDepth on, lights are sampled
// with probability clamp(path weight, probabilityMin, 1), which saves NEE
// work on dim deep paths at a noise cost. A probabilityMin of 0 (the default)
// always samples them: skipping NEE trades noise for less work per path.
struct NeeSettings {
    float probabilityMin = 0.0f;
    int fromDepth = 2;
    // Spatial light selection among analytic lights (by their estimated
    // irradiance at the shading point, mixed with power); false: by power.
    bool spatialLights = true;
    // Light tables of at most 3 analytic lights, with or without a dome (two
    // entries or more, no emissive triangles), sample every light at the
    // first surface a camera ray hits, and at the surfaces a chain of sharp
    // scatterings shows from it, instead of choosing one.
    bool allLights = true;
    // Random walks in media behind sharp interfaces fork probes towards the
    // analytic lights through the boundary, and (with allLights) their exit
    // vertices sample every light of small tables; behind index-matched
    // boundaries their scattering events sample a light through the boundary
    // (prism:paths:mediumGuiding in docs/hydra_settings.md); false: none of these. Every device applies it
    // (PRISM_GPU_MEDIUM_GUIDING=0 turns it off on the GPU devices).
    bool mediumGuiding = true;
    // Emissive analytic spheres (USD spheres with an emissive material) are
    // sampled as lights, weighted against BSDF hits (the default); false: BSDF
    // hits find them alone (prism:paths:emissiveSphereNee).
    bool emissiveSphereNee = defaults::kEmissiveSphereNee;
    // Where one light is chosen per vertex and the table holds a dome and other
    // lights: the dome is sampled at every such vertex besides one other light
    // chosen among the rest (the default; prism:paths:separateDome); false: one
    // entry.
    bool separateDome = defaults::kSeparateDome;
    // Russian roulette: 0 survival clamp(path weight, 0.05, 0.95); 1 the same
    // without the upper bound (prism:paths:rouletteMode clamped, unclamped).
    // Scattering in media has no upper bound in either.
    int rouletteMode = 0;
    // Sampler groups (4 numbers each) drawn from Sobol points; later ones are
    // hashed random points (prism:sampling:sobolGroups, at least 4).
    int sobolGroups = 4;
    // Dome samples below a surface whose material only reflects are folded
    // above it (prism:paths:domeFolding); false: the dome's own distribution.
    bool domeFolding = false;
    // Manifold next-event estimation through smooth solid glass (prism:paths:mnee).
    MneeMode mnee = MneeMode::Auto;
    // Light paths through smooth surfaces connected to the camera (prism:paths:causticPass).
    CausticPassMode causticPass = CausticPassMode::Off;
};

// OIDN's quality modes: fast and balanced for interactive previews, high for
// final frames.
enum class DenoiseQuality { Fast, Balanced, High };

// EnvironmentDefaults().denoiseMemoryBudgetMiB, whose header needs this one.
PRISM_API int DefaultDenoiseMemoryBudgetMiB();

struct DenoiseSettings {
    DenoiseQuality quality = DenoiseQuality::High;
    // The colour is high dynamic range linear radiance (path-traced colour
    // always is; false: values in [0, 1]).
    bool hdr = true;
    // Denoise the albedo and normal first and then treat them as noise-free
    // (OIDN's prefiltering and cleanAux): sharper textures for final frames,
    // at a higher denoising cost. Off: they are passed as they are, with
    // cleanAux off (OIDN's choice for noisy guides and previews).
    bool prefilter = true;
    // The working memory of the denoiser itself (Open Image Denoise's filters,
    // on the CPU and with Metal) in MiB, not of the whole process: larger
    // images are denoised in overlapping tiles, which takes a little more
    // time. 0: no limit. 512 is the smallest limit that has an effect: 1 to
    // 511 count as 512. The Vulkan device's denoiser does not read it.
    // Default: PRISM_DENOISE_MEMORY_BUDGET_MIB, else 1024.
    int memoryBudgetMiB = DefaultDenoiseMemoryBudgetMiB();

    bool operator==(DenoiseSettings const&) const = default;
};

} // namespace prism
