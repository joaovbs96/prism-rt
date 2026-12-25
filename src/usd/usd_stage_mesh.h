#pragma once

// First: windows.h, included by later headers, defines `interface`, a
// token of the Hydra material network schema.
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/utils.h>

// STD Lib deps
#include <iostream>
#include <fstream>
#include <atomic>
#include <OpenImageIO/hash.h>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif
#include <filesystem>
#include <iomanip>
#include <array>
#include <map>
#include <set>
#include <memory>
#include <string>
#include <string_view>
#include <optional>
#include <vector>
#include <mutex>
#include <span>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <tbb/parallel_for.h>

// Open USD Deps
#include <pxr/pxr.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/sphere.h>
#include <pxr/usd/usdGeom/basisCurves.h>
#include <pxr/usd/usdGeom/nurbsCurves.h>
#include <pxr/usd/usdGeom/cube.h>
#include <pxr/usd/usdGeom/cylinder.h>
#include <pxr/usd/usdGeom/cone.h>
#include <pxr/usd/usdGeom/capsule.h>
#include <pxr/usd/usdGeom/plane.h>
#include <pxr/usd/usdGeom/gprim.h>
#include <pxr/usd/usdGeom/subset.h>
#include <pxr/usd/usdSkel/binding.h>
#include <pxr/usd/usdSkel/cache.h>
#include <pxr/usd/usdSkel/root.h>
#include <pxr/usd/usdSkel/skeletonQuery.h>
#include <pxr/usd/usdSkel/skinningQuery.h>
#include <pxr/usd/usdSkel/utils.h>
#include "mesh/implicit_mesh.h"
#include <pxr/imaging/geomUtil/capsuleMeshGenerator.h>
#include <pxr/imaging/geomUtil/coneMeshGenerator.h>
#include <pxr/imaging/geomUtil/cuboidMeshGenerator.h>
#include <pxr/imaging/geomUtil/cylinderMeshGenerator.h>
#include <pxr/imaging/geomUtil/planeMeshGenerator.h>
#include <pxr/imaging/pxOsd/meshTopology.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/xformCache.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/tokens.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/reference.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/ar/resolverContext.h>
#include <pxr/usd/ar/resolverContextBinder.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/matrix4f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/quath.h>
#include <pxr/base/gf/quatf.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/vt/array.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/tf/stringUtils.h>

// Hydra / hdMtlx deps for UsdShade -> MaterialX recovery
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialNetwork2Interface.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdMtlx/hdMtlx.h>
#include <pxr/usdImaging/usdImaging/materialParamUtils.h>

// MaterialX deps
#include <MaterialXCore/Document.h>
#include <MaterialXFormat/XmlIo.h>
#include <MaterialXFormat/Util.h>
#include "material/materialx/captured_material.h"

PXR_NAMESPACE_USING_DIRECTIVE
namespace mx = MaterialX;

#include <prism/scene.h>
#include <prism/usd.h>

// internal deps
#include "scene/geometry.h"
#include "hydra/fallback_material.h"
#include "material/mdl/mdl_material.h"
#include "material/materialx/usd_network.h"
#include "usd/material_service/material_service.h"
#include "core/load_profile.h"
#include "core/utf8_path.h"
#include "material/materialx/prepared_template.h"
#include "material/materialx/cached_document.h"
#include "material/materialx/preview_surface.h"
#include "renderer/render_defaults.h"
#include "motion/motion.h"
#include "mesh/mesh_conversion.h"
#include "scene/scene_internal.h"
#include "usd/gf_convert.h"
#include "usd/open_stage.h"
#include "usd/usd_mesh_source.h"
#include "usd/mtlx_color_space.h"

// ============================================================================
// MaterialX material recovery from USD stages
// ============================================================================

// Binding resolution caches for the prims of one stage, which USD
// recommends when resolving the bindings of many prims
// (UsdShadeMaterialBindingAPI::ComputeBoundMaterial): each ancestor's direct
// and collection bindings are read once, and each collection's membership
// query is built once, instead of again for every prim below them. A
// BindingsCache entry holds one purpose's bindings, so there is one cache
// per purpose; the collection queries do not depend on the purpose. Valid
// while the stage is not edited (the loader only reads it).
struct UsdBindingCaches {
    std::map<TfToken, std::unique_ptr<UsdShadeMaterialBindingAPI::BindingsCache>> bindings;
    UsdShadeMaterialBindingAPI::CollectionQueryCache collections;
    // The bound material (or the empty path) of each prim CollectBoundMaterials resolved.
    std::unordered_map<SdfPath, SdfPath, SdfPath::Hash> resolved;

