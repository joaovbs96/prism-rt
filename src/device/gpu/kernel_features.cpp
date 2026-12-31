#include "kernel_features.h"

#include "gpu_scene.h"
#include "gpu_volumes.h"
#include "integrator/sample_types.h"
#include "scene/volume_grid.h"

#include <algorithm>
#include <cstdlib>
#include <format>
#include <iostream>
#include <iterator>
#include <string_view>

namespace prism::device::gpu {

namespace {

struct FeatureName {
    uint64_t bit;
    const char* name;   // PRISM_GPU_KERNEL_FEATURES, logs
    const char* define; // shaders/integrator/features.h
};

constexpr FeatureName kKernelFeatures[] = {
    {kFeatureSpheres, "spheres", "PRISM_FEATURE_SPHERES"},
    {kFeatureCulling, "culling", "PRISM_FEATURE_CULLING"},
    {kFeatureCutouts, "cutouts", "PRISM_FEATURE_CUTOUTS"},
    {kFeatureLightLinking, "light_linking", "PRISM_FEATURE_LIGHT_LINKING"},
    {kFeatureLightLobes, "light_lobes", "PRISM_FEATURE_LIGHT_LOBES"},
    {kFeatureAnalyticLights, "analytic_lights", "PRISM_FEATURE_ANALYTIC_LIGHTS"},
    {kFeatureShapedLights, "shaped_lights", "PRISM_FEATURE_SHAPED_LIGHTS"},
    {kFeatureTexturedLights, "textured_lights", "PRISM_FEATURE_TEXTURED_LIGHTS"},
    {kFeatureMultipleDomes, "multiple_domes", "PRISM_FEATURE_MULTIPLE_DOMES"},
    {kFeatureMedia, "media", "PRISM_FEATURE_MEDIA"},
    {kFeatureTextureFeedback, "texture_feedback", "PRISM_FEATURE_TEXTURE_FEEDBACK"},
    {kFeatureMotion, "motion", "PRISM_FEATURE_MOTION"},
    {kFeatureMediumScattering, "medium_scattering", "PRISM_FEATURE_MEDIUM_SCATTERING"},
    {kFeatureMediumGuiding, "medium_guiding", "PRISM_FEATURE_MEDIUM_GUIDING"},
    {kFeatureSamplingOptions, "sampling_options", "PRISM_FEATURE_SAMPLING_OPTIONS"},
    {kFeatureDispersion, "dispersion", "PRISM_FEATURE_DISPERSION"},
    {kFeatureFusedLights, "fused_lights", "PRISM_FEATURE_FUSED_LIGHTS"},
    {kFeatureMatchedBoundary, "matched_boundary", "PRISM_FEATURE_MATCHED_BOUNDARY"},
    {kFeaturePhaseLobes, "phase_lobes", "PRISM_FEATURE_PHASE_LOBES"},
    {kFeatureThinWalls, "thin_walls", "PRISM_FEATURE_THIN_WALLS"},
    {kFeatureMnee, "mnee", "PRISM_FEATURE_MNEE"},
    {kFeatureCausticPass, "caustic_pass", "PRISM_FEATURE_CAUSTIC_PASS"},
    {kFeatureReferenceTextures, "reference_textures", "PRISM_FEATURE_REFERENCE_TEXTURES"},
    {kFeatureCurves, "curves", "PRISM_FEATURE_CURVES"},
    {kFeatureNeutralBackdrop, "neutral_backdrop", "PRISM_FEATURE_NEUTRAL_BACKDROP"},
    {kFeatureShadowCatcher, "shadow_catcher", "PRISM_FEATURE_SHADOW_CATCHER"},
    {kFeatureTransparentBackground, "transparent_background", "PRISM_FEATURE_TRANSPARENT_BACKGROUND"},
};

// Every feature bit is its own: a shared bit makes two features switch
// together and leaves the one's code in kernels of scenes without it. The
// texture spaces mask is a count in two bits and overlaps none of them.
// The HLSL side takes its PRISM_FEATURE_* values from the table above
// (KernelFeatureDefines), so these checks cover it.
namespace feature_bits {
constexpr uint64_t kBits[] = {
    kFeatureSpheres, kFeatureCulling, kFeatureCutouts, kFeatureLightLinking, kFeatureLightLobes, kFeatureAnalyticLights, kFeatureShapedLights, kFeatureTexturedLights, kFeatureMultipleDomes, kFeatureMedia, kFeatureTextureFeedback, kFeatureMotion, kFeatureMediumScattering, kFeatureMediumGuiding, kFeatureSamplingOptions, kFeatureDispersion, kFeatureMatchedBoundary, kFeaturePhaseLobes, kFeatureFusedLights, kFeatureThinWalls, kFeatureMnee, kFeatureCausticPass, kFeatureReferenceTextures, kFeatureCurves, kFeatureVolumes, kFeatureVolumeMaterials, kFeatureCubicCurves, kFeatureCausticAim, kFeatureCausticSun, kFeatureNeutralBackdrop, kFeatureShadowCatcher, kFeatureTransparentBackground,
};
template<class Bits> constexpr bool Disjoint(Bits const* bits, size_t count, Bits mask)
{
    Bits seen = mask;
    for (size_t i = 0; i < count; ++i) {
        if (bits[i] == 0u || (bits[i] & (bits[i] - 1u)) != 0u || (seen & bits[i]) != 0u) return false;
        seen |= bits[i];
    }
    return true;
}
static_assert(Disjoint(kBits, std::size(kBits), uint64_t(kFeatureTextureSpaces)),
              "kernel feature bits must be single bits, pairwise distinct, and outside kFeatureTextureSpaces");
static_assert(kFeatureTextureSpaces == (3ull << kFeatureTextureSpacesShift), "texture spaces occupy two bits");
static_assert(MdlShaderCode::kAllFeatures == kAllKernelFeatures, "material code starts with the full kernel's features");
// Only a feature the full kernel has can be absent: SceneKernelFeatures starts from kAllKernelFeatures.
static_assert(std::all_of(std::begin(kKernelFeatures), std::end(kKernelFeatures),
                          [](FeatureName const& feature) { return (kAllKernelFeatures & feature.bit) != 0u; }),
              "every feature of the table is in kAllKernelFeatures");

// The flag bits of GpuMaterial::info.w (shaders/shared/prism_gpu_types.h,
// shared with the shaders).
constexpr uint32_t kMaterialBits[] = {
    kMaterialConstantCutout, kMaterialPrimvarColor, kMaterialPrimvarOpacity, kMaterialReflectionOnly, kMaterialPrimvarColorMatrix, kMaterialDispersive, kMaterialThinWall, kMaterialMayMatchIndex, kMaterialSmoothGlass, kMaterialDiffuseEmission, kMaterialSmoothLobes,
    kMaterialSetsNormals, kMaterialRefractionOnly,
};
static_assert(Disjoint(kMaterialBits, std::size(kMaterialBits), 0u),
              "GpuMaterial flag bits must be single bits and pairwise distinct");

// The flag bits of GpuFrame::settings.z (shaders/shared/prism_gpu_types.h,
// shared with the shaders). A flag added there must be listed here.
constexpr uint32_t kFrameBits[] = {
    kFrameOrthographic, kFrameEnvironmentMis, kFrameTransparentEscapes, kFrameFiltered, kFrameSeedRng, kFrameLens, kFrameCutouts, kFramePrimaryHits, kFrameLightLinking, kFrameSpatialLights, kFrameTextureFeedback, kFrameLightLobes, kFrameLightAovs, kFrameGuidesOnly, kFrameAllLights, kFrameMediumGuiding, kFramePixelCenters, kFrameBlackmanHarris, kFrameSeparateDome, kFrameRouletteUnclamped, kFrameDomeFolding, kFrameMnee, kFrameReferenceTextures, kFrameCausticPathTracer, kFrameCausticLightTracer, kFrameTransparentBackground,
};
static_assert(Disjoint(kFrameBits, std::size(kFrameBits), 0u),
              "GpuFrame settings flag bits must be single bits and pairwise distinct");
} // namespace feature_bits

} // namespace

uint64_t SceneKernelFeatures(GpuSceneData const& data, MdlShaderCode const& code, bool textureFeedback)
{
    // Unknown bits stay set: only the features tested here can be absent.
    uint64_t features = kAllKernelFeatures;
    auto absent = [&](uint64_t bit, bool used) {
        if (!used) features &= ~bit;
    };
    // Curve prototypes keep their records in the spheres' array too.
    bool spheres = false, curves = false, cubics = false;
    for (auto const& prototype : data.prototypes) {
        spheres = spheres || prototype.info.x == kProtoSpheres;
        curves = curves || prototype.info.x == kProtoCurves;
        cubics = cubics || (prototype.info.x == kProtoCurves && prototype.attributes.z != kAttributeAbsent);
    }
    absent(kFeatureSpheres, spheres);
    absent(kFeatureCurves, curves);
    bool culling = false, neutralBackdrop = false, shadowCatcher = false;
    for (auto const& instance : data.instances) {
        culling = culling || (instance.info.y & kInstanceCullBackFaces) != 0u;
        neutralBackdrop = neutralBackdrop || (instance.info.y & kInstanceNeutralBackdrop) != 0u;
        shadowCatcher = shadowCatcher || (instance.info.y & kInstanceShadowCatcher) != 0u;
    }
    absent(kFeatureCulling, culling);
    absent(kFeatureNeutralBackdrop, neutralBackdrop);
    absent(kFeatureShadowCatcher, shadowCatcher);
    absent(kFeatureTransparentBackground, data.transparentBackground);
    absent(kFeatureCutouts, data.hasCutouts);
    absent(kFeatureLightLinking, data.lightLinking || data.shadowLinks);
    absent(kFeatureLightLobes, data.lightLobes);
    bool analytic = data.analyticLights > 0, shaped = false, textured = false, delta = false;
    for (auto const& light : data.lights) {
        analytic = analytic || light.info.x != kLightTriangle;
        shaped = shaped || (light.info.y & kLightShaped) != 0u;
        textured = textured || (light.info.y & kLightTextured) != 0u;
        delta = delta || light.info.x == kLightPoint || (light.info.x == kLightDistant && !(light.u.x > 0.0f));
    }
    absent(kFeatureAnalyticLights, analytic);
    absent(kFeatureShapedLights, shaped);
    absent(kFeatureTexturedLights, textured);
    absent(kFeatureMultipleDomes, data.environments.size() > 1);
    features &= MediaKernelFeatures(code.media, code.mediumScattering, KeepMediumGuiding());
    // Scattering media behind index-matched boundaries connect delta lights,
    // and with medium guiding (a frame setting) every other light: the latter
    // only where some material's boundary may be index-matched.
    bool mayMatchIndex = false;
    for (auto const& material : data.materials)
        mayMatchIndex = mayMatchIndex ||
                        (material.info.x == kMaterialMdl && (material.info.w & kMaterialMayMatchIndex) != 0u);
    absent(kFeatureMatchedBoundary,
           code.media && code.mediumScattering && (delta || (GpuMediumGuidingEnabled() && mayMatchIndex)));
    absent(kFeaturePhaseLobes, code.phaseLobes && code.mediumScattering);
    absent(kFeatureTextureFeedback, textureFeedback);
    absent(kFeatureMotion, data.motion);
    absent(kFeatureSamplingOptions, data.samplingOptions);
    // A vertex samples several lights where next-event estimation covers
    // every light of a small analytic table (PathTracer::allLightsEntries),
    // and with the dome in its own table.
    const size_t count = data.lights.size();
    const bool dome = data.lightAlias.size() > count && data.lightAlias[count].z > 0.0f;
    const bool everyLight = count > 0 && count == data.analyticLights && count <= kMaxAllLights &&
        count + (dome ? 1u : 0u) >= 2;
    absent(kFeatureFusedLights, everyLight || (count > 0 && dome && data.samplingOptions));
    bool dispersive = false;
    for (auto const& material : data.materials)
        dispersive = dispersive || (material.info.x == kMaterialMdl && (material.info.w & kMaterialDispersive) != 0u);
    absent(kFeatureDispersion, dispersive);
    bool thinWalls = false;
    for (auto const& material : data.materials)
        thinWalls = thinWalls || (material.info.x == kMaterialMdl && (material.info.w & kMaterialThinWall) != 0u);
    absent(kFeatureThinWalls, thinWalls);
    absent(kFeatureMnee, data.mnee);
    absent(kFeatureCausticPass, data.causticPass);
    absent(kFeatureReferenceTextures, data.referenceTextures);
    // The most texture coordinate sets a program reads: one for most scenes.
    features = WithKernelTextureSpaces(features, code.textureSpaces);
    if (data.causticPass && data.causticAim) features |= kFeatureCausticAim;
    if (data.causticSun) features |= kFeatureCausticAim | kFeatureCausticSun;
    if (data.volumes) features |= kFeatureVolumes;
    if (cubics) features |= kFeatureCubicCurves;
    if (data.volumes && HasVolumeMaterials(*data.volumes)) features |= kFeatureVolumeMaterials;
    return features;
}

uint64_t PredictedKernelFeatures(std::optional<prism::SceneOutlook> const& scene, bool media, bool materialCutouts,
                                 bool images, bool streaming, bool scattering, bool thinWalls, bool emitters,
                                 bool dispersive, bool mnee)
{
    const prism::SceneOutlook outlook = scene.value_or(prism::SceneOutlook{});
    uint64_t features = kAllKernelFeatures;
    auto absent = [&](uint64_t bit, bool used) {
        if (!used) features &= ~bit;
    };
    absent(kFeatureSpheres, outlook.spheres);
    absent(kFeatureCurves, outlook.curves);
    absent(kFeatureCulling, outlook.culling);
    absent(kFeatureCutouts, materialCutouts || outlook.shadowLinks);
    absent(kFeatureLightLinking, outlook.lightLinking);
    absent(kFeatureLightLobes, outlook.lightLobes);
    absent(kFeatureAnalyticLights, outlook.analyticLights);
    absent(kFeatureShapedLights, outlook.shapedLights);
    absent(kFeatureTexturedLights, outlook.texturedLights);
    absent(kFeatureMultipleDomes, outlook.domes > 1);
    features &= MediaKernelFeatures(media, scattering, KeepMediumGuiding());
    absent(kFeatureTextureFeedback, streaming && (images || outlook.textures));
    absent(kFeatureMotion, outlook.motion);
    absent(kFeatureNeutralBackdrop, outlook.neutralBackdrop);
    absent(kFeatureShadowCatcher, outlook.shadowCatchers);
    absent(kFeatureThinWalls, thinWalls);
    // prism:paths:separateDome (on by default) samples a dome that is not
    // black beside other lights in their own table: analytic lights, or the
    // triangles of emitting materials (SceneKernelFeatures, BuildGpuScene);
    // emissive spheres beside a dome are only known once the scene is built.
    const bool besideDome = outlook.domes > outlook.blackDomes && (outlook.analyticLights || emitters);
    absent(kFeatureSamplingOptions, besideDome);
    // A few analytic lights alone are all sampled at a vertex (SceneKernelFeatures, everyLight).
    const bool everyLight = !emitters && outlook.litLights >= 2 && outlook.litLights <= kMaxAllLights;
    absent(kFeatureFusedLights, besideDome || everyLight);
    absent(kFeatureDispersion, dispersive);
    // Scattering media behind index-matched boundaries are rare: a scene with one compiles its kernel again.
    absent(kFeatureMatchedBoundary, false);
    // So are media of two phase lobes.
    absent(kFeaturePhaseLobes, false);
    absent(kFeatureMnee, mnee);
    // And the caustic pass (off by default).
    absent(kFeatureCausticPass, false);
    // And the reference texture filter, a setting for tests and comparisons.
    absent(kFeatureReferenceTextures, false);
    // Known from the render settings (below).
    absent(kFeatureTransparentBackground, false);
    // Texture coordinate sets beyond the first are rare too.
    features = WithKernelTextureSpaces(features, 1u);
    // Whether a volume's material has a table or an emission is known once it has compiled.
    if (outlook.volumes && prism::volume::Supported()) features |= kFeatureVolumes;
    // Most curves are cubic: a scene of linear ones compiles its kernel again.
    if (outlook.curves) features |= kFeatureCubicCurves;
    return features;
}

uint64_t PredictedKernelFeatures(prism::VaryingEmitterSignal::Outlook const& notes, bool media, bool images,
                                 bool streaming, bool scattering)
{
    std::optional<prism::SceneOutlook> scene = notes.scene;
    // Honoured doubleSided culls single-sided geometry: present unless the
    // scene is known to have none (glTF and USD geometry are single-sided by
    // default).
    if (notes.settings && notes.settings->honorDoubleSided && !(scene && scene->doubleSidedOnly)) {
        if (!scene) scene = prism::SceneOutlook{};
        scene->culling = true;
    }
    if (notes.settings && !notes.settings->textureStreaming) streaming = false;
    // As MneeSceneEnabled decides it for the built scene.
    const bool mnee = notes.smoothGlass && !(notes.settings && !notes.settings->mnee) &&
        !(scene && (scene->lightLinking || scene->volumes)) && (notes.connectedEmission || (scene && scene->areaLights));
    // A guess at SceneManager::transparentBackground.
    const bool transparent = notes.settings && notes.settings->hiddenDome && (notes.interiors || notes.thinWalls);
    return PredictedKernelFeatures(scene, media, notes.cutouts, images, streaming, scattering, notes.thinWalls,
                                   notes.emitters || notes.varyingEmitters > 0, notes.dispersive, mnee) |
        (transparent ? uint64_t(kFeatureTransparentBackground) : 0u);
}

uint64_t MediaKernelFeatures(bool media, bool scattering, bool guiding)
{
    uint64_t features = kAllKernelFeatures;
    if (!media) features &= ~kFeatureMedia;
    if (!(media && scattering)) features &= ~kFeatureMediumScattering;
    if (!(media && scattering && guiding)) features &= ~kFeatureMediumGuiding;
    return features;
}

bool GpuMediumGuidingEnabled()
{
    static const bool enabled = [] {
        const char* value = std::getenv("PRISM_GPU_MEDIUM_GUIDING");
        return !(value && std::string_view(value) == "0");
    }();
    return enabled;
}

bool GpuMediumGuiding(bool requested)
{
    return requested && GpuMediumGuidingEnabled();
}

bool KeepMediumGuiding()
{
    static const bool omit = [] {
        const char* value = std::getenv("PRISM_GPU_OMIT_MEDIUM_GUIDING");
        return value && std::string_view(value) == "1";
    }();
    return GpuMediumGuidingEnabled() || !omit;
}

std::string KernelFeatureDefines(uint64_t features)
{
    std::string defines;
    for (auto const& feature : kKernelFeatures)
        if ((features & feature.bit) == 0u) defines += std::string("#define ") + feature.define + " 0\n";
    if ((features & kFeatureVolumes) != 0u) defines += "#define PRISM_FEATURE_VOLUMES 1\n";
    if ((features & kFeatureVolumeMaterials) != 0u) defines += "#define PRISM_FEATURE_VOLUME_MATERIALS 1\n";
    if ((features & kFeatureCubicCurves) != 0u) defines += "#define PRISM_FEATURE_CUBIC_CURVES 1\n";
    if ((features & kFeatureCausticAim) != 0u) defines += "#define PRISM_FEATURE_CAUSTIC_AIM 1\n";
    if ((features & kFeatureCausticSun) != 0u) defines += "#define PRISM_FEATURE_CAUSTIC_SUN 1\n";
    if (const uint32_t spaces = KernelTextureSpaces(features); spaces < 4u)
        defines += "#define PRISM_FEATURE_TEXTURE_SPACES " + std::to_string(spaces) + "\n";
    return defines;
}

std::string AbsentKernelFeatures(uint64_t features)
{
    std::string names;
    for (auto const& feature : kKernelFeatures)
        if ((features & feature.bit) == 0u) names += (names.empty() ? "" : ",") + std::string(feature.name);
    // The sets above the count the state fills.
    if (const uint32_t spaces = KernelTextureSpaces(features); spaces < 4u)
        names += (names.empty() ? "" : ",") + std::string("texture_spaces>") + std::to_string(spaces);
    return names.empty() ? "none" : names;
}

std::string KernelFeatureText(uint64_t features) { return std::format("{:x}", features); }

uint64_t ForcedKernelFeatures()
{
    static const uint64_t forced = []() -> uint64_t {
        const char* value = std::getenv("PRISM_GPU_KERNEL_FEATURES");
        if (!value || !*value) return 0u;
        const std::string_view text(value);
        uint64_t bits = 0;
        size_t start = 0;
        while (start <= text.size()) {
            const size_t end = std::min(text.find(',', start), text.size());
            std::string_view name = text.substr(start, end - start);
            const bool leaveOut = name.starts_with('-');
            if (leaveOut) name.remove_prefix(1);
            bool known = name.empty() || name == "none";
            if (name == "all") {
                bits |= kAllKernelFeatures;
                known = true;
            }
            if (name == "texture_spaces") {
                bits = leaveOut ? bits & ~kFeatureTextureSpaces : bits | kFeatureTextureSpaces;
                known = true;
            }
            for (auto const& feature : kKernelFeatures)
                if (name == feature.name) {
                    bits = leaveOut ? bits & ~feature.bit : bits | feature.bit;
                    known = true;
                }
            if (!known) std::cerr << "PrismRT: unknown kernel feature '" << name << "' in PRISM_GPU_KERNEL_FEATURES\n";
            start = end + 1;
        }
        return bits;
    }();
    return forced;
}

} // namespace prism::device::gpu
