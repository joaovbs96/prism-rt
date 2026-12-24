#pragma once

// Kernel features: parts of the
// path tracer that a GPU kernel or raygen shader compiles only for scenes
// that may use them (shaders/integrator/features.h). A scene without analytic
// spheres, cutouts or analytic lights, for example, gets a kernel without
// that code: smaller, with fewer registers and less state live across the
// material calls. A feature the scene might use stays compiled in, so the
// images are those of the full kernel.
//
// Adding a feature: a bit below, its row in kKernelFeatures
// (kernel_features.cpp), the scene test in SceneKernelFeatures, its
// prediction in PredictedKernelFeatures (and SceneOutlook), and
// #if PRISM_FEATURE_<NAME> around its shader code.

#include "core/internal_export.h"
#include "scene/varying_emitter_signal.h"

#include <cstdint>
#include <optional>
#include <string>

namespace prism::material { struct MdlShaderCode; }

namespace prism::device::gpu {

struct GpuSceneData;
using prism::material::MdlShaderCode;

enum KernelFeature : uint32_t {
    kFeatureSpheres = 1u << 0,          // PRISM_FEATURE_SPHERES: analytic spheres
    kFeatureCulling = 1u << 1,          // PRISM_FEATURE_CULLING: prism:geometry:honorDoubleSided
    kFeatureCutouts = 1u << 2,          // PRISM_FEATURE_CUTOUTS: shadow rays through non-opaque geometry
    kFeatureLightLinking = 1u << 3,     // PRISM_FEATURE_LIGHT_LINKING
    kFeatureLightLobes = 1u << 4,       // PRISM_FEATURE_LIGHT_LOBES: UsdLux diffuse/specular multipliers
    kFeatureAnalyticLights = 1u << 5,   // PRISM_FEATURE_ANALYTIC_LIGHTS
    kFeatureShapedLights = 1u << 6,     // PRISM_FEATURE_SHAPED_LIGHTS: UsdLuxShapingAPI, IES
    kFeatureTexturedLights = 1u << 7,   // PRISM_FEATURE_TEXTURED_LIGHTS
    kFeatureMultipleDomes = 1u << 8,    // PRISM_FEATURE_MULTIPLE_DOMES
    kFeatureMedia = 1u << 9,            // PRISM_FEATURE_MEDIA: random walks in media
    kFeatureTextureFeedback = 1u << 10, // PRISM_FEATURE_TEXTURE_FEEDBACK: texture streaming feedback
    kFeatureMotion = 1u << 11,          // PRISM_FEATURE_MOTION: motion blur's per-pass animation_time
    kFeatureMediumScattering = 1u << 12, // PRISM_FEATURE_MEDIUM_SCATTERING: media that scatter
    kFeatureMediumGuiding = 1u << 13,   // PRISM_FEATURE_MEDIUM_GUIDING: boundary probes, exit lights
    kFeatureSamplingOptions = 1u << 14, // PRISM_FEATURE_SAMPLING_OPTIONS: an opt-in sampling setting is on
    kFeatureDispersion = 1u << 15,      // PRISM_FEATURE_DISPERSION: some material's IOR disperses
    kFeatureMatchedBoundary = 1u << 20, // PRISM_FEATURE_MATCHED_BOUNDARY: scattering media with delta lights, or with medium guiding behind a boundary that may be index-matched
    kFeaturePhaseLobes = 1u << 19,      // PRISM_FEATURE_PHASE_LOBES: some medium's phase function has two lobes
    kFeatureFusedLights = 1u << 18,     // PRISM_FEATURE_FUSED_LIGHTS: some vertex may sample several lights
    kFeatureThinWalls = 1u << 21,       // PRISM_FEATURE_THIN_WALLS: shadow rays through smooth thin walls
    kFeatureMnee = 1u << 22,            // PRISM_FEATURE_MNEE: manifold next-event estimation through smooth glass
    kFeatureCausticPass = 1u << 23,     // PRISM_FEATURE_CAUSTIC_PASS: light paths of the caustic pass (kModeCaustic)
    kFeatureReferenceTextures = 1u << 24, // PRISM_FEATURE_REFERENCE_TEXTURES: the reference texture filter (gpuTextureFilter)
    kFeatureCurves = 1u << 25,          // PRISM_FEATURE_CURVES: round linear curves
    kFeatureVolumes = 1u << 26,         // PRISM_FEATURE_VOLUMES: density grids; not in kAllKernelFeatures
    kFeatureVolumeMaterials = 1u << 27, // PRISM_FEATURE_VOLUME_MATERIALS: coefficient tables, emission; as volumes
    kFeatureCubicCurves = 1u << 28,     // PRISM_FEATURE_CUBIC_CURVES: curves traced as cubics; not in kAllKernelFeatures
    kFeatureNeutralBackdrop = 1u << 29, // PRISM_FEATURE_NEUTRAL_BACKDROP: BackdropLightBounce::Neutral
    kFeatureShadowCatcher = 1u << 30,   // PRISM_FEATURE_SHADOW_CATCHER: InstanceDesc::shadowCatcher
    kFeatureTransparentBackground = 1u << 31, // PRISM_FEATURE_TRANSPARENT_BACKGROUND: RenderSettings::transparentBackground
    // PRISM_FEATURE_TEXTURE_SPACES, a count rather than a switch: the texture
    // coordinate sets the material state fills, minus one, in these two bits
    // (all set: every set, as the full kernel fills them).
    kFeatureTextureSpaces = 3u << 16,
};
constexpr uint32_t kFeatureTextureSpacesShift = 16u;

// The texture coordinate sets `features` fills (1 .. 4).
constexpr uint32_t KernelTextureSpaces(uint32_t features)
{
    return ((features & kFeatureTextureSpaces) >> kFeatureTextureSpacesShift) + 1u;
}
// `features` filling `spaces` sets (clamped to 1 .. 4).
constexpr uint32_t WithKernelTextureSpaces(uint32_t features, uint32_t spaces)
{
    const uint32_t count = spaces < 1u ? 1u : spaces > 4u ? 4u : spaces;
    return (features & ~kFeatureTextureSpaces) | ((count - 1u) << kFeatureTextureSpacesShift);
}
// Every feature but volumes and cubic curves: the full kernel. The volume code is only in the
// kernels of scenes with volumes: it needs the device's volume buffer and
// NanoVDB's headers (PRISM_ENABLE_OPENVDB).
constexpr uint32_t kAllKernelFeatures = ~uint32_t(kFeatureVolumes | kFeatureVolumeMaterials | kFeatureCubicCurves);

// The features a scene may use, from its GPU data after ApplyMdlShaderCode
// and its material code; textureFeedback: its textures may stream (the
// kernel then records texture feedback).
PRISM_INTERNAL_API uint32_t SceneKernelFeatures(GpuSceneData const& data, MdlShaderCode const& code,
                                                bool textureFeedback);

// The features SceneKernelFeatures will likely give a scene, predicted while
// it loads (the raygen prediction): `scene` is the
// front end's outlook (none: no lights, domes, spheres, curves or motion), `media`
// some program seen so far has a volume coefficient, `materialCutouts` some
// material may let shadow rays through, `images` the scene will have images
// (material, dome or light textures), `streaming` its textures stream,
// `thinWalls` some material is thin transmissive (Material::thinTransmissive),
// `emitters` some material may emit (its triangles join the light table),
// `dispersive` some material refracts with dispersion and `mnee` manifold
// next-event estimation will run.
PRISM_INTERNAL_API uint32_t PredictedKernelFeatures(std::optional<prism::SceneOutlook> const& scene, bool media,
                                                    bool materialCutouts, bool images, bool streaming,
                                                    bool scattering = true, bool thinWalls = false,
                                                    bool emitters = false, bool dispersive = false,
                                                    bool mnee = false);

// The same from all of a renderer's notes: the scene outlook, the render
// settings (culled back faces; texture streaming, which `streaming`, the
// device's own switch, also needs; manifold estimation; the transparent
// background) and the material notes
// (cutouts, thin walls, emitters, dispersion, smooth glass).
PRISM_INTERNAL_API uint32_t PredictedKernelFeatures(prism::VaryingEmitterSignal::Outlook const& notes, bool media,
                                                    bool images, bool streaming, bool scattering);

// The media features: `media` some material has a volume coefficient,
// `scattering` some material's scattering coefficient is not the constant
// zero, `guiding` the medium guiding code stays compiled in
// (KeepMediumGuiding). Each feature needs the one before it; the bits of
// the other features are set.
PRISM_INTERNAL_API uint32_t MediaKernelFeatures(bool media, bool scattering, bool guiding);

// Medium guiding (NeeSettings::mediumGuiding) runs on the GPU devices as on
// the CPU; PRISM_GPU_MEDIUM_GUIDING=0 turns it off on them whatever the
// setting.
PRISM_INTERNAL_API bool GpuMediumGuidingEnabled();

// Whether a GPU frame runs medium guiding: the setting (`requested`), unless
// PRISM_GPU_MEDIUM_GUIDING=0 (GpuMediumGuidingEnabled).
PRISM_INTERNAL_API bool GpuMediumGuiding(bool requested);

// Whether kernels keep the medium guiding code: yes, unless guiding cannot
// run (PRISM_GPU_MEDIUM_GUIDING=0) and PRISM_GPU_OMIT_MEDIUM_GUIDING=1 asks to
// leave it out. Opt-in:
// without the code (and the second path state it keeps live across the
// material calls) the driver may round the rest differently on the callable
// layout, so images can differ in the last bits.
PRISM_INTERNAL_API bool KeepMediumGuiding();

// The defines that compile the features absent from `features` out (and
// volumes in), for the head of a kernel or raygen source; empty for
// kAllKernelFeatures.
PRISM_INTERNAL_API std::string KernelFeatureDefines(uint32_t features);

// The absent features' names ("spheres,cutouts"), or "none".
PRISM_INTERNAL_API std::string AbsentKernelFeatures(uint32_t features);

// PRISM_GPU_KERNEL_FEATURES: features compiled in whatever the scene ("all",
// "none" (the default), or names as in AbsentKernelFeatures, comma
// separated; "all,-name" leaves one out). For measurements and as a fallback.
PRISM_INTERNAL_API uint32_t ForcedKernelFeatures();

} // namespace prism::device::gpu
