#pragma once

// API-neutral flattening of a SceneManager into the buffers shared by the GPU
// devices. Every SceneManager placement becomes one top-level instance of a
// prototype (one bottom-level structure per distinct Geometry). Materials,
// textures and the environment become records that the kernels evaluate with
// the same mathematics as the CPU classes.

#include "core/internal_export.h"
#include "integrator/cpp/hlsl_math.h"
#include "shared/prism_gpu_types.h"
#include "integrator/lights.h"
#include "device/gpu/program_set_code.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class SceneManager;
class Material;

namespace prism::device {
struct LightTable;
}
namespace prism::volume { struct VolumeSet; }

namespace prism::device::gpu {

// What a prototype was built from: its Geometry's serial and content
// revision (Geometry::serial, Geometry::revision). Equal keys mean equal
// prototype geometry, so a device keeps what it built for the key (its
// bottom-level acceleration structure) across scene builds.
struct PrototypeKey {
    uint64_t serial = 0;
    uint64_t revision = 0;
    bool operator==(PrototypeKey const&) const = default;
};

struct PrototypeKeyHash {
    size_t operator()(PrototypeKey const& key) const noexcept
    {
        return std::hash<uint64_t>()(key.serial * 0x9e3779b97f4a7c15ull ^ key.revision);
    }
};

// Appends one triangle prototype's vertex attribute (`components` floats per
// vertex) to `array`: `vertices` entries from `source` (`sourceFloats`
// floats; a shorter array is padded with zeros), and returns its first entry
// (GpuPrototype.attributes), or kAttributeAbsent, appending nothing, when
// the mesh has none.
inline uint32_t AppendAttribute(std::vector<float>& array, size_t components, size_t vertices, float const* source,
                                size_t sourceFloats)
{
    if (sourceFloats == 0 || vertices == 0) return kAttributeAbsent;
    const size_t first = array.size() / components;
    array.resize(components * (first + vertices), 0.0f);
    std::copy_n(source, std::min(components * vertices, sourceFloats), array.data() + components * first);
    return uint32_t(first);
}

// Whether a vertex attribute (`floats` floats, `components` per vertex)
// shades exactly as an absent one, which reads as zeros: every float is +0.0,
// bit for bit. With `handedness` (tangents) the last component of each vertex
// may also be any non-negative value, since the kernels only test it for
// being negative. Meshes without texture coordinates hold such arrays: zero
// texture coordinates, and tangents of zero length.
inline bool ReadsAsAbsent(float const* source, size_t floats, size_t components, bool handedness)
{
    for (size_t i = 0; i < floats; ++i) {
        if (handedness && i % components == components - 1) {
            if (!(source[i] >= 0.0f)) return false;
            continue;
        }
        uint32_t bits;
        std::memcpy(&bits, source + i, sizeof bits);
        if (bits != 0u) return false;
    }
    return true;
}

struct GpuSceneData {
    // Geometry. Positions are packed float3 (bottom-level vertex input); the
    // other vertex attributes only for the prototypes that have them
    // (GpuPrototype.attributes).
    std::vector<float> positions, normals, texcoords, tangents;
    std::vector<uint32_t> indices; // per prototype, relative to its first vertex
    std::vector<GpuPrototype> prototypes;
    std::vector<float4> spheres;   // center, radius; then the curves' records (kProtoCurves)
    std::vector<GpuInstance> instances;
    // Row-major 3x4 object-to-world matrix per instance.
    std::vector<std::array<float, 12>> instanceTransforms;
    std::vector<uint32_t> primitiveMaterials;
    // Named primvars of triangle prototypes (GpuPrototype.info2), then those
    // of instances (GpuInstance.links.z, .w); the directory's scene data ids
    // are set by ApplyMdlShaderCode from the names.
    std::vector<float> primvarValues;
    std::vector<GpuPrimvar> primvars;
    std::vector<std::string> primvarNames;
    // Host only: the key of each prototype (in `prototypes` order), and how
    // many directory entries and values the prototypes' primvars take (the
    // instances' follow).
    std::vector<PrototypeKey> prototypeKeys;
    size_t prototypePrimvars = 0, prototypePrimvarValues = 0;
    // BuildGpuScene made it: prototypeKeys hold every prototype's key.
    bool keyed = false;

