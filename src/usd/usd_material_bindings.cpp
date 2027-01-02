// The materials the standalone USD loader compiles: bound UsdShade networks
// as Hydra material data sources or referenced .mtlx files, and USDMesh's
// per-prim material lookups (usd_stage_mesh.h).
#include "usd/usd_stage_mesh.h"
#include "usd/loaded_prims.h"
#include "usd/open_stage.h"

#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/usd/colorSpaceAPI.h>
#include <pxr/usd/usdShade/utils.h>
#include <tbb/parallel_for.h>

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

/// Check if a material prim's subtree was composed from a .mtlx file
/// reference. If so, return the resolved file path.
static std::optional<std::string>
FindReferencedMtlxFile(const UsdPrim& materialPrim)
{
    auto primSpec = materialPrim.GetPrimStack();
    for (const auto& spec : primSpec) {
        SdfReferenceListOp refs;
        if (spec->HasField(SdfFieldKeys->References, &refs)) {

            auto processRefs = [&](const std::vector<SdfReference>& refList) -> std::optional<std::string> {
                for (const SdfReference& ref : refList) {
                    const std::string& assetPath = ref.GetAssetPath();
                    if (assetPath.ends_with(".mtlx")) {
                        SdfLayerHandle layer = spec->GetLayer();
                        if (layer) {
                            std::string resolved = layer->ComputeAbsolutePath(assetPath);
                            if (!resolved.empty()) return resolved;
                        }
                        return assetPath;
                    }
                }
                return std::nullopt;
            };

            if (auto r = processRefs(refs.GetExplicitItems()))  return r;
            if (auto r = processRefs(refs.GetPrependedItems())) return r;
            if (auto r = processRefs(refs.GetAppendedItems()))  return r;
        }
    }
    return std::nullopt;
}

/// Walk up the prim's ancestor chain looking for a .mtlx reference.
/// The reference is typically authored on a container Scope above the
/// individual material prims (e.g. /Pawn/Materials rather than
/// /Pawn/Materials/M_Pawn_Body_B).
static std::optional<std::string>
FindReferencedMtlxFileInAncestors(const UsdPrim& prim)
{
    UsdPrim current = prim;
    while (current.IsValid()) {
        if (auto result = FindReferencedMtlxFile(current))
            return result;
        current = current.GetParent();
    }
    return std::nullopt;
}

/// Check whether a material prim has MaterialX-originated UsdShade nodes
/// by looking at the "mtlx" render context surface output.
static bool
HasMtlxSurfaceOutput(const UsdShadeMaterial& material)
{
    const TfTokenVector contextVector = { TfToken("mtlx") };
    UsdShadeShader surfaceSource = material.ComputeSurfaceSource(contextVector);
    return static_cast<bool>(surfaceSource);
}

/// Whether geometry (a face subset: its mesh) is doubleSided, so that it binds
/// its material's back-surface variant (MaterialService::BackSurfaceVariant).
/// Analytic spheres are closed: as in the Hydra delegate, they keep the
/// material.
static bool
ShadesBackFaces(const UsdPrim& prim, UsdTimeCode time)
{
    const UsdPrim geometry = prim.IsA<UsdGeomSubset>() ? prim.GetParent() : prim;
    if (!geometry.IsA<UsdGeomGprim>() || geometry.IsA<UsdGeomSphere>()) return false;
    bool doubleSided = false;
    UsdGeomGprim(geometry).GetDoubleSidedAttr().Get(&doubleSided, time);
    return doubleSided;
}

// ---------------------------------------------------------------------------
// Collection: the materials bound to supported geometry
// ---------------------------------------------------------------------------