    // Safe from several threads once each purpose has its cache.
    UsdShadeMaterialBindingAPI::BindingsCache* For(TfToken const& purpose)
    {
        if (auto found = bindings.find(purpose); found != bindings.end()) return found->second.get();
        auto& cache = bindings[purpose];
        if (!cache) cache = std::make_unique<UsdShadeMaterialBindingAPI::BindingsCache>();
        return cache.get();
    }
};

// The purposes a list of binding purposes stands for: full, then allPurpose when empty.
inline std::vector<TfToken> const& BindingPurposes(std::vector<TfToken> const& purposes)
{
    static const std::vector<TfToken> defaults{UsdShadeTokens->full, UsdShadeTokens->allPurpose};
    return purposes.empty() ? defaults : purposes;
}

// The material bound for the first of `purposes` with a binding (the empty
// token is allPurpose), as Hydra resolves UsdRenderSettings
// materialBindingPurposes. Empty `purposes`: full, then allPurpose.
// `caches` (optional): the stage's binding caches, for resolving many prims.
inline UsdShadeMaterial ComputeBoundMaterialFor(UsdPrim const& prim,
                                                std::vector<TfToken> const& purposes,
                                                UsdBindingCaches* caches = nullptr)
{
    for (TfToken const& purpose : BindingPurposes(purposes)) {
        UsdRelationship binding;
        const UsdShadeMaterialBindingAPI api(prim);
        UsdShadeMaterial material = caches
            ? api.ComputeBoundMaterial(caches->For(purpose), &caches->collections, purpose, &binding)
            : api.ComputeBoundMaterial(purpose, &binding);
        if (!material) continue;
        if (purpose.IsEmpty()) return material;
        // ComputeBoundMaterial falls back to allPurpose bindings; here only
        // bindings of this purpose count (material:binding:<purpose> or
        // material:binding:collection:<purpose>:<name>).
        const std::vector<std::string> parts = TfStringSplit(binding.GetName(), ":");
        const bool collection = parts.size() > 2 && parts[2] == "collection";
        const std::string bound = collection ? (parts.size() == 5 ? parts[3] : std::string())
                                             : (parts.size() == 3 ? parts[2] : std::string());
        if (bound == purpose.GetString()) return material;
    }
    return UsdShadeMaterial(UsdPrim());
}

// The calling thread's logger shows "mdl" debug output (PRISM_MDL_VERBOSE).
inline bool UsdMaterialVerbose() { return prism::logging::Debug("mdl"); }

/// A bound material prim as the loader compiles it: its composed UsdShade
/// network as a Hydra material data source (which the material service of
/// the Hydra delegate compiles), or a .mtlx file referenced into the stage
/// that has no such network.
struct UsdMaterialSource {
    HdContainerDataSourceHandle dataSource; // prim data source with a `material` schema
    std::string mtlxFilePath;               // otherwise: the referenced .mtlx file
    std::string materialName;               // and its material node
    std::string problem;                    // otherwise: why its surface output gives no shader
};

// The materials bound to the stage's supported geometry, by material prim
// (usd_material_bindings.cpp).
PRISM_USD_INTERNAL_API std::map<SdfPath, UsdMaterialSource>
CollectBoundMaterials(const UsdStageRefPtr& stage,
                      std::vector<TfToken> const& bindingPurposes = {},
                      UsdTimeCode time = UsdTimeCode::Default(),
                      UsdBindingCaches* bindingCaches = nullptr);

// The material prim data source of a volume material's network
// (materials::ReadVolumeMaterial), or null: it has no MaterialX volume output.
HdContainerDataSourceHandle UsdVolumeMaterialDataSource(const UsdShadeMaterial& material, UsdTimeCode time);