    // Shading.
    std::vector<GpuMaterial> materials;
    std::vector<GpuLegacyTexture> legacyTextures;
    std::vector<std::shared_ptr<const prism::TextureResource>> images;
    // MDL materials referenced by materials of kind MDL (info.y indexes this
    // list until ApplyMdlShaderCode replaces it by the dispatch index).
    std::vector<Material const*> mdlMaterials;
    std::vector<GpuMdlTexture> mdlTextures; // index 0 invalid
    std::vector<uint32_t> mdlTiles;
    std::vector<float> bsdfData;

    // Environment: one record per dome (at least one).
    std::vector<GpuEnvironment> environments;
    // Importance tables of the lat-long environments (GpuEnvironment.info3.x
    // offsets); those of a single map are shared between scene builds of
    // the same environment (devices upload them once).
    struct EnvironmentTables {
        std::vector<float> texelPdf; // EnvironmentMap::texelDensity
        std::vector<uint32_t> rowStart, columnStart; // EnvironmentMap::rowStart / columnStart
    };
    std::shared_ptr<const EnvironmentTables> environmentTables;

    // Lights (device/light_table.h): analytic lights first, then emissive
    // triangles; the alias table has one more entry for the domes.
    std::vector<LightRecord> lights;
    std::vector<float4> lightAlias;
    uint32_t analyticLights = 0;

    // Integrator settings of the SceneManager.
    // Some instance has a material that may transmit shadow rays.
    bool hasCutouts = true;
    // Light/shadow linking (GpuInstance.links); shadow links keep the
    // instances outside some shadow set off the opaque shadow query.
    bool lightLinking = false;
    bool lightLobes = false;      // LightTable::lobes (kFrameLightLobes)
    bool shadowLinks = false;
    int maxDepth = 32;
    int rouletteDepth = 4;
    bool environmentMis = true;
    // A sampling setting changes this scene's sampling (kFeatureSamplingOptions;
    // BuildGpuScene).
    bool samplingOptions = false;
    // Manifold next-event estimation runs (MneeSceneEnabled; kFeatureMnee, kFrameMnee).
    bool mnee = false;
    // SceneManager::transparentBackground (kFeatureTransparentBackground, kFrameTransparentBackground).
    bool transparentBackground = false;
    float backgroundLight = 0.0f; // LightTable::backgroundLight
    // The caustic pass runs (CausticPassSceneEnabled, on a device that traces
    // light paths; kFeatureCausticPass): its alias table at entry
    // causticAliasOffset of lightAlias (causticAliasCount entries) and the
    // lights' mass (LightTable::causticMass).
    bool causticPass = false;
    uint32_t causticAliasOffset = 0;
    uint32_t causticAliasCount = 0;
    float causticMass = 0.0f;
    // One of those lights is distant (kFeatureCausticSun).
    bool causticSun = false;
    // Its light paths may be aimed (kFeatureCausticAim; PRISM_CAUSTIC_AIM).
    // Where at is not known before the first frame that traces them
    // (GpuRenderDevice::AimLightPaths, causticAimKnown): the list of
    // CausticTargets from entry causticAimOffset of lightAlias (0: nowhere).
    bool causticAim = false;
    bool causticAimKnown = false;
    uint32_t causticAimOffset = 0;
    // Host only: the light paths of a round per camera sample with that list
    // (CausticPathsPerSample).
    float causticPathsPerSample = 1.0f;
    // The boxes around MNEE's glass (MneeGlassBoxes) at entry mneeBoxOffset
    // of lightAlias, a min and a max entry each (mneeBoxCount boxes); not
    // known (every seed segment may meet glass) without MNEE, with more
    // glass placements than the boxes cover, or with motion data.
    bool mneeBoxes = false;
    uint32_t mneeBoxOffset = 0;
    uint32_t mneeBoxCount = 0;
    bool filteredTextures = true;
    // Material textures filtered in software as on the CPU (GpuTextureFilter::Reference).
    bool referenceTextures = false;
    // Luminance weights of the scene's working space (light selection;
    // GpuFrame::color); BuildGpuScene sets them.
    std::array<float, 3> luminanceWeights{0.2126f, 0.7152f, 0.0722f};
    // The scale of media (SceneManager::metersPerUnit; GpuFrame::color.w).
    float metersPerUnit = 1.0f;
    // Host only: the scene radius the light table weighs lights with
    // (LightSceneRadius). The records of distant lights hold the scene's box only
    // where the caustic pass runs (ClearCausticBoxes), so that elsewhere a move
    // that shifts it makes no light table.
    float lightSceneRadius = 1.0f;
    // The record of each scene material in `materials` (host only: a
    // blurring render's light table, GpuMotion).
    std::unordered_map<Material const*, uint32_t> materialIndices;
    // The scene has motion data (SceneManager::hasMotion): its kernel reads
    // the pass's animation time (kFeatureMotion).
    bool motion = false;
    // Host only: some material's medium scatters (ApplyMdlShaderCode).
    bool mediumScattering = false;
    // Host only: the number of this build (BuildGpuScene), of no other.
    uint64_t build = 0;