// The colour spaces of a network's parameters as UsdImaging's scene index
// gives them to the Hydra delegate (UsdImagingDataSourceAttributeColorSpace,
// OpenUSD 26.08), where the network builder below only copies authored
// colorSpace metadata. Colour and asset inputs take their prim's UsdUVTexture
// sourceColorSpace when one is authored (which then stops being a
// parameter, as there), else UsdColorSpaceAPI::ComputeColorSpaceName: the
// attribute's colorSpace, then the colorSpace of its prim and its ancestors.
// Other inputs carry none.
static void ResolveNetworkColorSpaces(UsdStagePtr const& stage, HdMaterialNetworkMap* networks)
{
    static const TfToken sourceColorSpace("sourceColorSpace");
    static const TfToken sourceInput("inputs:sourceColorSpace");
    static const TfToken typeNamePrefix("typeName");
    auto authoredSource = [](UsdPrim const& prim) {
        TfToken space;
        if (UsdAttribute attribute = prim.GetAttribute(sourceInput)) {
            VtValue value;
            if (attribute.Get(&value) && value.IsHolding<TfToken>()) space = value.UncheckedGet<TfToken>();
        }
        return space;
    };
    for (auto& [terminal, network] : networks->map) {
        for (HdMaterialNode& node : network.nodes) {
            UsdShadeShader shader(stage->GetPrimAtPath(node.path));
            if (!shader) continue;
            for (TfToken const& prefix : {SdfFieldKeys->ColorSpace, typeNamePrefix})
                node.parameters.erase(TfToken(SdfPath::JoinIdentifier(prefix, sourceColorSpace)));
            node.parameters.erase(sourceColorSpace);
            std::vector<TfToken> names;
            for (auto const& [name, value] : node.parameters)
                if (!SdfPath::StripPrefixNamespace(name.GetString(), SdfFieldKeys->ColorSpace).second &&
                    !SdfPath::StripPrefixNamespace(name.GetString(), typeNamePrefix).second)
                    names.push_back(name);
            for (TfToken const& name : names) {
                const TfToken key(SdfPath::JoinIdentifier(SdfFieldKeys->ColorSpace, name));
                UsdAttribute attribute;
                if (UsdShadeInput input = shader.GetInput(name))
                    for (UsdAttribute const& candidate : input.GetValueProducingAttributes())
                        if (UsdShadeUtils::GetType(candidate.GetName()) == UsdShadeAttributeType::Input &&
                            candidate.GetName() != sourceInput) {
                            attribute = candidate;
                            break;
                        }
                TfToken space;
                if (attribute && (attribute.GetRoleName() == SdfValueRoleNames->Color ||
                                  attribute.GetTypeName() == SdfValueTypeNames->Asset)) {
                    space = authoredSource(attribute.GetPrim());
                    if (space.IsEmpty()) space = UsdColorSpaceAPI::ComputeColorSpaceName(attribute);
                }
                if (space.IsEmpty()) node.parameters.erase(key);
                else node.parameters[key] = VtValue(space);
            }
        }
    }
}

// The data source of a material prim with `networkMap` under the mtlx render
// context (null: no node on its terminal `name`).
static HdContainerDataSourceHandle
MaterialDataSource(const UsdShadeMaterial& material, TfToken const& name, HdMaterialNetworkMap& networkMap)
{
    const TfToken mtlxContext("mtlx");
    const auto terminal = networkMap.map.find(name);
    if (terminal == networkMap.map.end() || terminal->second.nodes.empty()) return nullptr;
    ResolveNetworkColorSpaces(material.GetPrim().GetStage(), &networkMap);
    const HdDataSourceBaseHandle network =
        HdUtils::ConvertHdMaterialNetworkToHdMaterialNetworkSchema(networkMap);
    const HdDataSourceBaseHandle schema = HdMaterialSchema::BuildRetained(1, &mtlxContext, &network);
    // A referenced .mtlx document's colorspace, as the delegate's
    // MaterialXConfigAPI adapter publishes it (src/usd/mtlx_color_space.h).
    if (auto document = prism::usd::MtlxDocumentDataSource(
            prism::usd::MtlxDocumentColorSpace(material.GetPrim()))) {
        const TfToken names[] = {HdMaterialSchemaTokens->material, prism::usd::MtlxDocumentToken()};
        const HdDataSourceBaseHandle values[] = {schema, document};
        return HdRetainedContainerDataSource::New(2, names, values);
    }
    return HdRetainedContainerDataSource::New(HdMaterialSchemaTokens->material, schema);
}