// Mesh sources of gprims for the shared conversion (usd_primvars.cpp).
namespace prism::usd_detail {
// What UsdSkel moves of a mesh, in the mesh's own space.
struct SkinnedMesh {
    pxr::VtVec3fArray points;
    prism::usd::UsdPrimvarData normals;  // the authored ones; empty: none, or none that UsdSkel can skin
};
using SkinnedMeshes = std::unordered_map<pxr::SdfPath, SkinnedMesh, pxr::SdfPath::Hash>;

// A mesh's authored normals: primvars:normals takes precedence over normals (UsdGeomPointBased).
prism::usd::UsdPrimvarData ReadNormals(pxr::UsdGeomMesh const& mesh, pxr::UsdTimeCode time);
std::optional<prism::usd::UsdMeshSource> MeshSourceFromUsd(pxr::UsdGeomMesh const& mesh, pxr::UsdTimeCode time,
                                                          SkinnedMesh const* skinned = nullptr);
bool IsImplicitSurface(pxr::UsdPrim const& prim);
std::optional<prism::usd::UsdMeshSource> ImplicitMeshSource(pxr::UsdPrim const& prim, pxr::UsdTimeCode time);
} // namespace prism::usd_detail

// ============================================================================
// USDMesh — loads geometry + detects and compiles MaterialX materials
//
// Every gprim becomes its own placement, as in the Hydra delegate: polygon
// meshes in world space; refined, displaced and instanced meshes (native
// instances and PointInstancers) as prototypes placed by Embree instances.
// ============================================================================

class USDMesh : public Mesh {
public:
    struct LoadOptions {
        // Material bindings resolve for the first of these purposes that has
        // one (UsdRenderSettings materialBindingPurposes; empty: full, then
        // allPurpose).
        std::vector<pxr::TfToken> bindingPurposes;
        pxr::UsdTimeCode time = pxr::UsdTimeCode::Default();
        // Motion blur: an open shutter (with a numeric time) samples the
        // gprims' transforms, points and instances over it (collectMotion).
        prism::Shutter shutter;
        // Purposes rendered besides default (UsdRenderSettings
        // includedPurposes); empty: render.
        std::vector<pxr::TfToken> includedPurposes;
        // The renderer's options for the material service (compile policy,
        // workers, cache directory); its MaterialX paths are the
        // constructor's. Default: the environment's.
        prism::RendererOptions renderer = prism::RendererOptions::FromEnvironment();
        // The colour management materials convert into, the SSS fallback and
        // the cache directory (the renderer's). Without a colour management:
        // those of `renderer`.
        prism::MaterialSettings materials;
        // Material outputs declared for every material (the scene's
        // SceneOptions::materialOutputs): compiled after the materials, apart
        // from them (MaterialService::ResolveOutputs).
        std::vector<prism::MaterialOutputDesc> materialOutputs;
        // The bound MaterialX materials compile on a thread of their own while the gprims are
        // read and the scene is emitted and committed: placements bind a placeholder per
        // material until finishMaterials resolves them (prism::usd's commit barrier).
        bool deferMaterials = false;
        // Shadow catchers besides those of the stage's primvars (prism::usd::LoadOptions::shadowCatchers).
        std::vector<pxr::SdfPath> shadowCatchers;
    };

    // What the id AOVs and light linking need to know about a placement, and
    // whether it is a shadow catcher.
    struct PlacementIds {
        int primId = -1;
        int instanceId = -1;
        pxr::SdfPath path;                        // the prim (an instance proxy for native instances)
        // The PointInstancers that draw it from a prototype elsewhere, innermost first.
        std::vector<pxr::SdfPath> instancers;
        bool shadowCatcher = false;
    };

    size_t sphereCount() const { return m_spherePlacements.size(); }
    size_t meshPlacementCount() const { return m_meshPlacements.size(); }
    size_t curvePlacementCount() const { return m_curvePlacements.size(); }
    bool hasShadowCatchers() const { return m_shadowCatchers; }
    // Placements that render (visible, of an included purpose).
    size_t renderablePlacementCount() const;

    // Light and shadow link categories of a placement's prim (its light and
    // shadow categories).
    using LinkCategories = std::function<void(PlacementIds const&, std::vector<std::string>*,
                                              std::vector<std::string>*)>;

