// BasisCurves prims: a curve prototype (round linear pieces, src/scene/
// curve_geometry.h) per prim, placed like standalone spheres.
#include "hydra/bridge/snapshot.h"
#include "scene/curve_conversion.h"
#include "scene/curve_geometry.h"
#include "usd/usd_curves_source.h"

#include "pxr/imaging/hd/basisCurvesSchema.h"
#include "pxr/imaging/hd/basisCurvesTopologySchema.h"
#include "pxr/imaging/hd/tokens.h"

#include <mutex>
#include <set>
#include <unordered_set>

namespace prism::hydra::bridge {

namespace {

// Each warning once per prim and process (snapshots rebuild often).
void _WarnOnce(std::string const &message)
{
    static std::mutex mutex;
    static std::set<std::string> warned;
    {
        std::lock_guard lock(mutex);
        if (!warned.insert(message).second) return;
    }
    TF_WARN("PrismRT: %s", message.c_str());
}

bool _ReadCurves(HdSceneIndexPrim const &prim, prism::usd::UsdCurvesSource *source)
{
    HdBasisCurvesSchema const schema = HdBasisCurvesSchema::GetFromParent(prim.dataSource);
    HdBasisCurvesTopologySchema const topology = schema.GetTopology();
    HdPrimvarsSchema const primvars = HdPrimvarsSchema::GetFromParent(prim.dataSource);
    if (!topology || !primvars) return false;
    if (auto counts = topology.GetCurveVertexCounts()) source->curveVertexCounts = counts->GetTypedValue(0.0f);
    if (auto indices = topology.GetCurveIndices()) source->curveIndices = indices->GetTypedValue(0.0f);
    if (auto basis = topology.GetBasis()) source->basis = basis->GetTypedValue(0.0f);
    if (auto type = topology.GetType()) source->type = type->GetTypedValue(0.0f);
    if (auto wrap = topology.GetWrap()) source->wrap = wrap->GetTypedValue(0.0f);
    source->points = _Primvar(primvars, HdPrimvarsSchemaTokens->points);
    source->widths = _Primvar(primvars, HdTokens->widths);
    source->normals = _Primvar(primvars, HdPrimvarsSchemaTokens->normals);
    static const std::unordered_set<std::string> geometryPrimvars = {
        "points", "normals", "widths", "velocities", "accelerations", "angularVelocities"};
    for (TfToken const &name : primvars.GetPrimvarNames()) {
        const std::string &text = name.GetString();
        if (geometryPrimvars.count(text) || text.find(':') != std::string::npos) continue;
        source->primvars.emplace_back(name, _Primvar(primvars, name));
    }
    return true;
}

} // namespace

bool _CurvesDescOf(HdSceneIndexPrim const &prim, SdfPath const &path, prism::CurvesDesc *desc,
                   std::vector<std::string> *warnings)
{
    prism::usd::UsdCurvesSource source;
    return _ReadCurves(prim, &source) && prism::usd::CurvesDescOf(source, path.GetString(), desc, warnings);
}

prism::curves::RefinedCurves _RefineCurves(HdSceneIndexPrim const &prim, SdfPath const &path, double defaultWidth)
{
    prism::CurvesDesc desc;
    std::vector<std::string> warnings;
    const bool ok = _CurvesDescOf(prim, path, &desc, &warnings);
    for (std::string const &warning : warnings) _WarnOnce(warning);
    if (!ok) return {};
    prism::curves::RefinedCurves refined;
    try {
        refined = prism::curves::Refine(desc, defaultWidth);
    } catch (std::exception const &error) {
        _WarnOnce("curves <" + path.GetString() + "> are skipped: " + error.what());
        return {};
    }
    for (std::string const &warning : refined.warnings)
        _WarnOnce("curves <" + path.GetString() + ">: " + warning);
    return refined;
}

bool _AppendCurves(HdSceneIndexBaseRefPtr const &sceneIndex,
                   SdfPath const &path, HdSceneIndexPrim const &prim,
                   MaterialService *materials, Snapshot *snapshot,
                   GfMatrix4d const &world, SdfPath const &instancerPath,
                   int instanceId,
                   std::vector<InstanceLevel> const &instanceChain,
                   TfTokenVector const &renderTags, bool attachPlacement)
{
    auto place = [&](Snapshot::Prototype const &prototype) {
        const unsigned int geomId = _AttachPrototype(snapshot, path, prototype, world);
        PrimKey const key{path, instancerPath};
        const int primId = _EnsurePrimId(snapshot, key);
        snapshot->geomToPrimId.emplace(geomId, primId);
        snapshot->geomToCoarseFaces.emplace(geomId, std::vector<int>{});
        snapshot->geomToInstanceId.emplace(geomId, instanceId);
        if (!instanceChain.empty())
            snapshot->geomToInstanceChain.emplace(geomId, instanceChain);
        if (instanceId >= 0) ++snapshot->instanceCount;
        _SetInstanceEnabled(snapshot, geomId, _PlacementEligible(
            sceneIndex, path, prim.dataSource, instanceChain, renderTags));
    };
    if (instanceId >= 0) {
        auto const cached = snapshot->prototypes.find(path);
        if (cached != snapshot->prototypes.end()) {
            place(cached->second);
            return true;
        }
    }

    prism::curves::RefinedCurves refined = _RefineCurves(prim, path, snapshot->defaultCurveWidth);
    if (refined.pieces.empty()) return false;

    const SdfPath materialPath = _MaterialPath(prim.dataSource, snapshot->bindingPurposes);
    if (!materialPath.IsEmpty())
        _RecordMaterialUser(snapshot, materialPath, path);
    Material *material = _DisplayMaterial(HdPrimvarsSchema::GetFromParent(prim.dataSource), path, snapshot);
    if (std::shared_ptr<Material> resolved = _ResolveMaterial(sceneIndex, materialPath, materials, snapshot))
        material = resolved.get();

    // Not pooled: curves are rebuilt with each scene build.
    auto storage = std::make_shared<PrototypeStorage>();
    auto curves = std::make_unique<CurveGeometry>(std::move(refined));
    storage->scene = rtcNewScene(snapshot->device);
    prism::SetSceneBvhQuality(storage->scene, snapshot->subdivision.bvhQuality);
    curves->setupEmbree(*snapshot->scene->device, storage->scene);
    rtcCommitScene(storage->scene);
    snapshot->estimatedGeometryBytes += curves->data.vertices.size() * sizeof(float) +
        curves->data.pieces.size() * sizeof(unsigned);
    storage->geometry = std::move(curves);
    ++snapshot->prototypeBuildCount;
    Geometry *geometry = storage->geometry.get();

    SceneManager::PlacementMaterialBinding binding;
    binding.fallback = material;
    Snapshot::Prototype prototype{storage->scene, geometry, {}, binding, 0, storage};
    snapshot->prototypes.emplace(path, prototype);
    if (attachPlacement) place(prototype);
    snapshot->geometries.emplace_back(storage, geometry);
    return true;
}

} // namespace prism::hydra::bridge