// The material prim data source of a composed UsdShade network: the network
// as UsdImaging builds it (surface and displacement terminals), under the
// mtlx render context, which the material service reads first.
inline HdContainerDataSourceHandle
UsdMaterialDataSource(const UsdShadeMaterial& material, UsdTimeCode time)
{
    const TfTokenVector contexts{TfToken("mtlx")};
    const UsdShadeShader surface = material.ComputeSurfaceSource(contexts);
    if (!surface) return nullptr;
    prism::usd::CreateShaderRegistry();
    HdMaterialNetworkMap networkMap;
    UsdImagingBuildHdMaterialNetworkFromTerminal(surface.GetPrim(),
        HdMaterialTerminalTokens->surface, contexts, contexts, &networkMap, time);
    // Displacement, which the material service merges into the material
    // (AddDisplacementShader) and geometry is displaced by at load time.
    if (const UsdShadeShader displacement = material.ComputeDisplacementSource(contexts)) {
        // A terminal node that is not registered empties the whole map: the surface stays without it.
        HdMaterialNetworkMap displaced = networkMap;
        UsdImagingBuildHdMaterialNetworkFromTerminal(displacement.GetPrim(),
            HdMaterialTerminalTokens->displacement, contexts, contexts, &displaced, time);
        if (!displaced.map.empty()) networkMap = std::move(displaced);
    }
    return MaterialDataSource(material, HdMaterialTerminalTokens->surface, networkMap);
}

HdContainerDataSourceHandle UsdVolumeMaterialDataSource(const UsdShadeMaterial& material, UsdTimeCode time)
{
    const TfTokenVector contexts{TfToken("mtlx")};
    const UsdShadeShader volume = material.ComputeVolumeSource(contexts);
    if (!volume) return nullptr;
    prism::usd::CreateShaderRegistry();
    HdMaterialNetworkMap networkMap;
    UsdImagingBuildHdMaterialNetworkFromTerminal(volume.GetPrim(),
        HdMaterialTerminalTokens->volume, contexts, contexts, &networkMap, time);
    return MaterialDataSource(material, HdMaterialTerminalTokens->volume, networkMap);
}

// Why a material whose surface has no network fails to load. Empty: it has no surface output for
// this renderer (mtlx, else universal), or one with no connection, which UsdShade reads alike.
static std::string
SurfaceProblem(const UsdShadeMaterial& material)
{
    const TfToken mtlxContext("mtlx");
    const auto strictProblem = [&material](std::string const& reason) {
        prism::logging::ProblemScope problemScope(material.GetPath().GetString());
        prism::logging::ReportProblem("", reason, true);
        return std::string();
    };
    if (const UsdShadeShader surface = material.ComputeSurfaceSource({mtlxContext})) {
        // UsdImaging leaves out a terminal node that is not registered.
        TfToken id;
        surface.GetShaderId(&id);
        // A shader without an id on the universal output is another renderer's: only strict mode fails.
        const UsdShadeOutput mtlx = material.GetSurfaceOutput(mtlxContext);
        if (id.IsEmpty() && (!mtlx || UsdShadeUtils::GetValueProducingAttributes(mtlx, true).empty()))
            return strictProblem("its surface shader " + surface.GetPath().GetString() +
                                 " is not a MaterialX or UsdPreviewSurface shader");
        return prism::materials::UnknownSurfaceNode(surface.GetPath().GetString(), id.GetString());
    }
    for (const TfToken& context : {mtlxContext, UsdShadeTokens->universalRenderContext}) {
        const UsdShadeOutput output = material.GetSurfaceOutput(context);
        if (!output) continue;
        for (const UsdShadeConnectionSourceInfo& connected : output.GetConnectedSources())
            return "its surface output leads to " + connected.source.GetPath().GetString() + ", which has no shader";
        // Hydra cannot tell a connection to nothing from no connection: only strict mode fails.
        SdfPathVector targets;
        output.GetAttr().GetConnections(&targets);
        if (!targets.empty())
            return strictProblem("its surface output is connected to " + targets.front().GetString() +
                                 ", which does not exist");
    }
    return {};
}