    // A place a UsdLux light shines from.
    struct LightPlacement {
        pxr::GfMatrix4d world{1.0};
        std::vector<pxr::GfMatrix4d> worldSamples;  // at each motion time
    };
    struct PlacedLight {
        pxr::UsdPrim prim;                          // for a native instance: the prototype's
        pxr::SdfPath path;                          // the prim of the first placement (an instance proxy)
        std::vector<LightPlacement> placements;
    };
    // The stage's lights with a visible placement, placed as the gprims are: where they are
    // authored, or once per visible instance of the prototypes they lie in.
    static std::vector<PlacedLight> placeLights(pxr::UsdStageRefPtr const& stage, pxr::UsdTimeCode time,
                                                std::vector<double> const& motionTimes);

    // Adds the loaded prims to `scene` (src/usd/usd_loader.cpp): the
    // materials, a mesh per shape (one per prim; instanced prims share it), an
    // instance per placement in traversal order, and the analytic spheres (a
    // prototype per radius). The scene's commit converts them as this loader
    // did: polygon meshes baked into world space, refined, displaced and
    // instanced meshes as prototypes placed by Embree instances.
    // `overrides`: scene materials that replace the bound ones of the
    // placements at or under a prim path (prism::usd::LoadOptions::
    // materialOverrides; the longest matching path wins).
    void emit(prism::Scene& scene, LinkCategories const& categories,
              std::vector<std::pair<pxr::SdfPath, prism::MaterialId>> const& overrides = {});

    // LoadOptions::deferMaterials: the materials still compile (emit added them to the scene as
    // pending materials).
    bool materialsDeferred() const { return m_materialJob != nullptr; }
    // Waits for the deferred materials and completes `scene` (emitted by emit) as an undeferred
    // load would have emitted it: a scene material per compiled material, named and with the
    // outputs of that load, and the placements of unbound materials on their fallbacks.
    PRISM_USD_INTERNAL_API void finishMaterials(prism::Scene& scene);

    // Basic constructor — no MDL/MaterialX support, uses displayColor fallback
    USDMesh(const std::filesystem::path& file_path)
        : USDMesh(file_path, nullptr, "", "")
    {}

    // Full constructor with MDL/MaterialX material support.
    USDMesh(const std::filesystem::path& file_path,
            mdl::Context* mdl_context,
            const std::string& mx_libraries_path,
            const std::string& mx_mdl_path,
            std::vector<pxr::TfToken> bindingPurposes = {})
        : USDMesh(file_path, mdl_context, mx_libraries_path, mx_mdl_path,
                  LoadOptions{std::move(bindingPurposes)})
    {}

    USDMesh(const std::filesystem::path& file_path,
            mdl::Context* mdl_context,
            const std::string& mx_libraries_path,
            const std::string& mx_mdl_path,
            LoadOptions options)
        : m_bindingPurposes(options.bindingPurposes), m_options(std::move(options))
    {
        pxr::UsdStageRefPtr stage = prism::usd::OpenStage(prism::Utf8(file_path));
        if (!stage) {
            std::cerr << "Failed to open USD file: " << std::quoted(prism::Utf8(file_path)) << "\n";
            return;
        }
        std::cout << "Successfully opened USD stage: " << std::quoted(prism::Utf8(file_path)) << "\n";
        load(stage, mdl_context, mx_libraries_path, mx_mdl_path);
    }

    USDMesh(pxr::UsdStageRefPtr const& stage,
            mdl::Context* mdl_context,
            const std::string& mx_libraries_path,
            const std::string& mx_mdl_path,
            LoadOptions options)
        : m_bindingPurposes(options.bindingPurposes), m_options(std::move(options))
    {
        if (stage) load(stage, mdl_context, mx_libraries_path, mx_mdl_path);
    }

private:
    // Placements alone (placeLights): no stage is loaded.
    explicit USDMesh(pxr::UsdTimeCode time)
        : m_options{.time = time, .renderer = prism::RendererOptions{}},
          m_xformCache(std::make_unique<pxr::UsdGeomXformCache>(time))
    {}

    PRISM_USD_INTERNAL_API void load(pxr::UsdStageRefPtr const& stage, mdl::Context* mdl_context,
              const std::string& mx_libraries_path, const std::string& mx_mdl_path);

