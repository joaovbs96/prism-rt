#include "packed_shaders.h"
#include "vulkan_denoiser.h"
#include "vulkan_card_preview.h"
#include "vulkan_preview_filter.h"

#include "device/gpu/kernel_features.h"
#include "scene/volume_grid.h"

#include <format>
#include <map>
#include <optional>
#include <set>
#include <tuple>

namespace prism::device::vulkan {

namespace {

using namespace prism::device::gpu;

// The choices a row of the table combines, as bits.
// kNoReorder: devices without VK_NV_ray_tracing_invocation_reorder.
enum Modes : uint32_t { kCompact = 1, kProgram = 2, kNoReorder = 4, kEveryMode = 7 };
enum Surfaces : uint32_t { kOpaque = 1, kGlass = 2, kSubsurface = 4 }; // glass and subsurface may nest
enum Cutouts : uint32_t { kNoCutouts = 1, kCutouts = 2 };
enum Lights : uint32_t {
    kDomeOnly = 1,       // one dome, or constant emission alone
    kEmitters = 2,       // a dome beside emitting triangles
    kOneLight = 4,       // an analytic light, or more than kMaxAllLights
    kFewLights = 8,      // two or three analytic lights
    kLightsAndDome = 16, // analytic lights beside a dome
    kFewSpots = 32,      // kFewLights, some shaped
    kSpotsAndDome = 64,  // kLightsAndDome, some shaped
    kAnyLights = 127
};
enum Extras : uint32_t {
    kTextured = 1,
    kTexturedEmission = 2,
    kSmoothGlass = 4, // manifold estimation
    kSpheres = 8,     // analytic spheres
    kLightAovs = 16,  // direct and indirect light apart, for the denoiser
    kVolumes = 32,    // density grids
    kVolumeMaterials = 64, // of them, with a table or an emission
    kCurves = 128,    // cubic curves
};

struct SceneSet {
    uint32_t modes, surfaces, cutouts, lights, extras;
};

// Each row is every combination of its choices; a shorter table makes a
// smaller pack, and the scenes it leaves out compile their shader with DXC.
constexpr SceneSet kSceneSets[] = {
    {kEveryMode, kOpaque | kGlass | kSubsurface, kNoCutouts | kCutouts, kAnyLights, kTextured},
    {kEveryMode, kOpaque | kGlass, kNoCutouts, kDomeOnly | kOneLight | kFewLights, 0},
    {kEveryMode, kOpaque | kGlass, kNoCutouts | kCutouts, kDomeOnly, kTextured | kTexturedEmission},
    {kEveryMode, kGlass, kNoCutouts, kDomeOnly | kFewLights | kLightsAndDome, kTextured | kSmoothGlass},
    {kEveryMode, kGlass, kNoCutouts, kDomeOnly | kFewLights | kLightsAndDome, kTextured | kSmoothGlass | kSpheres},
    {kEveryMode, kOpaque | kGlass, kNoCutouts, kDomeOnly | kOneLight | kFewLights, kSpheres},
    {kEveryMode, kOpaque | kGlass, kNoCutouts, kDomeOnly | kOneLight | kFewLights, kTextured | kSpheres},
    {kEveryMode, kOpaque | kGlass | kSubsurface, kNoCutouts | kCutouts, kDomeOnly | kFewLights | kLightsAndDome,
     kTextured | kLightAovs},
    {kEveryMode, kOpaque | kGlass, kNoCutouts, kDomeOnly | kFewLights, kLightAovs},
    {kEveryMode, kOpaque | kGlass, kNoCutouts, kDomeOnly | kFewLights, kSpheres | kLightAovs},
    {kEveryMode, kOpaque | kGlass, kNoCutouts, kDomeOnly | kFewLights, kTextured | kSpheres | kLightAovs},
    {kEveryMode, kOpaque | kGlass, kNoCutouts, kDomeOnly | kOneLight | kFewLights | kLightsAndDome,
     kTextured | kVolumes},
    {kEveryMode, kOpaque, kNoCutouts, kDomeOnly | kOneLight | kFewLights | kLightsAndDome, kVolumes},
    {kEveryMode, kOpaque | kGlass, kNoCutouts, kDomeOnly | kFewLights | kLightsAndDome,
     kTextured | kVolumes | kVolumeMaterials},
    {kEveryMode, kOpaque, kNoCutouts, kDomeOnly, kVolumes | kVolumeMaterials},
    {kEveryMode, kOpaque | kGlass, kNoCutouts, kDomeOnly | kFewLights | kLightsAndDome,
     kTextured | kVolumes | kLightAovs},
    {kEveryMode, kOpaque | kSubsurface, kNoCutouts, kDomeOnly | kFewLights | kLightsAndDome, kTextured | kCurves},
    {kEveryMode, kOpaque, kNoCutouts, kDomeOnly | kFewLights | kLightsAndDome, kCurves},
    {kEveryMode, kOpaque, kNoCutouts, kDomeOnly | kFewLights | kLightsAndDome, kTextured | kCurves | kLightAovs},
};

uint64_t Features(uint32_t surface, uint32_t cutouts, uint32_t lights, uint32_t extras)
{
    // No feature, then what the set has.
    const bool media = surface == kSubsurface;
    uint64_t features = PredictedKernelFeatures(std::optional<prism::SceneOutlook>{}, media, cutouts == kCutouts,
                                                (extras & kTextured) != 0u, true, media);
    if (lights >= kOneLight) features |= kFeatureAnalyticLights;
    if (lights == kEmitters || lights == kLightsAndDome || lights == kSpotsAndDome)
        features |= kFeatureSamplingOptions | kFeatureFusedLights;
    if (lights == kFewLights || lights == kFewSpots) features |= kFeatureFusedLights;
    if (lights == kFewSpots || lights == kSpotsAndDome) features |= kFeatureShapedLights;
    if ((extras & kSmoothGlass) != 0u) features |= kFeatureMnee;
    if ((extras & kSpheres) != 0u) features |= kFeatureSpheres;
    if ((extras & kVolumes) != 0u) features |= kFeatureVolumes;
    if ((extras & kVolumeMaterials) != 0u) features |= kFeatureVolumeMaterials;
    if ((extras & kCurves) != 0u) features |= kFeatureCurves | kFeatureCubicCurves;
    return features;
}

template<class Work> void ForEachBit(uint32_t bits, Work const& work)
{
    for (uint32_t bit = 1; bit <= bits; bit <<= 1)
        if ((bits & bit) != 0u) work(bit);
}

} // namespace

std::vector<RaygenVariant> PackedRaygens()
{
    std::vector<RaygenVariant> variants;
    for (SceneSet const& set : kSceneSets) {
        if ((set.extras & kVolumes) != 0u && !prism::volume::Supported()) continue;
        ForEachBit(set.modes, [&](uint32_t mode) {
            ForEachBit(set.surfaces, [&](uint32_t surface) {
                ForEachBit(set.cutouts, [&](uint32_t cutouts) {
                    ForEachBit(set.lights, [&](uint32_t lights) {
                        RaygenVariant& variant = variants.emplace_back();
                        variant.reorder = mode == kCompact ? ReorderMode::Compact
                            : mode == kProgram             ? ReorderMode::Program
                                                           : ReorderMode::Off;
                        variant.varyingEmitters = (set.extras & kTexturedEmission) != 0u;
                        variant.nestedDielectrics = surface != kOpaque;
                        variant.lightAovs = (set.extras & kLightAovs) != 0u;
                        variant.kernelFeatures = Features(surface, cutouts, lights, set.extras);
                    });
                });
            });
        });
    }
    return variants;
}

std::string PackedRaygenName(RaygenVariant const& variant)
{
    return std::format("raygen {}{}{}{} {}", ReorderModeName(variant.reorder),
                       variant.nestedDielectrics ? " nested" : "", variant.varyingEmitters ? " emitters" : "",
                       variant.lightAovs ? " light AOVs" : "", KernelFeatureText(variant.kernelFeatures));
}

bool PackedSources(std::vector<PackedSource>* sources, std::string* error)
{
    std::set<std::string> seen;
    auto add = [&](std::string name, std::string source, gpu::HlslStage stage, size_t group) {
        if (seen.insert(gpu::HlslPackKey(source, gpu::HlslTarget::Spirv, stage)).second)
            sources->push_back({std::move(name), std::move(source), std::move(stage), group});
    };
    // A variant without its reorder mode.
    std::map<std::tuple<bool, bool, bool, uint64_t>, size_t> groups;
    size_t others = 0;
    std::string source;
    for (RaygenVariant const& v : PackedRaygens()) {
        if (!RaygenSource(v.reorder, kReorderByProgramMinPrograms, v.varyingEmitters, &source, error, v.lightAovs,
                          v.nestedDielectrics, v.kernelFeatures))
            return false;
        add(PackedRaygenName(v), source, gpu::HlslStage{kMaterialCallProfile, ""},
            groups.try_emplace({v.nestedDielectrics, v.varyingEmitters, v.lightAovs, v.kernelFeatures}, groups.size())
                .first->second);
    }
#if PRISM_HAS_VK_OIDN
    if (!DenoiserPassSource(&source, error)) return false;
    add("denoiser", source, {}, groups.size() + others++);
#endif
    if (!PreviewFilterSource(&source, error)) return false;
    add("preview filter", source, {}, groups.size() + others++);
    if (!CardPreviewSource(&source, error)) return false;
    if (!source.empty()) add("preview kept on the card", source, {}, groups.size() + others++);
    return true;
}

} // namespace prism::device::vulkan