std::map<SdfPath, UsdMaterialSource>
CollectBoundMaterials(const UsdStageRefPtr& stage,
                      std::vector<TfToken> const& bindingPurposes,
                      UsdTimeCode time,
                      UsdBindingCaches* bindingCaches)
{
    std::map<SdfPath, UsdMaterialSource> result;

    // Discover bindings on supported geometry first. Instance proxies and
    // point-instancer prototype subtrees remain included; no camera/frustum
    // test is involved, so offscreen shadow/reflection materials stay live.
    std::set<SdfPath> required;
    // The materials double-sided geometry binds (their back-surface variants).
    std::set<SdfPath> doubleSided;
    std::vector<UsdPrim> geometries;
    const auto predicate = UsdTraverseInstanceProxies(prism::usd_detail::LoadedPrims());
    for (const UsdPrim& geometry : UsdPrimRange(stage->GetPseudoRoot(), predicate)) {
        if (!geometry.IsA<UsdGeomMesh>() && !geometry.IsA<UsdGeomSphere>() && !geometry.IsA<UsdGeomCube>() &&
            !geometry.IsA<UsdGeomCylinder>() && !geometry.IsA<UsdGeomCone>() && !geometry.IsA<UsdGeomCapsule>() &&
            !geometry.IsA<UsdGeomPlane>() && !geometry.IsA<UsdGeomSubset>() && !geometry.IsA<UsdGeomBasisCurves>())
            continue;
        geometries.push_back(geometry);
    }
    UsdBindingCaches localCaches;
    UsdBindingCaches& caches = bindingCaches ? *bindingCaches : localCaches;
    for (TfToken const& purpose : BindingPurposes(bindingPurposes)) caches.For(purpose);
    struct Bound {
        SdfPath material;
        bool backFaces = false;
    };
    std::vector<Bound> bound(geometries.size());
    tbb::parallel_for(size_t(0), geometries.size(), [&](size_t i) {
        const UsdShadeMaterial material = ComputeBoundMaterialFor(geometries[i], bindingPurposes, &caches);
        if (material) bound[i] = {material.GetPath(), ShadesBackFaces(geometries[i], time)};
    });
    caches.resolved.reserve(geometries.size());
    for (size_t i = 0; i < geometries.size(); ++i) {
        caches.resolved.emplace(geometries[i].GetPath(), bound[i].material);
        if (bound[i].material.IsEmpty()) continue;
        required.insert(bound[i].material);
        if (bound[i].backFaces) doubleSided.insert(bound[i].material);
    }
    for (const SdfPath& materialPath : required) {
        const UsdPrim prim = stage->GetPrimAtPath(materialPath);
        UsdShadeMaterial material(prim);
        if (!material) continue;

        // The composed UsdShade network, as the Hydra delegate reads it; .mtlx
        // files referenced into the stage arrive this way too (usdMtlx).
        if (HasMtlxSurfaceOutput(material)) {
            if (auto source = UsdMaterialDataSource(material, time)) {
                if (UsdMaterialVerbose())
                    std::cout << "[MtlxCollect] UsdShade material: " << materialPath << "\n";
                using prism::materials::MaterialService;
                if (doubleSided.count(materialPath))
                    if (auto variant = MaterialService::BackSurfaceVariant(source, materialPath))
                        result[MaterialService::BackSurfaceVariantPath(materialPath)].dataSource = std::move(variant);
                result[materialPath].dataSource = std::move(source);
                continue;
            }
        }

        // A .mtlx file referenced into the stage, read directly.
        if (auto mtlxFile = FindReferencedMtlxFileInAncestors(prim)) {
            UsdMaterialSource source;
            source.mtlxFilePath = *mtlxFile;
            source.materialName = materialPath.GetName();
            if (UsdMaterialVerbose()) std::cout << "[MtlxCollect] Found referenced .mtlx: "
                      << source.mtlxFilePath << " at " << materialPath << "\n";
            result[materialPath] = std::move(source);
        } else if (std::string problem = SurfaceProblem(material); !problem.empty()) {
            result[materialPath].problem = std::move(problem);
        }
    }
    return result;
}

Material* USDMesh::boundMaterial(pxr::UsdPrim const& prim)
{
    if (!m_materialJob && m_mdl_material_lookup.empty()) return nullptr;
    pxr::SdfPath path;
    if (auto known = m_bindingCaches.resolved.find(prim.GetPath()); known != m_bindingCaches.resolved.end())
        path = known->second;
    else if (auto bound = ComputeBoundMaterialFor(prim, m_bindingPurposes, &m_bindingCaches))
        path = bound.GetPrim().GetPath();
    if (path.IsEmpty()) return nullptr;
    // Deferred materials: the bound material's placeholder.
    auto find = [&](pxr::SdfPath const& material) -> Material* {
        if (m_materialJob) return placeholder(material);
        auto it = m_mdl_material_lookup.find(material);
        return it == m_mdl_material_lookup.end() ? nullptr : materials.at(it->second);
    };
    // Double-sided geometry binds the back-surface variant where the
    // collection made one (CollectBoundMaterials).
    if (ShadesBackFaces(prim, m_options.time))
        if (Material* variant = find(prism::materials::MaterialService::BackSurfaceVariantPath(path))) return variant;
    return find(path);
}