    // Phase 1's material service and bound materials (usd_stage_mesh.cpp); kept until
    // finishMaterials when the materials are deferred.
    struct MaterialJob;
    std::shared_ptr<MaterialJob> m_materialJob;
    // Deferred materials: the placeholder of a bound material prim, or null.
    Material* placeholder(SdfPath const& material) const;
    // The bound materials from the service (after its Prefetch), as the placements bind them.
    void resolveMaterials(MaterialJob& job);
    // A loader material's scene material, added the first time (`ids`: the scene's so far).
    prism::MaterialId sceneMaterial(prism::Scene& scene, Material* material,
                                    std::map<Material const*, prism::MaterialId>& ids);

    // ── Geometry ────────────────────────────────────────────────────────────

    // A mesh of the scene: a gprim's mesh source, shared by the placements
    // of an instanced gprim (point instancing, native instances).
    struct Shape {
        pxr::UsdPrim prim;
        std::shared_ptr<const prism::usd::UsdMeshSource> source;
        bool instanced = false;             // placed by Embree instances even with one placement
        // GeomSubset material slots by coarse face (0: the mesh's material;
        // s > 0: the faces covered by the face subsets coverSets[s - 1], in
        // subset order); empty: no subsets. A placement's material for a slot
        // is that of the last of its subsets with a material: a subset without
        // one leaves the faces as the earlier subsets assigned them, as in the
        // Hydra delegate.
        std::vector<int32_t> faceSlots;
        std::vector<std::vector<int>> coverSets;
        // Deforming meshes: the points at each motion time (collectMotion), and
        // the normals of the skinned ones that have them.
        std::shared_ptr<const std::vector<pxr::VtVec3fArray>> pointSamples, normalSamples;
    };
    struct MeshPlacement {
        size_t shape = 0;
        pxr::GfMatrix4d world{1.0};
        // Moving placements: the world transform at each motion time.
        std::vector<pxr::GfMatrix4d> worldSamples;
        Material* material = nullptr;
        // The bound materials of the prim's face subsets (null: unbound), the
        // material slots after the mesh's own.
        std::vector<Material*> subsetMaterials;
        bool enabled = true;
        PlacementIds ids;
        std::shared_ptr<const InstancePrimvars> instancePrimvars;
        pxr::SdfPath gprim;  // whose fallback material replaces an unbound one (deferred materials)
    };
    // The materials of a mesh placement's slots: its own, then per cover set the last of the
    // set's subsets with a material.
    std::vector<Material*> slotMaterials(MeshPlacement const& placement) const;
    // An instance level of a placement: a PointInstancer (the instance's
    // index into its arrays) or a native instance (its instance prim).
    struct InstanceLevel {
        pxr::UsdPrim instancer;
        int sourceIndex = -1;
        bool native = false;
        pxr::SdfPath path;  // in the scene (an instance proxy's inside native instances)
    };
    // A placement of a prim's local space in the world.
    struct Instance {
        pxr::GfMatrix4d toWorld{1.0};
        int instanceId = -1;                // within its chain of instancers
        int instancers = -1;                // that chain (instancerChain); -1: none
        std::vector<InstanceLevel> chain;   // outer to inner
        // Native instancing: the prototype root and its instance proxy path.
        pxr::SdfPath prototypeRoot, proxyRoot;
        pxr::SdfPath proxyOf(pxr::SdfPath const& path) const
        {
            return prototypeRoot.IsEmpty() ? path : path.ReplacePrefix(prototypeRoot, proxyRoot);
        }
    };
    struct PointInstancerData {
        pxr::VtVec3fArray positions, scales;
        pxr::VtQuathArray orientations;
        pxr::VtQuatfArray orientationsf;
        pxr::VtIntArray protoIndices;
        std::vector<bool> mask;
        // Motion passes: the instance transforms (velocities and angular
        // velocities applied; UsdGeomPointInstancer::
        // ComputeInstanceTransformsAtTime without prototype transforms).
        pxr::VtMatrix4dArray transforms;
        bool computed = false;
        // Instance-rate primvars (vertex or varying interpolation).
        struct Column { std::string name; int components = 0; std::vector<float> values; };
        std::vector<Column> primvars;
    };

    pxr::GfMatrix4d localTransform(pxr::UsdPrim const& prim, bool* resets) const;

    PointInstancerData const& instancerData(pxr::UsdGeomPointInstancer const& instancer);

    // The instance transform of a PointInstancer's source index, composed as
    // the Hydra delegate composes its instancer primvars (scale, rotation,
    // then translation).
    static pxr::GfMatrix4d instanceTransform(PointInstancerData const& data, int index);

