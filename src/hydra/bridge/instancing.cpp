// Instancers: placement expansion, the cached placement inputs and their change detection,
// placement transforms along an instancing chain, and the snapshot's motion inputs.
#include "hydra/bridge/snapshot.h"
#include "mesh/mesh_conversion.h"
#include "motion/motion.h"
#include "motion/motion_layer.h"
#include "motion/motion_render.h"
#include "usd/gf_convert.h"
#include "usd/usd_volume.h"

#include "pxr/base/gf/quatd.h"
#include "pxr/base/gf/quatf.h"
#include "pxr/base/gf/quath.h"
#include "pxr/base/tf/stringUtils.h"
#include "pxr/imaging/hd/instancedBySchema.h"
#include "pxr/imaging/hd/instancerTopologySchema.h"
#include "pxr/imaging/hd/primvarSchema.h"
#include "pxr/imaging/hd/tokens.h"

#include <algorithm>
#include <functional>
#include <optional>

namespace prism::hydra::bridge {

template<class T>
bool _ArrayValue(VtValue const &value, int index, T *result)
{
    if (!value.IsHolding<VtArray<T>>() || index < 0) return false;
    VtArray<T> const &a = value.UncheckedGet<VtArray<T>>();
    if (static_cast<size_t>(index) >= a.size()) return false;
    *result = a[index];
    return true;
}

// The transform of a prototype, a prim or a nested instancer, up to its root's parent. UsdImaging gives a
// native instancer no xform: its instance transforms already include the enclosing prototype root's.
GfMatrix4d _PrototypeTransform(HdSceneIndexBaseRefPtr const &scene, SdfPath const &prototype,
    HdContainerDataSourceHandle const &source, SdfPath const &root, float time = 0.0f)
{
    HdInstancerTopologySchema const topology = HdInstancerTopologySchema::GetFromParent(source);
    if (topology && topology.GetInstanceLocations()) return GfMatrix4d(1.0);
    return _RelativeTransform(scene, prototype, root.GetParentPath(), time);
}

std::vector<InstancePlacement> _InstancePlacements(
    HdSceneIndexBaseRefPtr const &scene, SdfPath const &prototypePath,
    HdContainerDataSourceHandle const &prototypeDataSource, int depth)
{
    std::vector<InstancePlacement> result;
    if (depth > 16) {
        TF_WARN("PrismRT: instancing depth exceeds 16 at <%s>", prototypePath.GetText());
        return result;
    }
    HdInstancedBySchema instancedBy =
        HdInstancedBySchema::GetFromParent(prototypeDataSource);
    if (!instancedBy || !instancedBy.GetPaths()) return result;
    const VtArray<SdfPath> paths = instancedBy.GetPaths()->GetTypedValue(0.0f);
    const VtArray<SdfPath> roots = instancedBy.GetPrototypeRoots()
        ? instancedBy.GetPrototypeRoots()->GetTypedValue(0.0f)
        : VtArray<SdfPath>();
    for (size_t p = 0; p < paths.size(); ++p) {
        HdSceneIndexPrim instancerPrim = scene->GetPrim(paths[p]);
        HdInstancerTopologySchema topology =
            HdInstancerTopologySchema::GetFromParent(instancerPrim.dataSource);
        if (!topology) continue;
        const SdfPath topologyPrototype =
            p < roots.size() && !roots[p].IsEmpty() ? roots[p] : prototypePath;
        const VtArray<int> indices =
            topology.ComputeInstanceIndicesForProto(topologyPrototype);
        // Keep prototype hierarchy transforms local to this instancing level.
        // The current instancer's world placement is supplied below, either
        // directly or by its recursively computed parent placement.
        GfMatrix4d const prototypeToRoot = _PrototypeTransform(
            scene, prototypePath, prototypeDataSource, topologyPrototype);
        HdPrimvarsSchema primvars =
            HdPrimvarsSchema::GetFromParent(instancerPrim.dataSource);
        const VtValue translations = _Primvar(
            primvars, HdInstancerTokens->instanceTranslations).value;
        const VtValue rotations = _Primvar(
            primvars, HdInstancerTokens->instanceRotations).value;
        const VtValue scales = _Primvar(
            primvars, HdInstancerTokens->instanceScales).value;
        const VtValue transforms = _Primvar(
            primvars, HdInstancerTokens->instanceTransforms).value;
        std::vector<InstancePlacement> local;
        std::unordered_map<int, int> duplicateOccurrences;
        for (size_t ordinal = 0; ordinal < indices.size(); ++ordinal) {
            int const sourceIndex = indices[ordinal];
            if (sourceIndex < 0) continue;
            GfMatrix4d transform(1.0);
            GfVec3f v3f;
            GfVec3d v3d;
            if (_ArrayValue(translations, sourceIndex, &v3f) ||
                (_ArrayValue(translations, sourceIndex, &v3d) &&
                 (v3f = GfVec3f(v3d), true))) {
                GfMatrix4d m(1.0); m.SetTranslate(GfVec3d(v3f)); transform = m * transform;
            }
            GfQuatf qf; GfQuath qh; GfQuatd qd; GfVec4f qv;
            GfMatrix4d rotation(1.0);
            bool hasRotation = false;
            if (_ArrayValue(rotations, sourceIndex, &qf)) {
                rotation.SetRotate(GfQuatd(qf)); hasRotation = true;
            } else if (_ArrayValue(rotations, sourceIndex, &qh)) {
                rotation.SetRotate(GfQuatd(qh)); hasRotation = true;
            } else if (_ArrayValue(rotations, sourceIndex, &qd)) {
                rotation.SetRotate(qd); hasRotation = true;
            } else if (_ArrayValue(rotations, sourceIndex, &qv)) {
                rotation.SetRotate(GfQuatd(qv[0], qv[1], qv[2], qv[3])); hasRotation = true;
            }
            if (hasRotation) transform = rotation * transform;
            if (_ArrayValue(scales, sourceIndex, &v3f) ||
                (_ArrayValue(scales, sourceIndex, &v3d) &&
                 (v3f = GfVec3f(v3d), true))) {
                GfMatrix4d m(1.0); m.SetScale(GfVec3d(v3f)); transform = m * transform;
            }
            GfMatrix4d m4d; GfMatrix4f m4f;
            if (_ArrayValue(transforms, sourceIndex, &m4d)) transform = m4d * transform;
            else if (_ArrayValue(transforms, sourceIndex, &m4f))
                transform = GfMatrix4d(m4f) * transform;
            InstancePlacement placement;
            placement.transform = prototypeToRoot * transform;
            placement.instancerPath = paths[p];
            // HdxPickHit::instanceIndex is a mixed-radix ordinal into each
            // prototype's instance-indices array, not the authored source id.
            placement.instanceId = static_cast<int>(ordinal);
            placement.chain.push_back({paths[p], sourceIndex,
                static_cast<int>(ordinal), static_cast<int>(indices.size()),
                duplicateOccurrences[sourceIndex]++});
            local.push_back(std::move(placement));
        }
        const bool hasParent = bool(
            HdInstancedBySchema::GetFromParent(instancerPrim.dataSource));
        std::vector<InstancePlacement> parents = _InstancePlacements(
            scene, paths[p], instancerPrim.dataSource, depth + 1);
        if (!hasParent) {
            GfMatrix4d const instancerWorld = _WorldTransform(scene, paths[p]);
            for (InstancePlacement placement : local) {
                placement.transform *= instancerWorld;
                result.push_back(std::move(placement));
            }
        } else {
            for (InstancePlacement const &parent : parents) {
                for (InstancePlacement const &child : local) {
                    InstancePlacement nested = child;
                    nested.transform = child.transform * parent.transform;
                    nested.instanceId = parent.instanceId *
                        static_cast<int>(indices.size()) + child.instanceId;
                    nested.chain = parent.chain;
                    nested.chain.insert(nested.chain.end(),
                        child.chain.begin(), child.chain.end());
                    // Keep the innermost instancer as the immediate owner of
                    // the prototype; the full outer-to-inner chain is retained
                    // separately for selection translation and diagnostics.
                    result.push_back(std::move(nested));
                }
            }
        }
    }
    return result;
}

// Cache the captured instancers and the prototype relationships, including
// zero-placement prototypes. Only retained data sources reach this worker.
void _CachePlacementInputs(HdSceneIndexBaseRefPtr const &index, Snapshot *snapshot,
    std::unordered_set<SdfPath, SdfPath::Hash> const *affected)
{
    AccumulateMilliseconds timing{snapshot->lastInputMetadataMilliseconds};
    std::unordered_set<SdfPath, SdfPath::Hash> all;
    if (!affected) {
        snapshot->instancerInputs.clear();
        snapshot->prototypeDependencies.clear();
        snapshot->prototypeDependencyPaths.clear();
        snapshot->prototypeInstancerPaths.clear();
        snapshot->instancerPrototypeUsers.clear();
        for (auto const &[path, storage] : snapshot->prototypes) all.insert(path);
        affected = &all;
    }
    std::unordered_map<SdfPath, HdContainerDataSourceHandle, SdfPath::Hash> captured;
    auto input = [&](SdfPath const &path) {
        auto [it, added] = captured.try_emplace(path);
        if (added) it->second = index->GetPrim(path).dataSource;
        return it->second;
    };
    for (auto const &prototype : *affected) {
        ++snapshot->lastInputMetadataPrototypesVisited;
        if (auto previous = snapshot->prototypeDependencyPaths.find(prototype);
            previous != snapshot->prototypeDependencyPaths.end()) {
            for (auto const &path : previous->second) {
                auto it = snapshot->prototypeDependencies.find(path);
                if (it == snapshot->prototypeDependencies.end()) continue;
                it->second.erase(prototype);
                if (it->second.empty()) snapshot->prototypeDependencies.erase(it);
            }
            snapshot->prototypeDependencyPaths.erase(previous);
        }
        if (auto previous = snapshot->prototypeInstancerPaths.find(prototype);
            previous != snapshot->prototypeInstancerPaths.end()) {
            for (auto const &path : previous->second) {
                auto it = snapshot->instancerPrototypeUsers.find(path);
                if (it == snapshot->instancerPrototypeUsers.end()) continue;
                it->second.erase(prototype);
                if (it->second.empty()) {
                    snapshot->instancerPrototypeUsers.erase(it);
                    snapshot->instancerInputs.erase(path);
                }
            }
            snapshot->prototypeInstancerPaths.erase(previous);
        }
        if (!snapshot->prototypes.contains(prototype)) continue;
        auto ancestors = [&](SdfPath path) {
            while (!path.IsEmpty() && path != SdfPath::AbsoluteRootPath()) {
                snapshot->prototypeDependencies[path].insert(prototype);
                snapshot->prototypeDependencyPaths[prototype].insert(path);
                path = path.GetParentPath();
            }
        };
        ancestors(prototype);
        std::unordered_set<SdfPath, SdfPath::Hash> visited;
        std::function<void(SdfPath const &, int)> collect = [&](SdfPath const &path, int depth) {
            if (depth > 16 || !visited.insert(path).second) return;
            auto const by = HdInstancedBySchema::GetFromParent(input(path));
            if (!by || !by.GetPaths()) return;
            for (auto const &instancer : by.GetPaths()->GetTypedValue(0.0f)) {
                snapshot->instancerInputs[instancer] = input(instancer);
                snapshot->instancerPrototypeUsers[instancer].insert(prototype);
                snapshot->prototypeInstancerPaths[prototype].insert(instancer);
                ancestors(instancer);
                collect(instancer, depth + 1);
            }
        };
        collect(prototype, 0);
    }
}

bool _SamePlacementData(HdDataSourceBaseHandle const &a, HdDataSourceBaseHandle const &b,
    uint64_t *scanned)
{
    if (a == b) return true;
    if (!a || !b) return false;
    if (auto ac = HdContainerDataSource::Cast(a)) {
        auto bc = HdContainerDataSource::Cast(b);
        if (!bc) return false;
        auto names = ac->GetNames(), other = bc->GetNames();
        std::sort(names.begin(), names.end()); std::sort(other.begin(), other.end());
        if (names != other) return false;
        for (auto const &name : names)
            if (!_SamePlacementData(ac->Get(name), bc->Get(name), scanned)) return false;
        return true;
    }
    if (auto av = HdVectorDataSource::Cast(a)) {
        auto bv = HdVectorDataSource::Cast(b);
        if (!bv || av->GetNumElements() != bv->GetNumElements()) return false;
        for (size_t i = 0; i < av->GetNumElements(); ++i)
            if (!_SamePlacementData(av->GetElement(i), bv->GetElement(i), scanned)) return false;
        return true;
    }
    auto av = HdSampledDataSource::Cast(a), bv = HdSampledDataSource::Cast(b);
    if (!av || !bv) return false;
    auto const left = av->GetValue(0.0f), right = bv->GetValue(0.0f);
    if (left.IsArrayValued()) *scanned += left.GetArraySize();
    return left == right;
}

bool _InstanceTransformToken(TfToken const &name)
{
    return name == HdInstancerTokens->instanceTranslations ||
        name == HdInstancerTokens->instanceRotations ||
        name == HdInstancerTokens->instanceScales ||
        name == HdInstancerTokens->instanceTransforms;
}

template<class T>
bool _ChangedInstanceArray(VtValue const &a, VtValue const &b,
    std::unordered_set<int> *changed, uint64_t *scanned)
{
    if (!a.IsHolding<VtArray<T>>() || !b.IsHolding<VtArray<T>>()) return false;
    auto const &left = a.UncheckedGet<VtArray<T>>(), &right = b.UncheckedGet<VtArray<T>>();
    const size_t count = std::max(left.size(), right.size());
    *scanned += count;
    for (size_t i = 0; i < count; ++i)
        if (i >= left.size() || i >= right.size() || left[i] != right[i])
            changed->insert(static_cast<int>(i));
    return true;
}

bool _ChangedInstanceInputs(HdContainerDataSourceHandle const &oldSource,
    HdContainerDataSourceHandle const &newSource, std::unordered_set<int> *changed,
    uint64_t *scanned)
{
    if (!oldSource || !newSource) return false;
    auto names = oldSource->GetNames(), other = newSource->GetNames();
    std::sort(names.begin(), names.end()); std::sort(other.begin(), other.end());
    if (names != other) return false;
    for (auto const &name : names)
        if (name != HdPrimvarsSchemaTokens->primvars &&
            !_SamePlacementData(oldSource->Get(name), newSource->Get(name), scanned)) return false;
    auto oldVars = HdPrimvarsSchema::GetFromParent(oldSource);
    auto newVars = HdPrimvarsSchema::GetFromParent(newSource);
    if (!oldVars || !newVars) return false;
    names = oldVars.GetContainer()->GetNames(); other = newVars.GetContainer()->GetNames();
    std::sort(names.begin(), names.end()); std::sort(other.begin(), other.end());
    if (names != other) return false;
    for (auto const &name : names) {
        if (!_InstanceTransformToken(name)) {
            if (!_SamePlacementData(oldVars.GetContainer()->Get(name),
                    newVars.GetContainer()->Get(name), scanned)) return false;
            continue;
        }
        auto const a = _Primvar(oldVars, name), b = _Primvar(newVars, name);
        if (a.interpolation != b.interpolation) return false;
        if (a.value.IsEmpty() && b.value.IsEmpty()) continue;
        if (!(_ChangedInstanceArray<GfVec3f>(a.value, b.value, changed, scanned) ||
              _ChangedInstanceArray<GfVec3d>(a.value, b.value, changed, scanned) ||
              _ChangedInstanceArray<GfQuatf>(a.value, b.value, changed, scanned) ||
              _ChangedInstanceArray<GfQuath>(a.value, b.value, changed, scanned) ||
              _ChangedInstanceArray<GfQuatd>(a.value, b.value, changed, scanned) ||
              _ChangedInstanceArray<GfVec4f>(a.value, b.value, changed, scanned) ||
              _ChangedInstanceArray<GfMatrix4f>(a.value, b.value, changed, scanned) ||
              _ChangedInstanceArray<GfMatrix4d>(a.value, b.value, changed, scanned))) return false;
    }
    return true;
}

GfMatrix4d _InstanceSourceTransform(HdContainerDataSourceHandle const &source, int index, float time = 0.0f)
{
    auto primvars = HdPrimvarsSchema::GetFromParent(source);
    auto translations = _Primvar(primvars, HdInstancerTokens->instanceTranslations, time).value;
    auto rotations = _Primvar(primvars, HdInstancerTokens->instanceRotations, time).value;
    auto scales = _Primvar(primvars, HdInstancerTokens->instanceScales, time).value;
    auto transforms = _Primvar(primvars, HdInstancerTokens->instanceTransforms, time).value;
    GfMatrix4d result(1.0), matrix(1.0);
    GfVec3f v; GfVec3d vd;
    if (_ArrayValue(translations, index, &v) ||
        (_ArrayValue(translations, index, &vd) && (v = GfVec3f(vd), true))) {
        matrix.SetTranslate(GfVec3d(v)); result = matrix * result;
    }
    GfQuatf q; GfQuath qh; GfQuatd qd; GfVec4f qv;
    matrix.SetIdentity();
    if (_ArrayValue(rotations, index, &q)) matrix.SetRotate(GfQuatd(q));
    else if (_ArrayValue(rotations, index, &qh)) matrix.SetRotate(GfQuatd(qh));
    else if (_ArrayValue(rotations, index, &qd)) matrix.SetRotate(qd);
    else if (_ArrayValue(rotations, index, &qv))
        matrix.SetRotate(GfQuatd(qv[0], qv[1], qv[2], qv[3]));
    result = matrix * result;
    if (_ArrayValue(scales, index, &v) ||
        (_ArrayValue(scales, index, &vd) && (v = GfVec3f(vd), true))) {
        matrix.SetScale(GfVec3d(v)); result = matrix * result;
    }
    GfMatrix4d md; GfMatrix4f mf;
    if (_ArrayValue(transforms, index, &md)) result = md * result;
    else if (_ArrayValue(transforms, index, &mf)) result = GfMatrix4d(mf) * result;
    return result;
}

bool _PlacementTransformFromChain(HdSceneIndexBaseRefPtr const &index,
    SdfPath prototype, std::vector<InstanceLevel> const &chain, GfMatrix4d *result, float time)
{
    *result = GfMatrix4d(1.0);
    if (chain.empty()) { *result = _WorldTransform(index, prototype, time); return true; }
    for (auto level = chain.rbegin(); level != chain.rend(); ++level) {
        auto const source = index->GetPrim(prototype).dataSource;
        auto by = HdInstancedBySchema::GetFromParent(source);
        if (!by || !by.GetPaths()) return false;
        auto const paths = by.GetPaths()->GetTypedValue(0.0f);
        auto const roots = by.GetPrototypeRoots() ? by.GetPrototypeRoots()->GetTypedValue(0.0f) : VtArray<SdfPath>();
        auto found = std::find(paths.begin(), paths.end(), level->instancerPath);
        if (found == paths.end()) return false;
        size_t const slot = static_cast<size_t>(found - paths.begin());
        SdfPath const root = slot < roots.size() && !roots[slot].IsEmpty() ? roots[slot] : prototype;
        *result *= _PrototypeTransform(index, prototype, source, root, time) *
            _InstanceSourceTransform(index->GetPrim(level->instancerPath).dataSource, level->sourceIndex, time);
        prototype = level->instancerPath;
    }
    *result *= _WorldTransform(index, chain.front().instancerPath, time);
    return true;
}

std::vector<SdfPathVector> _InstancePaths(HdSceneIndexBaseRefPtr const &index, SdfPath path,
                                          std::vector<InstanceLevel> const &chain, bool *perInstance)
{
    std::vector<SdfPathVector> scopes;
    SdfPathVector paths{path};
    auto addScope = [&] {
        std::transform(paths.begin(), paths.end(), std::back_inserter(scopes.emplace_back()), _PrototypePrimPath);
    };
    for (auto level = chain.rbegin(); level != chain.rend(); path = level->instancerPath, ++level) {
        auto const locations = HdInstancerTopologySchema::GetFromParent(
            index->GetPrim(level->instancerPath).dataSource).GetInstanceLocations();
        if (!locations) {  // a PointInstancer
            if (!paths.back().HasPrefix(level->instancerPath)) paths.push_back(level->instancerPath);
            continue;
        }
        if (perInstance) *perInstance = true;
        auto const by = HdInstancedBySchema::GetFromParent(index->GetPrim(path).dataSource);
        if (!by || !by.GetPaths() || !by.GetPrototypeRoots()) break;
        auto const instancers = by.GetPaths()->GetTypedValue(0.0f);
        auto const roots = by.GetPrototypeRoots()->GetTypedValue(0.0f);
        size_t const slot = size_t(std::find(instancers.begin(), instancers.end(), level->instancerPath) - instancers.begin());
        auto const instances = locations->GetTypedValue(0.0f);
        if (slot >= roots.size() || level->sourceIndex < 0 || size_t(level->sourceIndex) >= instances.size()) break;
        addScope();
        for (SdfPath &prim : paths) prim = prim.ReplacePrefix(roots[slot], instances[level->sourceIndex]);
    }
    addScope();
    return scopes;
}

SdfPath _PrototypePrimPath(SdfPath const &path)
{
    // UsdImaging's copies: <prototype>/ForInstancer<hash>/... and
    // .../UsdNiPropagatedPrototypes/<bindings>/__Prototype_<n>/UsdNiInstancer/UsdNiPrototype/...
    SdfPath result = SdfPath::AbsoluteRootPath();
    for (SdfPath const &prefix : path.GetPrefixes()) {
        std::string const &name = prefix.GetName();
        if (TfStringStartsWith(name, "ForInstancer") || name == "UsdNiInstancer" || name == "UsdNiPrototype") continue;
        if (TfStringStartsWith(name, "__Prototype_")) result = SdfPath::AbsoluteRootPath();
        result = result.AppendChild(prefix.GetNameToken());
    }
    return result;
}

SdfPathExpression _PrototypeExpression(SdfPath path, SdfPathExpression expression)
{
    for (; !path.IsEmpty() && path != SdfPath::AbsoluteRootPath(); path = path.GetParentPath())
        if (SdfPath const prim = _PrototypePrimPath(path); prim != path)
            expression = std::move(expression).ReplacePrefix(path, prim);
    return expression;
}

// The snapshot's motion inputs (src/motion/motion_layer.h), from a capture
// with motion samples (_MotionCapture; settings.motionShutter*): each
// enabled placement's transform at uniform times over the shutter (kept
// when it moves), and for meshes whose points vary over it a deformer
// that converts the captured mesh again with its points at a time (curves:
// a warning). The static scene stays the frame time's instant.
void _ComputeMotion(HdSceneIndexBaseRefPtr const &index, Snapshot *snapshot, RenderSettings const &settings)
{
    if (!snapshot || !snapshot->scene) return;
    const prism::Shutter shutter{settings.motionShutterOpen, settings.motionShutterClose};
    if (!index || !prism::motion::Open(shutter)) {
        snapshot->scene->setMotion(nullptr);
        return;
    }
    const unsigned steps = prism::motion::StepCount(shutter, settings.motionTimes, settings.motionMinimumSteps);
    std::vector<float> times(steps);
    for (unsigned k = 0; k < steps; ++k) times[k] = float(prism::motion::StepTime(shutter, k, steps));
    auto inputs = std::make_shared<prism::motion::Inputs>();
    std::unordered_map<SdfPath, std::shared_ptr<const prism::motion::Deformer>, SdfPath::Hash> deformers;
    auto deformerOf = [&](SdfPath const &path, Geometry *geometry,
                          bool hidden) -> std::shared_ptr<const prism::motion::Deformer> {
        const bool curves = geometry && geometry->type == RTC_GEOMETRY_TYPE_ROUND_LINEAR_CURVE;
        if (curves && hidden) return nullptr;  // no warning for curves that do not show
        auto [found, added] = deformers.try_emplace(path);
        if (!added) return found->second;
        if (!geometry || (geometry->type != RTC_GEOMETRY_TYPE_TRIANGLE && !curves)) return nullptr;
        HdContainerDataSourceHandle const dataSource = index->GetPrim(path).dataSource;
        HdPrimvarSchema const points =
            HdPrimvarsSchema::GetFromParent(dataSource).GetPrimvar(HdPrimvarsSchemaTokens->points);
        HdSampledDataSourceHandle const value = points ? points.GetPrimvarValue() : nullptr;
        std::vector<HdSampledDataSource::Time> sampleTimes;
        if (!value || !value->GetContributingSampleTimesForInterval(float(shutter.open), float(shutter.close),
                                                                   &sampleTimes) || sampleTimes.size() < 2)
            return nullptr;
        if (curves) {
            VtValue const first = value->GetValue(sampleTimes.front());
            if (std::any_of(sampleTimes.begin() + 1, sampleTimes.end(),
                            [&](HdSampledDataSource::Time t) { return value->GetValue(t) != first; }))
                prism::motion::WarnDeformingCurves(path.GetString());
            return nullptr;
        }
        MeshDisplacers const &displacers = snapshot->prototypes.at(path).displacers;
        bool tangentFree = false;
        int level = -1;
        std::shared_ptr<const prism::mesh::Reevaluation> reevaluation;
        // A mesh converted by an edit has no conversion entry: its own state tells how it merged.
        if (auto state = snapshot->tangentMeshes.find(path); state != snapshot->tangentMeshes.end())
            tangentFree = state->second.applied;
        {
            std::lock_guard lock(snapshot->prototypePool->mutex);
            auto entry = snapshot->prototypePool->conversions.find(dataSource.get());
            // The entry of a mesh that an edit displaced again describes the conversion before it.
            if (entry != snapshot->prototypePool->conversions.end() && entry->second.displacers == displacers) {
                tangentFree = entry->second.tangentIndependent;
                level = entry->second.info.subdivisionLevel;
                reevaluation = entry->second.info.reevaluation;
            }
        }
        auto deformer = std::make_shared<prism::motion::Deformer>();
        deformer->geometry = geometry;
        for (HdSampledDataSource::Time t : sampleTimes) deformer->times.push_back(double(t));
        auto const *converted = dynamic_cast<Mesh const *>(geometry);
        deformer->evaluate = [dataSource, subdivision = snapshot->subdivision, displacers, level, tangentFree, reevaluation,
                              converted](double time, prism::motion::GeometryAt &out) {
            // A refined surface: its kept refinement at the step's points
            // (OpenSubdiv stencils), not a new refinement.
            if (reevaluation && converted) {
                bool motionBlur = false;
                std::optional<MeshSource> source = _MeshSource(dataSource, &motionBlur, float(time));
                if (!source) return false;
                const prism::mesh::PrimvarView view = prism::usd::View(source->points);
                if (!view.floatArray(3) && !view.doubleArray(3)) return false;
                std::vector<float> points(3 * view.size);
                for (size_t i = 0; i < points.size(); ++i)
                    points[i] = view.type == prism::mesh::PrimvarView::Type::Float ? view.floats()[i]
                                                                                  : float(view.doubles()[i]);
                return prism::mesh::Reevaluate(*reevaluation, *converted, points, out.vertices, out.normals,
                                               out.tangents);
            }
            MeshConversion conversion = _ConvertMesh(dataSource, subdivision, displacers, level, float(time), tangentFree);
            if (!conversion.mesh) return false;
            conversion.mesh->ensureTangents();
            out.vertices = std::move(conversion.mesh->vertices);
            out.normals = std::move(conversion.mesh->normals);
            out.tangents = std::move(conversion.mesh->tangents);
            return true;
        };
        found->second = std::move(deformer);
        return found->second;
    };
    static const std::vector<InstanceLevel> noChain;
    for (auto const &[id, world] : snapshot->placementMatrices) {
        if (!snapshot->scene->placedGeometry(int(id))) continue;
        auto primId = snapshot->geomToPrimId.find(id);
        if (primId == snapshot->geomToPrimId.end() || primId->second < 0 ||
            size_t(primId->second) >= snapshot->primPaths.size()) continue;
        SdfPath const &path = snapshot->primPaths[size_t(primId->second)];
        auto prototype = snapshot->prototypes.find(path);
        if (prototype == snapshot->prototypes.end() || !prototype->second.scene) continue;
        auto chain = snapshot->geomToInstanceChain.find(id);
        std::vector<InstanceLevel> const &levels = chain == snapshot->geomToInstanceChain.end() ? noChain : chain->second;
        prism::Sampled<prism::Matrix4d> transform;
        bool moves = false;
        for (unsigned k = 0; k < steps; ++k) {
            GfMatrix4d matrix;
            if (!_PlacementTransformFromChain(index, path, levels, &matrix, times[k])) {
                transform.clear();
                moves = false;
                break;
            }
            transform.push_back({double(times[k]), prism::usd::ToMatrix4d(matrix)});
            moves = moves || !(transform.back().value == transform.front().value);
        }
        if (!moves) transform.clear();
        Geometry *geometry = prototype->second.geometry;
        std::shared_ptr<const prism::motion::Deformer> deformer =
            deformerOf(path, geometry, snapshot->scene->disabled_placements.contains(int(id)));
        if (!moves && !deformer) continue;
        prism::motion::PlacementMotion placement;
        placement.transform = std::move(transform);
        placement.attached = prism::usd::ToMatrix4d(world);
        placement.flipWithMirror = geometry && geometry->type == RTC_GEOMETRY_TYPE_TRIANGLE;
        placement.prototype = prism::motion::RetainedScene(prototype->second.scene);
        placement.deformer = std::move(deformer);
        inputs->placements.emplace(int(id), std::move(placement));
    }
    // Analytic lights that move (docs/motion_blur.md): their
    // world transform at the steps, relative to the frame time's.
    if (snapshot->lightPlacements.size() == snapshot->scene->lights.size()) {
        for (size_t i = 0; i < snapshot->lightPlacements.size(); ++i) {
            auto const &[path, chain] = snapshot->lightPlacements[i];
            if (path.IsEmpty()) continue;
            prism::motion::LightMotion light;
            GfMatrix4d matrix;
            bool moves = false;
            for (unsigned k = 0; k < steps; ++k) {
                if (!_PlacementTransformFromChain(index, path, chain, &matrix, times[k])) {
                    moves = false;
                    break;
                }
                light.transform.push_back({double(times[k]), prism::usd::ToMatrix4d(matrix)});
                moves = moves || !(light.transform.back().value == light.transform.front().value);
            }
            if (!moves || !_PlacementTransformFromChain(index, path, chain, &matrix)) continue;
            light.attached = prism::usd::ToMatrix4d(matrix);
            inputs->lights.emplace(i, std::move(light));
        }
    }
    // Volumes stay where they are at the frame time.
    for (SdfPath const &path : snapshot->volumePaths) {
        const GfMatrix4d world = _WorldTransform(index, path);
        if (_WorldVisible(index, path) && std::any_of(times.begin(), times.end(), [&](float time) {
                return _WorldTransform(index, path, time) != world;
            }))
            prism::usd::volumes::WarnMoving(path.GetString());
    }
    snapshot->scene->setMotion(std::move(inputs));
}

} // namespace prism::hydra::bridge
