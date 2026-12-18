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

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class SceneManager;
class Material;

namespace prism::device {
struct LightTable;
}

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

struct GpuSceneData {
    // Geometry. Positions are packed float3 (bottom-level vertex input).
    std::vector<float> positions, normals, texcoords, tangents;
    std::vector<uint32_t> indices; // per prototype, relative to its first vertex
    std::vector<GpuPrototype> prototypes;
    std::vector<float4> spheres;   // center, radius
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
    // The caustic pass runs (CausticPassSceneEnabled, on a device that traces
    // light paths; kFeatureCausticPass): its alias table at entry
    // causticAliasOffset of lightAlias (causticAliasCount entries) and the
    // lights' mass (LightTable::causticMass).
    bool causticPass = false;
    uint32_t causticAliasOffset = 0;
    uint32_t causticAliasCount = 0;
    float causticMass = 0.0f;
    // The boxes around MNEE's glass (MneeGlassBoxes) at entry mneeBoxOffset
    // of lightAlias, a min and a max entry each (mneeBoxCount boxes); not
    // known (every seed segment may meet glass) without MNEE, with more
    // glass placements than the boxes cover, or with motion data.
    bool mneeBoxes = false;
    uint32_t mneeBoxOffset = 0;
    uint32_t mneeBoxCount = 0;
    // The approximate preview's lights (LightTable::preview) at entry
    // previewLightOffset of lightAlias, 8 entries each (the record's 7 and
    // the sample point); none with motion data (a blurring render's table
    // replaces lightAlias at each instant).
    uint32_t previewLightOffset = 0;
    uint32_t previewLightCount = 0;
    bool filteredTextures = true;
    // Material textures filtered in software as on the CPU (GpuTextureFilter::Reference).
    bool referenceTextures = false;
    // Luminance weights of the scene's working space (light selection;
    // GpuFrame::color); BuildGpuScene sets them.
    std::array<float, 3> luminanceWeights{0.2126f, 0.7152f, 0.0722f};
    // The scale of media (SceneManager::metersPerUnit; GpuFrame::color.w).
    float metersPerUnit = 1.0f;
    // The record of each scene material in `materials` (host only: a
    // blurring render's light table, GpuMotion).
    std::unordered_map<Material const*, uint32_t> materialIndices;
    // The scene has motion data (SceneManager::hasMotion): its kernel reads
    // the pass's animation time (kFeatureMotion).
    bool motion = false;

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