    // The placements of a prim's local space: one per instance of the
    // PointInstancer prototypes and native prototypes it lies in (nested
    // levels multiply). *instanced is false for prims outside prototypes.
    std::vector<Instance> const& placementsOf(pxr::UsdPrim const& prim, bool* instanced, int depth = 0);

    // Instance-rate primvars of a placement for MDL scene data lookups:
    // every level contributes, inner levels over outer ones. PointInstancer
    // levels give their vertex/varying primvars at the instance's index;
    // native instances the constant primvars the instance inherits (the
    // primvars UsdImaging gives native instancers).
    std::shared_ptr<const InstancePrimvars> instancePrimvars(std::vector<InstanceLevel> const& chain);

    // Whether a placement is visible, with every PointInstancer of its chain.
    bool visible(pxr::UsdPrim const& prim, std::vector<InstanceLevel> const& chain) const;

    // Whether a placement renders: visible and of an included purpose.
    bool eligible(pxr::UsdPrim const& prim, std::vector<InstanceLevel> const& chain) const;

    // Whether a placement is a shadow catcher (shadow_catcher.h, LoadOptions::shadowCatchers).
    bool isShadowCatcher(PlacementIds const& ids, pxr::UsdPrim const& prim, std::vector<InstanceLevel> const& chain);

    // The number of a chain of instancers: its outer levels' number (-1: none)
    // and its innermost instancer, listed prototype or native prototype. Kept
    // over motion passes.
    int instancerChain(int outer, pxr::SdfPath const& instancer);

    // The prim id of a (prim, chain of instancers) pair: as the Hydra delegate
    // numbers the prims it places, in traversal order.
    int primId(pxr::SdfPath const& path, int instancers);

    // The bound MaterialX material of a prim, or null.
    Material* boundMaterial(pxr::UsdPrim const& prim);

    // The fallback material of a gprim without one: displayColor and
    // displayOpacity (inherited constant ones too), one per prim.
    Material* fallbackMaterial(pxr::UsdPrim const& prim);

    // The face GeomSubsets of a mesh, in order.
    static std::vector<pxr::UsdGeomSubset> faceSubsets(pxr::UsdPrim const& prim);

    // The bound materials of a placement's face subsets (faces outside the
    // subsets, and those of unbound subsets, keep the mesh's material).
    std::vector<Material*> subsetMaterials(pxr::UsdPrim const& prim);

    size_t shapeFor(pxr::UsdPrim const& prim, bool instanced);
    void readShape(Shape& shape);

    // A shape's mesh for the scene: views of its Vt arrays, which the scene
    // holds through the shared source.
    static prism::MeshDesc MeshDescOf(Shape const& shape, std::vector<double> const& motionTimes = {});

    // The skinned points and normals of a mesh bound to a skeleton (UsdSkel),
    // at the load time; null for other meshes.
    prism::usd_detail::SkinnedMesh const* skinnedMesh(pxr::UsdPrim const& prim);

    // UsdSkel skinning of the meshes under each SkelRoot at the load time
    // (UsdSkelCache; the stage is not edited). Skinned points and normals are
    // computed in skeleton space and brought into each mesh's own space, so
    // the mesh keeps its transform. Blend shapes are not applied.
    void skinMeshes(pxr::UsdStageRefPtr const& stage);

    void skinMeshesAt(pxr::UsdStageRefPtr const& stage, pxr::UsdTimeCode time, pxr::UsdGeomXformCache& xformCache,
                      prism::usd_detail::SkinnedMeshes* skinned);

    void addGprim(pxr::UsdPrim const& prim);

    // Finds the PointInstancers' prototypes; returns the roots to traverse: the stage's and
    // its native prototypes.
    std::vector<pxr::UsdPrim> collectPrototypeRoots(pxr::UsdStageRefPtr const& stage);

    void collectGeometry(pxr::UsdStageRefPtr const& stage);

    // ── Motion (docs/motion_blur.md)
    //
    // With an open shutter, the placements' transforms and the deforming
    // meshes' points at uniform times over it (prism::usd::
    // MotionSampleTimes): a pass over the gprims per time for the
    // transforms (PointInstancer instances by ComputeInstanceTransformsAtTime
    // from the frame time, with velocities and angular velocities), and
    // UsdGeomPointBased::ComputePointsAtTimes (velocities, accelerations,
    // motion:blurScale) or UsdSkel skinning per time for the points. What
    // does not change over the shutter keeps its one instant.
    using PlacementKey = std::pair<int, int>;  // prim id, instance id