    // Heterogeneous volumes (null: none), and the scattering events in them
    // per path (kFeatureVolumes; gpu_volumes.h).
    std::shared_ptr<const prism::volume::VolumeSet> volumes;
    int maxVolumeDepth = 0;

    std::vector<std::string> warnings;
    size_t triangleCount() const { return indices.size() / 3; }
};

// causticPass: the device traces the caustic pass's light paths (Vulkan, Metal).
// `previous`, a device's earlier build: when the prototypes are the same
// (their keys, in order), their geometry arrays move from it instead of being
// converted again, which leaves it without them. The result is the same
// either way.
PRISM_INTERNAL_API GpuSceneData BuildGpuScene(SceneManager& scene, bool causticPass = false,
                                              GpuSceneData* previous = nullptr);

// Ends lightAlias with the caustic pass's targets, and takes what goes with them:
// the number of light paths and, with distant lights, the choice of a light path's
// light and its mass (ChooseCausticLights).
PRISM_INTERNAL_API void SetCausticAim(GpuSceneData& data, std::vector<float4> const& targets);

// Updates `data` to what BuildGpuScene would make after only `placements` moved
// (SceneManager::moves). Returns nothing, with `data` unchanged, for emitters,
// flattened geometry, motion, MNEE and the caustic pass.
struct GpuMoves {
    std::vector<uint32_t> records;
    bool lights = false;
};
PRISM_INTERNAL_API std::optional<GpuMoves> MoveGpuInstances(SceneManager& scene, GpuSceneData& data,
                                                            std::vector<int> const& placements);

// The buffers a light table's GPU form fills (ApplyLightTable).
struct GpuLights {
    std::vector<LightRecord>& lights;
    std::vector<float4>& lightAlias;
    std::vector<GpuMaterial>& materials;
    std::vector<GpuInstance>& instances;
    std::vector<uint32_t>& primitiveMaterials;
};

// The GPU form of a light table (BuildGpuScene, and a blurring render's
// table: GpuMotion): its records (rect light textures as `image` indices,
// varying emitters naming their instance), its alias table, the emitter
// densities of the constant-emission materials (`materialIndex`), and the
// instances' per-primitive densities appended to the primitive material
// tables.
void ApplyLightTable(LightTable const& lights, GpuLights target,
                     std::function<uint32_t(std::shared_ptr<const prism::TextureResource> const&)> const& image,
                     std::function<std::optional<uint32_t>(Material const*)> const& materialIndex);

// Whether two scenes have the same prototype geometry (vertex data, indices,
// prototypes, spheres), so their per-prototype acceleration structures and
// geometry buffers can be kept. Placements and materials may differ. Equal
// prototype keys decide it at once (`a` may then be a build whose arrays
// moved on: BuildGpuScene's `previous`); otherwise the arrays are compared.
PRISM_INTERNAL_API bool SameGeometry(GpuSceneData const& a, GpuSceneData const& b);

// Records the MDL link unit in the scene data: dispatch indices and argument
// block offsets of MDL materials (invalid ones become magenta), and the MDL
// texture records (appending their images).
PRISM_INTERNAL_API void ApplyMdlShaderCode(GpuSceneData& data, MdlShaderCode const& code);

} // namespace prism::device::gpu
