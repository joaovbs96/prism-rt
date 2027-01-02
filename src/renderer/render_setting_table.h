#pragma once

// The render settings, grouped: one table of keys and labels that the Hydra
// delegate's descriptor list, the RenderSettings readers of both front ends and
// the documentation follow. Keys are prism:<group>:<name>; the groups below are
// the only namespaces, in the order the settings are listed. Defaults live with
// the code that applies them (render_defaults.h, the delegate's descriptors).
// Two settings keep the key Hydra and UsdRender define for them.

#include "cache/policy.h"

#include <cstddef>
#include <limits>
#include <string>
#include <string_view>

namespace prism::settings {

struct Group {
    const char* name;  // the key's second component
    const char* title; // the prefix of its labels
};

inline constexpr Group kGroups[] = {
    {"sampling", "Sampling"},   {"paths", "Paths"},         {"geometry", "Geometry"},
    {"materials", "Materials"}, {"device", "Device"},       {"denoise", "Denoise"},
    {"preview", "Preview"},     {"selection", "Selection"}, {"color", "Color"},
    {"hydra", "Hydra"}};

// Keys, by group.
namespace key {
inline constexpr char samples[] = "prism:sampling:samples";
inline constexpr char seed[] = "prism:sampling:seed";
inline constexpr char indirectClamp[] = "prism:sampling:indirectClamp";
inline constexpr char directClamp[] = "prism:sampling:directClamp";
inline constexpr char sampleClamp[] = "prism:sampling:sampleClamp";
inline constexpr char adaptiveThreshold[] = "prism:sampling:adaptiveThreshold";
inline constexpr char adaptiveMinSamples[] = "prism:sampling:adaptiveMinSamples";
inline constexpr char timeLimitSeconds[] = "prism:sampling:timeLimitSeconds";
inline constexpr char pixelCenters[] = "prism:sampling:pixelCenters";
inline constexpr char pixelFilter[] = "prism:sampling:pixelFilter";
inline constexpr char sobolGroups[] = "prism:sampling:sobolGroups";

inline constexpr char maxDepth[] = "prism:paths:maxDepth";
inline constexpr char rouletteDepth[] = "prism:paths:rouletteDepth";
inline constexpr char maxVolumeDepth[] = "prism:paths:maxVolumeDepth";
inline constexpr char neeMinProbability[] = "prism:paths:neeMinProbability";
inline constexpr char neeFromDepth[] = "prism:paths:neeFromDepth";
inline constexpr char lightSelection[] = "prism:paths:lightSelection";
inline constexpr char environmentSampling[] = "prism:paths:environmentSampling";
inline constexpr char mediumGuiding[] = "prism:paths:mediumGuiding";
inline constexpr char emissiveSphereNee[] = "prism:paths:emissiveSphereNee";
inline constexpr char separateDome[] = "prism:paths:separateDome";
inline constexpr char domeFolding[] = "prism:paths:domeFolding";
inline constexpr char mnee[] = "prism:paths:mnee";
inline constexpr char causticPass[] = "prism:paths:causticPass";
inline constexpr char rouletteMode[] = "prism:paths:rouletteMode";
// Hydra's own key (HdRenderSettingsTokens); hosts set it by this name. A
// RenderSettings prim, whose settings are prism:*, sets it as
// prism:domeLightCameraVisibility (SettingOfAttribute).
inline constexpr char domeCameraVisibility[] = "domeLightCameraVisibility";
inline constexpr char domeCameraVisibilityAttribute[] = "prism:domeLightCameraVisibility";

inline constexpr char subdivisionLevel[] = "prism:geometry:subdivisionLevel";
inline constexpr char subdivisionMaxFaces[] = "prism:geometry:subdivisionMaxFaces";
inline constexpr char subdivisionBudgetFaces[] = "prism:geometry:subdivisionBudgetFaces";
inline constexpr char displacementLevel[] = "prism:geometry:displacementLevel";
inline constexpr char displacementMaxFaces[] = "prism:geometry:displacementMaxFaces";
inline constexpr char defaultCurveWidth[] = "prism:geometry:defaultCurveWidth";
inline constexpr char curveAcceleration[] = "prism:geometry:curveAcceleration";
inline constexpr char sharedTangents[] = "prism:geometry:sharedTangents";
inline constexpr char bvhQuality[] = "prism:geometry:bvhQuality";
inline constexpr char honorDoubleSided[] = "prism:geometry:honorDoubleSided";
inline constexpr char sphereBatching[] = "prism:geometry:sphereBatching";
inline constexpr char hiddenGeometryBudgetMiB[] = "prism:geometry:hiddenGeometryBudgetMiB";
inline constexpr char motionBlur[] = "prism:geometry:motionBlur";
// The studio backdrop (prism/backdrop.h): none, light or dark, and the up
// axis it stands on (y or z; hosts pass the stage's).
inline constexpr char backdrop[] = "prism:geometry:backdrop";
inline constexpr char backdropShape[] = "prism:geometry:backdropShape";
inline constexpr char backdropLightBounce[] = "prism:geometry:backdropLightBounce";
inline constexpr char backdropUpAxis[] = "prism:geometry:backdropUpAxis";
inline constexpr char backdropAzimuth[] = "prism:geometry:backdropAzimuth";

inline constexpr char textureFiltering[] = "prism:materials:textureFiltering";
inline constexpr char sssFallback[] = "prism:materials:sssFallback";
inline constexpr char materialxRepairs[] = "prism:materials:materialxRepairs";
inline constexpr char untaggedColors[] = "prism:materials:untaggedColors";
inline constexpr char compileMode[] = "prism:materials:compileMode";
inline constexpr char refoldDelay[] = "prism:materials:refoldDelay";
inline constexpr char gpuTextureBudgetMiB[] = "prism:materials:gpuTextureBudgetMiB";
inline constexpr char gpuTexturePrecision[] = "prism:materials:gpuTexturePrecision";
inline constexpr char gpuTextureFilter[] = "prism:materials:gpuTextureFilter";
inline constexpr char textureSizeLimit[] = "prism:materials:textureSizeLimit";
inline constexpr char viewportTextureSizeLimit[] = "prism:materials:viewportTextureSizeLimit";
inline constexpr char textureStreaming[] = "prism:materials:textureStreaming";
inline constexpr char textureStreamingPrepass[] = "prism:materials:textureStreamingPrepass";
inline constexpr char mediaUnits[] = "prism:materials:mediaUnits";
inline constexpr char metersPerUnit[] = "prism:materials:metersPerUnit";

inline constexpr char deviceType[] = "prism:device:type";
inline constexpr char cacheEnabled[] = "prism:device:cacheEnabled";
// The cache policy's settings (cache::kPolicySettings): host settings only;
// values a scene's RenderSettings prim authors for them are ignored.
inline constexpr const char* cacheBudgetGB = cache::kSceneBudgetSetting.hydra;
inline constexpr const char* shaderCacheBudgetGB = cache::kInstallationBudgetSetting.hydra;
inline constexpr const char* sessionCacheGB = cache::kSessionCapSetting.hydra;
inline constexpr const char* cacheMaxAgeDays = cache::kSceneMaxAgeSetting.hydra;
inline constexpr const char* shaderCacheMaxAgeDays = cache::kInstallationMaxAgeSetting.hydra;
inline constexpr const char* cacheRecentUseHours = cache::kRecentUseSetting.hydra;
inline constexpr const char* cacheMinFreeGB = cache::kMinFreeSetting.hydra;
inline constexpr char backgroundPreparation[] = "prism:device:backgroundPreparation";
inline constexpr char gpuPreparationPreview[] = "prism:device:gpuPreparationPreview";
inline constexpr char gpuPreparationPreviewMaxMiB[] = "prism:device:gpuPreparationPreviewMaxMiB";
inline constexpr char cpuWorkerPriority[] = "prism:device:cpuWorkerPriority";
inline constexpr char cpuReservedThreads[] = "prism:device:cpuReservedThreads";

inline constexpr char denoiseEnabled[] = "prism:denoise:enabled";
inline constexpr char denoiseInterval[] = "prism:denoise:interval";
inline constexpr char denoiseQuality[] = "prism:denoise:quality";
inline constexpr char denoisePrefilter[] = "prism:denoise:prefilter";
inline constexpr char denoiseMemoryBudgetMiB[] = "prism:denoise:memoryBudgetMiB";

inline constexpr char previewEnabled[] = "prism:preview:enabled";
inline constexpr char adaptivePreview[] = "prism:preview:adaptive";
inline constexpr char previewTargetMs[] = "prism:preview:targetMs";
inline constexpr char previewMaxDimension[] = "prism:preview:maxDimension";
inline constexpr char refinementDelayMs[] = "prism:preview:refinementDelayMs";
inline constexpr char previewMode[] = "prism:preview:mode";
inline constexpr char previewMinScale[] = "prism:preview:minScale";
inline constexpr char previewHoldSamples[] = "prism:preview:holdSamples";
inline constexpr char previewHoldMs[] = "prism:preview:holdMs";

inline constexpr char selectionOutline[] = "prism:selection:outline";
inline constexpr char selectionOutlineRadius[] = "prism:selection:outlineRadius";
inline constexpr char selectionUseHostSettings[] = "prism:selection:useHostSettings";

inline constexpr char colorConfig[] = "prism:color:ocioConfig";
inline constexpr char colorWorkingSpace[] = "prism:color:workingSpace";
inline constexpr char colorDisplay[] = "prism:color:display";
inline constexpr char colorView[] = "prism:color:view";
inline constexpr char colorOutputSpace[] = "prism:color:outputSpace";
inline constexpr char exposure[] = "prism:color:exposure";
// UsdRenderSettings' attribute and Hydra's setting of that name.
inline constexpr char renderingColorSpace[] = "renderingColorSpace";

// The Hydra delegate's own task handling (docs/hydra_settings.md).
inline constexpr char nativeTasks[] = "prism:hydra:nativeTasks";
inline constexpr char gpuPresentation[] = "prism:hydra:gpuPresentation";
inline constexpr char hostThreadPriority[] = "prism:hydra:hostThreadPriority";
inline constexpr char keepPassScratch[] = "prism:hydra:keepPassScratch";

inline constexpr char resourceRevision[] = "prism:materials:resourceRevision";
// Set by hosts and read back, never authored: not in the table.
inline constexpr char usdviewSelection[] = "prism:selection:usdviewSelection";
inline constexpr char aovColorSpace[] = "prism:color:aovColorSpace";
// Read only: every setting of the table as JSON (key, label, group, type,
// default, choices, everyday), for host UIs that list them all.
inline constexpr char settingDescriptors[] = "prism:device:settingDescriptors";
// Read only: the imageRevision statistic, for hosts that poll it.
inline constexpr char imageRevision[] = "prism:hydra:imageRevision";
} // namespace key

// Where a setting is listed. Every setting is in the full list (the delegate's
// settingDescriptors query, which the usdview extension's settings window reads,
// and the contract); the everyday ones are also the descriptors hosts build
// their own settings UIs from, which usdview shows unscrolled in one form.
enum class List { full, everyday };

struct Entry {
    size_t group; // index into kGroups
    const char* key;
    const char* label; // without the group's title
    List list = List::full;
    // The values of a string setting with a fixed set, comma-separated (null:
    // free text or not a string).
    const char* choices = nullptr;
};

// The settings, in the order the delegate lists them: by group, in the order of
// kGroups, and within a group in the order the documentation reads them.
inline constexpr Entry kTable[] = {
    {0, key::samples, "Samples (maximum with adaptive sampling)", List::everyday},
    {0, key::seed, "Seed", List::everyday},
    {0, key::indirectClamp, "Indirect clamp (0 off)", List::everyday},
    {0, key::directClamp, "Direct clamp (0 off)"},
    {0, key::sampleClamp, "Sample clamp (0 off)"},
    {0, key::adaptiveThreshold, "Adaptive sampling threshold (0 off)", List::everyday},
    {0, key::adaptiveMinSamples, "Adaptive sampling minimum samples", List::everyday},
    {0, key::timeLimitSeconds, "Time limit (seconds, 0 none)", List::everyday},
    {0, key::pixelCenters, "Camera rays through pixel centers"},
    {0, key::pixelFilter, "Pixel filter (blackmanHarris, box)", List::full, "blackmanHarris,box"},
    {0, key::sobolGroups, "Sobol sample groups (at least 4)"},

    {1, key::maxDepth, "Maximum depth", List::everyday},
    {1, key::rouletteDepth, "Roulette depth", List::everyday},
    {1, key::maxVolumeDepth, "Maximum volume depth (scattering events in volumes)"},
    {1, key::neeMinProbability, "Minimum NEE probability (0 always samples)"},
    {1, key::neeFromDepth, "Probabilistic NEE from depth"},
    {1, key::lightSelection, "Light selection (all, spatial, power)", List::full, "all,spatial,power"},
    {1, key::environmentSampling, "Environment sampling", List::full, "mis,bsdf"},
    {1, key::mediumGuiding, "Boundary probes in media"},
    {1, key::emissiveSphereNee, "Emissive spheres as lights"},
    {1, key::separateDome, "Dome sampled besides one other light"},
    {1, key::domeFolding, "Dome samples folded above opaque surfaces"},
    {1, key::mnee, "Manifold NEE through smooth glass (auto, on, off)", List::everyday, "auto,on,off"},
    {1, key::causticPass, "Caustic pass: light tracing to the camera (auto, on, off)", List::everyday, "auto,on,off"},
    {1, key::rouletteMode, "Russian roulette (clamped, unclamped)", List::full, "clamped,unclamped"},
    {1, key::domeCameraVisibility, "Dome light camera visibility", List::everyday},

    {2, key::subdivisionLevel, "Subdivision level", List::everyday},
    {2, key::subdivisionMaxFaces, "Subdivision faces per mesh"},
    {2, key::subdivisionBudgetFaces, "Subdivision faces per scene"},
    {2, key::displacementLevel, "Displacement subdivision level"},
    {2, key::displacementMaxFaces, "Displacement faces per mesh"},
    {2, key::defaultCurveWidth, "Diameter of curves without widths"},
    {2, key::curveAcceleration, "Curve acceleration structure (compact, balanced, fast)", List::full, "compact,balanced,fast"},
    {2, key::sharedTangents, "Share tangents between mesh corners (off, auto, on)", List::full, "off,auto,on"},
    {2, key::bvhQuality, "CPU BVH build quality (auto, low, medium, high)", List::full, "auto,low,medium,high"},
    {2, key::honorDoubleSided, "Honor doubleSided (cull back faces)"},
    {2, key::sphereBatching, "Sphere batching (experimental)"},
    {2, key::hiddenGeometryBudgetMiB, "Hidden geometry budget (MiB, 0 unlimited)"},
    {2, key::motionBlur, "Motion blur (CPU, Vulkan and Metal)", List::everyday},
    {2, key::backdrop, "Studio backdrop (none, light, dark)", List::everyday, "none,light,dark"},
    {2, key::backdropShape, "Backdrop shape (cyclorama, wall)", List::everyday, "cyclorama,wall"},
    {2, key::backdropLightBounce, "Light bounced to the backdrop (color, neutral)", List::everyday, "color,neutral"},
    {2, key::backdropUpAxis, "Backdrop up axis (y, z; hosts pass the stage's)", List::full, "y,z"},
    {2, key::backdropAzimuth, "Backdrop turn about the up axis, degrees"},

    {3, key::textureFiltering, "Texture filtering", List::everyday, "filtered,bilinear"},
    {3, key::sssFallback, "SSS renders as diffuse", List::everyday},
    {3, key::materialxRepairs, "MaterialX repairs (all, none, -name,+name)", List::everyday},
    {3, key::untaggedColors, "Untagged colours (lin_rec709, working)", List::full, "lin_rec709,working"},
    {3, key::compileMode, "Material compile mode (auto, class, shared)", List::full, "auto,class,shared"},
    {3, key::refoldDelay, "Quiet time before edited materials fold again (s, 0 never)"},
    {3, key::textureSizeLimit, "Texture size limit (texels, 0 none)"},
    {3, key::viewportTextureSizeLimit, "Texture size limit in the viewport (texels, 0 as the texture size limit)"},
    {3, key::gpuTextureBudgetMiB, "GPU texture budget (MiB, 0 automatic)"},
    {3, key::gpuTexturePrecision, "GPU texture precision (8, 16 bits)"},
    {3, key::gpuTextureFilter, "GPU texture filter (hardware, reference)", List::full, "hardware,reference"},
    {3, key::textureStreaming, "GPU texture streaming"},
    {3, key::textureStreamingPrepass, "Settle streamed textures before rendering"},
    {3, key::mediaUnits, "Media units (scene, auto)", List::full, "scene,auto"},
    {3, key::metersPerUnit, "Metres per scene unit of auto media units (0: the scene's)"},
    {3, key::resourceRevision, "Resource revision"},

    {4, key::deviceType, "Device (auto, cpu, vulkan, metal)", List::everyday, "auto,cpu,vulkan,metal"},
    {4, key::cacheEnabled, "Use the persistent caches"},
    {4, key::cacheBudgetGB, "Scene cache budget (GiB, 0 default)"},
    {4, key::shaderCacheBudgetGB, "Shader cache budget (GiB, 0 default)"},
    {4, key::sessionCacheGB, "Cache writes per session (GiB, 0 no cap)"},
    {4, key::cacheMaxAgeDays, "Scene cache maximum age (days, 0 none, -1 default)"},
    {4, key::shaderCacheMaxAgeDays, "Shader cache maximum age (days, 0 none, -1 default)"},
    {4, key::cacheRecentUseHours, "Cache recent-use grace (hours, 0 none, -1 default)"},
    {4, key::cacheMinFreeGB, "Free space the caches leave (GiB, 0 default)"},
    {4, key::backgroundPreparation, "Background preparation (off, publish, full)", List::full, "off,publish,full"},
    {4, key::gpuPreparationPreview, "CPU preview while the GPU prepares", List::everyday},
    {4, key::gpuPreparationPreviewMaxMiB, "CPU preview scene limit (MiB, 0 unlimited)"},
    {4, key::cpuWorkerPriority, "CPU render thread priority (normal, below; Windows)", List::full, "normal,below"},
    {4, key::cpuReservedThreads, "CPU threads a render leaves free"},

    {5, key::denoiseEnabled, "Denoise the displayed colour", List::everyday},
    {5, key::denoiseInterval, "Denoise every N passes", List::everyday},
    {5, key::denoiseQuality, "Denoise quality (fast, balanced, high)", List::everyday, "fast,balanced,high"},
    {5, key::denoisePrefilter, "Denoise the albedo and normal first"},
    {5, key::denoiseMemoryBudgetMiB, "Denoiser memory limit (MiB, 0 unlimited)"},

    {6, key::previewEnabled, "Preview before the full-resolution passes", List::everyday},
    {6, key::adaptivePreview, "Adaptive preview", List::everyday},
    {6, key::previewTargetMs, "Preview target (ms)", List::everyday},
    {6, key::previewMaxDimension, "Preview maximum dimension (0 automatic)"},
    {6, key::refinementDelayMs, "Refinement delay (ms)"},
    {6, key::previewMode, "Preview shading (filtered, pathTraced)", List::everyday, "filtered,pathTraced"},
    {6, key::previewMinScale, "Preview minimum scale (0.1 to 1)"},
    {6, key::previewHoldSamples, "Samples before the render replaces the preview (0 none)"},
    {6, key::previewHoldMs, "Longest preview hold after the render starts (ms)"},

    {7, key::selectionOutline, "Selection outline", List::everyday},
    {7, key::selectionOutlineRadius, "Selection outline radius"},
    {7, key::selectionUseHostSettings, "Use host selection settings"},

    {8, key::colorConfig, "OpenColorIO config (empty: $OCIO, else the studio config)"},
    {8, key::colorWorkingSpace, "Working space (empty: renderingColorSpace, else lin_rec709)"},
    {8, key::colorDisplay, "Display (empty: the config's default; recorded only)"},
    {8, key::colorView, "View (empty: Un-tone-mapped with the built-in config, else the display's default; recorded only)", List::everyday},
    {8, key::colorOutputSpace,
     "AOV output space (empty or working: the working space)"},
    {8, key::exposure, "Exposure (stops, on top of the camera's)", List::everyday},
    {8, key::renderingColorSpace, "Rendering color space (below the settings prim's; empty: lin_rec709)"},

    {9, key::nativeTasks, "Prism's own presentation, pick and selection tasks"},
    {9, key::gpuPresentation, "Keep the picture on the GPU"},
    {9, key::hostThreadPriority, "Host render thread priority while rendering (auto, above, highest, normal; Windows)",
     List::full, "auto,above,highest,normal"},
    {9, key::keepPassScratch, "Keep the render storage between camera moves"},
};

// The numeric range of a numeric setting, for host UIs. min and max are what
// the setting accepts: a value outside is clamped to them (or, for the
// settings that name an exception, refused or raised). softMin and softMax are
// the span a slider shows; typing may go beyond them up to min and max. step
// is the increment of an editor. A bound the setting does not have is NaN.
// Settings that are not numbers, and the numbers that take any value (the
// seed, the resource revision), have no entry.
inline constexpr double kNoBound = std::numeric_limits<double>::quiet_NaN();
inline constexpr double kIntMax = 2147483647.0;
struct Range {
    const char* key;
    double min = kNoBound;
    double max = kNoBound;
    double softMin = kNoBound;
    double softMax = kNoBound;
    double step = kNoBound;
};

// The ranges follow the clamps the delegate applies (task_delegate settings
// code, render_defaults.h) and the CLI's validation. Exceptions inside a
// range: gpuTextureBudgetMiB is 0 or at least 64 (other values are raised to
// 64), denoiseMemoryBudgetMiB is 0 or at least 512 (raised to 512),
// previewMaxDimension is 0 or 16 to 1024, gpuTexturePrecision is 8 or 16,
// and the cache counts are whole numbers.
inline constexpr Range kRanges[] = {
    {key::samples, 1, kIntMax, 1, 4096},
    {key::indirectClamp, 0},
    {key::directClamp, 0},
    {key::sampleClamp, 0},
    {key::adaptiveThreshold, 0, kNoBound, 0, 0.1, 0.001},
    {key::adaptiveMinSamples, 1, kIntMax},
    {key::timeLimitSeconds, 0},
    {key::sobolGroups, 4, kIntMax},

    {key::maxDepth, 1, kIntMax, 1, 64},
    {key::rouletteDepth, 0, kIntMax, 0, 16},
    {key::maxVolumeDepth, 0, 1024, 0, 1024},
    {key::neeMinProbability, 0, 1, 0, 1, 0.01},
    {key::neeFromDepth, 0, kIntMax, 0, 16},

    {key::subdivisionLevel, 0, 6},
    {key::subdivisionMaxFaces, 1, kIntMax},
    {key::subdivisionBudgetFaces, 1, kIntMax},
    {key::displacementLevel, 0, 6},
    {key::displacementMaxFaces, 1, kIntMax},
    {key::hiddenGeometryBudgetMiB, 0, kIntMax},
    {key::backdropAzimuth, kNoBound, kNoBound, -180, 180, 1},

    {key::refoldDelay, 0},
    {key::textureSizeLimit, 0, kIntMax, 0, 8192},
    {key::viewportTextureSizeLimit, 0, kIntMax, 0, 8192},
    {key::gpuTextureBudgetMiB, 0, kIntMax},
    {key::gpuTexturePrecision, 8, 16, kNoBound, kNoBound, 8},
    {key::metersPerUnit, 0},

    {key::cacheBudgetGB, 0, 1048576},
    {key::shaderCacheBudgetGB, 0, 1048576},
    {key::sessionCacheGB, 0, 1048576},
    {key::cacheMaxAgeDays, -1, 36500},
    {key::shaderCacheMaxAgeDays, -1, 36500},
    {key::cacheRecentUseHours, -1, 36500},
    {key::cacheMinFreeGB, 0, 1048576},
    {key::gpuPreparationPreviewMaxMiB, 0, kIntMax},
    {key::cpuReservedThreads, 0, 1024, 0, 16},

    {key::denoiseInterval, 1, kIntMax},
    {key::denoiseMemoryBudgetMiB, 0, kIntMax, 0, 8192, 512},

    {key::previewTargetMs, 1, 1000},
    {key::previewMaxDimension, 0, 1024},
    {key::refinementDelayMs, 0, 2000},
    {key::previewMinScale, 0.1, 1, kNoBound, kNoBound, 0.05},
    {key::previewHoldSamples, 0, kIntMax},
    {key::previewHoldMs, 0, 2000},

    {key::selectionOutlineRadius, 0, 16},

    {key::exposure, kNoBound, kNoBound, -10, 10, 0.1},
};

inline constexpr size_t kTableSize = sizeof(kTable) / sizeof(kTable[0]);

// The group title and label, as the delegate lists them.
inline std::string Label(Entry const& entry)
{
    return std::string(kGroups[entry.group].title) + ": " + entry.label;
}

inline Entry const* Find(std::string_view name)
{
    for (Entry const& entry : kTable)
        if (name == entry.key) return &entry;
    return nullptr;
}

// The range of a numeric setting, or null for one without.
inline Range const* FindRange(std::string_view name)
{
    for (Range const& range : kRanges)
        if (name == range.key) return &range;
    return nullptr;
}

// A prism:-namespaced attribute of a RenderSettings prim that no setting uses
// (an old or misspelled name): the one-line message both front ends warn with.
// Empty for attributes outside the prism: namespace and for the settings
// themselves.
// The setting a RenderSettings attribute sets: the one of its name, except
// prism:domeLightCameraVisibility, which sets Hydra's domeLightCameraVisibility.
inline std::string_view SettingOfAttribute(std::string_view name)
{
    return name == key::domeCameraVisibilityAttribute ? std::string_view(key::domeCameraVisibility) : name;
}

inline std::string UnknownSettingMessage(std::string_view name)
{
    if (name.substr(0, 6) != "prism:" || Find(SettingOfAttribute(name))) return {};
    if (name == key::usdviewSelection || name == key::aovColorSpace || name == key::settingDescriptors ||
        name == key::imageRevision)
        return {};
    return "unknown render setting " + std::string(name) +
           "; ignored (settings are named prism:<group>:<name>)";
}

} // namespace prism::settings