    void transformPass(pxr::UsdTimeCode time, std::vector<pxr::UsdPrim> const& roots,
                       std::map<PlacementKey, pxr::GfMatrix4d>* worlds);

    void collectMotion(pxr::UsdStageRefPtr const& stage, std::vector<pxr::UsdPrim> const& roots);

    struct SpherePlacement {
        float radius;
        pxr::GfMatrix4d world;
        Material* material;
        bool enabled = true;
        PlacementIds ids;
        std::shared_ptr<const InstancePrimvars> instancePrimvars;
        std::vector<pxr::GfMatrix4d> worldSamples;  // moving: at each motion time
        pxr::SdfPath gprim;  // whose fallback material replaces an unbound one (deferred materials)
    };
    std::vector<SpherePlacement> m_spherePlacements;

    void captureSphere(const pxr::UsdGeomSphere& sphere, const pxr::GfMatrix4d& transform, Material* material,
                       bool enabled, PlacementIds ids, std::shared_ptr<const InstancePrimvars> primvars);

    // BasisCurves: a description per prim (shared by its instances) and
    // their placements, as spheres.
    std::vector<std::shared_ptr<const prism::CurvesDesc>> m_curves;
    std::map<pxr::SdfPath, size_t> m_curvesOfPrim;  // index into m_curves, or SIZE_MAX: skipped
    struct CurvePlacement {
        size_t curves;
        pxr::GfMatrix4d world;
        Material* material;
        PlacementIds ids;
        std::shared_ptr<const InstancePrimvars> instancePrimvars;
        std::vector<pxr::GfMatrix4d> worldSamples;  // moving: at each motion time
        pxr::SdfPath gprim;
    };
    std::vector<CurvePlacement> m_curvePlacements;
    // The prim's description (read once); SIZE_MAX when it cannot render.
    size_t curvesFor(pxr::UsdPrim const& prim);

    std::vector<std::shared_ptr<Material>> m_owned_materials;
    // Every material this loader made (compiled and fallback), for the scene.
    std::map<Material const*, std::shared_ptr<Material>> m_ownedByPointer;
    std::map<SdfPath, int>                    m_mdl_material_lookup;
    std::map<SdfPath, int>                    m_fallbackByPath;
    bool                                      m_shadowCatchers = false;
    std::map<SdfPath, pxr::VtValue>           m_catcherValues;  // the shadow catcher primvar of each prim asked for
    std::vector<pxr::TfToken>                 m_bindingPurposes;
    // The loaded stage's binding caches: the material scan and the
    // placements resolve the same prims' bindings.
    UsdBindingCaches                          m_bindingCaches;
    LoadOptions                               m_options;
    // Outputs compiled apart from their material (LoadOptions::materialOutputs).
    std::map<Material const*, std::shared_ptr<const prism::MaterialOutputs>> m_materialOutputs;
    std::unique_ptr<pxr::UsdGeomXformCache>   m_xformCache;
    std::vector<std::unique_ptr<Shape>>       m_shapes;
    std::map<pxr::SdfPath, size_t> m_shapeIndex;
    std::vector<MeshPlacement>                m_meshPlacements;
    std::map<pxr::SdfPath, std::vector<std::pair<pxr::UsdPrim, int>>> m_prototypeRoots;
    std::unordered_map<pxr::SdfPath, PointInstancerData, pxr::SdfPath::Hash> m_instancerData;
    std::unordered_map<pxr::SdfPath, std::pair<bool, std::vector<Instance>>, pxr::SdfPath::Hash> m_placementCache;
    std::map<std::pair<int, pxr::SdfPath>, int> m_instancerChains;
    std::map<std::pair<pxr::SdfPath, int>, int> m_primIds;
    prism::usd_detail::SkinnedMeshes m_skinnedMeshes;
    // Motion: the sample times (offsets from the load time; empty: none),
    // a transform pass running, and the frame time it samples from.
    std::vector<double> m_motionTimes;
    bool m_motionPass = false;
    pxr::UsdTimeCode m_motionBase;
};