Material* USDMesh::fallbackMaterial(pxr::UsdPrim const& prim)
{
    auto existing = m_fallbackByPath.find(prim.GetPath());
    if (existing != m_fallbackByPath.end()) return materials.at(existing->second);
    // Without displayColor: the delegate's fallback grey.
    Color3 color(0.5f, 0.5f, 0.5f);
    float opacity = 1.0f;
    bool primvarColor = false, primvarOpacity = false;
    prism::color::Matrix3 primvarMatrix = prism::color::kIdentity;
    const bool meshLike = !prim.IsA<pxr::UsdGeomSphere>();
    pxr::UsdGeomPrimvarsAPI primvars(prim);
    if (pxr::UsdGeomPrimvar pv = primvars.FindPrimvarWithInheritance(pxr::TfToken("displayColor")); pv) {
        pxr::VtValue value;
        if (pv.ComputeFlattened(&value, m_options.time) && value.IsHolding<pxr::VtVec3fArray>() &&
            !value.UncheckedGet<pxr::VtVec3fArray>().empty()) {
            auto const& c = value.UncheckedGet<pxr::VtVec3fArray>().front();
            // Its colour space as UsdImaging gives it to the delegate: the
            // attribute's colorSpace, else UsdColorSpaceAPI up the hierarchy.
            const prism::hydra::DisplayColorConversion conversion(
                m_options.materials.color.get(), pxr::UsdColorSpaceAPI::ComputeColorSpaceName(pv.GetAttr()).GetString(),
                m_options.materials.untaggedColors);
            color = conversion(Color3(c[0], c[1], c[2]));
            primvarColor = pv.GetInterpolation() != pxr::UsdGeomTokens->constant && meshLike;
            if (primvarColor) primvarMatrix = conversion.matrix();
        }
    }
    if (pxr::UsdGeomPrimvar pv = primvars.FindPrimvarWithInheritance(pxr::TfToken("displayOpacity")); pv) {
        pxr::VtValue value;
        if (pv.ComputeFlattened(&value, m_options.time) && value.IsHolding<pxr::VtFloatArray>() &&
            !value.UncheckedGet<pxr::VtFloatArray>().empty()) {
            const bool constant = pv.GetInterpolation() == pxr::UsdGeomTokens->constant;
            // Spheres take a constant opacity only.
            if (constant || meshLike) {
                opacity = value.UncheckedGet<pxr::VtFloatArray>().front();
                primvarOpacity = !constant;
            }
        }
    }
    int mat_id = static_cast<int>(materials.size());
    // The material with its texture, shared with the scene.
    struct Fallback {
        std::unique_ptr<ColorTexture> texture;
        std::unique_ptr<Diffuse> material;
    };
    auto fallback = std::make_shared<Fallback>();
    fallback->texture = std::make_unique<ColorTexture>(color);
    if (primvarColor || primvarOpacity || prism::hydra::NormalizeFallbackOpacity(opacity) < 1.0f)
        fallback->material = std::make_unique<prism::hydra::FallbackMaterial>(fallback->texture.get(), opacity,
                                                                              primvarColor, primvarOpacity,
                                                                              primvarMatrix);
    else
        fallback->material = std::make_unique<Diffuse>(fallback->texture.get());
    Material* material = fallback->material.get();
    materials[mat_id] = material;
    m_ownedByPointer.emplace(material, std::shared_ptr<Material>(fallback, material));
    m_fallbackByPath.emplace(prim.GetPath(), mat_id);
    return materials.at(mat_id);
}

std::vector<pxr::UsdGeomSubset> USDMesh::faceSubsets(pxr::UsdPrim const& prim)
{
    std::vector<pxr::UsdGeomSubset> result;
    if (!prim.IsA<pxr::UsdGeomMesh>()) return result;
    for (pxr::UsdGeomSubset const& subset : pxr::UsdGeomSubset::GetAllGeomSubsets(pxr::UsdGeomImageable(prim))) {
        pxr::TfToken elementType;
        subset.GetElementTypeAttr().Get(&elementType);
        if (elementType == pxr::UsdGeomTokens->face) result.push_back(subset);
    }
    return result;
}

std::vector<Material*> USDMesh::subsetMaterials(pxr::UsdPrim const& prim)
{
    std::vector<Material*> result;
    for (pxr::UsdGeomSubset const& subset : faceSubsets(prim)) result.push_back(boundMaterial(subset.GetPrim()));
    return result;
}
