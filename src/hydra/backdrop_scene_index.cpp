#include "backdrop_scene_index.h"

#include "hydra/bridge/snapshot.h"
#include "hydra/scene_filters.h"
#include "scene/backdrop_geometry.h"
#include "scene/curve_conversion.h"
#include "usd/gf_convert.h"
#include "usd/light_color_space.h"

#include <pxr/imaging/hd/basisCurvesSchema.h>
#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/light.h>
#include <pxr/imaging/hd/lightSchema.h>
#include <pxr/imaging/hd/meshSchema.h>
#include <pxr/imaging/hd/meshTopologySchema.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/purposeSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/sphereSchema.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/visibilitySchema.h>
#include <pxr/imaging/hd/xformSchema.h>

#include <algorithm>
#include <cmath>

PXR_NAMESPACE_OPEN_SCOPE

namespace {

using prism::hydra::bridge::_CurvesDescOf;
using prism::hydra::bridge::_InstancePlacements;
using prism::hydra::bridge::_IsShadowCatcher;
using prism::hydra::bridge::_PlacementEligible;
using prism::hydra::bridge::_Primvar;
using prism::hydra::bridge::_WorldTransform;

SdfPath const& MeshPath()
{
    static const SdfPath path = PrismBackdropSceneIndex::RootPath().AppendChild(TfToken("Backdrop"));
    return path;
}
SdfPath const& KeyPath()
{
    static const SdfPath path = PrismBackdropSceneIndex::RootPath().AppendChild(TfToken("Key"));
    return path;
}
SdfPath const& DomePath()
{
    static const SdfPath path = PrismBackdropSceneIndex::RootPath().AppendChild(TfToken("Dome"));
    return path;
}

void Extend(prism::Bounds& bounds, GfVec3d const& p)
{
    if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) return;
    for (size_t c = 0; c < 3; ++c) {
        bounds.min[c] = std::min(bounds.min[c], p[c]);
        bounds.max[c] = std::max(bounds.max[c], p[c]);
    }
}
void Extend(prism::Bounds& bounds, prism::Bounds const& other)
{
    if (other.empty()) return;
    Extend(bounds, GfVec3d(other.min[0], other.min[1], other.min[2]));
    Extend(bounds, GfVec3d(other.max[0], other.max[1], other.max[2]));
}
// The corners of a local box, transformed.
void ExtendCorners(prism::Bounds& bounds, prism::Bounds const& local, GfMatrix4d const& matrix)
{
    if (local.empty()) return;
    for (int k = 0; k < 8; ++k)
        Extend(bounds, matrix.Transform(GfVec3d((k & 1) ? local.max[0] : local.min[0],
                                                (k & 2) ? local.max[1] : local.min[1],
                                                (k & 4) ? local.max[2] : local.min[2])));
}

// The curves' description, without points for curves that no front end renders
// (the conversion warns about them).
prism::CurvesDesc CurvesOf(SdfPath const& path, HdSceneIndexPrim const& prim)
{
    prism::CurvesDesc desc;
    std::vector<std::string> warnings;
    if (!_CurvesDescOf(prim, path, &desc, &warnings)) return {};
    try {
        prism::curves::Convert(desc, 1.0, true);
    } catch (prism::Error const&) {
        return {};
    }
    return desc;
}

HdContainerDataSourceHandle Xform(GfMatrix4d const& matrix)
{
    return HdXformSchema::Builder()
        .SetMatrix(HdRetainedTypedSampledDataSource<GfMatrix4d>::New(matrix))
        .SetResetXformStack(HdRetainedTypedSampledDataSource<bool>::New(true))
        .Build();
}
HdContainerDataSourceHandle Visible()
{
    return HdVisibilitySchema::Builder().SetVisibility(HdRetainedTypedSampledDataSource<bool>::New(true)).Build();
}

GfMatrix4d AsGf(prism::Matrix4d const& m)
{
    GfMatrix4d result;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) result[r][c] = m[size_t(r)][size_t(c)];
    return result;
}

HdContainerDataSourceHandle MeshPrim(prism::backdrop::Geometry const& g)
{
    const size_t vertices = g.points.size() / 3;
    VtVec3fArray points(vertices), normals(vertices);
    for (size_t i = 0; i < vertices; ++i) {
        points[i] = GfVec3f(g.points[3 * i], g.points[3 * i + 1], g.points[3 * i + 2]);
        normals[i] = GfVec3f(g.normals[3 * i], g.normals[3 * i + 1], g.normals[3 * i + 2]);
    }
    VtIntArray counts(g.indices.size() / 3, 3), indices(g.indices.begin(), g.indices.end());
    auto topology = HdMeshTopologySchema::Builder()
                        .SetFaceVertexCounts(HdRetainedTypedSampledDataSource<VtIntArray>::New(counts))
                        .SetFaceVertexIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(indices))
                        .SetOrientation(HdRetainedTypedSampledDataSource<TfToken>::New(HdMeshTopologySchemaTokens->rightHanded))
                        .Build();
    auto mesh = HdMeshSchema::Builder()
                    .SetTopology(topology)
                    .SetSubdivisionScheme(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken("none")))
                    .SetDoubleSided(HdRetainedTypedSampledDataSource<bool>::New(true))
                    .Build();
    auto primvar = [](VtValue value, TfToken const& interpolation, TfToken const& role, TfToken const& space) {
        HdPrimvarSchema::Builder builder;
        builder.SetPrimvarValue(HdRetainedSampledDataSource::New(value))
            .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(interpolation))
            .SetRole(HdPrimvarSchema::BuildRoleDataSource(role));
        if (!space.IsEmpty()) builder.SetColorSpace(HdRetainedTypedSampledDataSource<TfToken>::New(space));
        return builder.Build();
    };
    const GfVec3f surface(g.surface.x(), g.surface.y(), g.surface.z());
    auto primvars = HdRetainedContainerDataSource::New(
        HdPrimvarsSchemaTokens->points,
        primvar(VtValue(points), HdPrimvarSchemaTokens->vertex, HdPrimvarSchemaTokens->point, TfToken()),
        HdPrimvarsSchemaTokens->normals,
        primvar(VtValue(normals), HdPrimvarSchemaTokens->vertex, HdPrimvarSchemaTokens->normal, TfToken()),
        TfToken("displayColor"),
        primvar(VtValue(VtVec3fArray{surface}), HdPrimvarSchemaTokens->constant, HdPrimvarSchemaTokens->color,
                TfToken("lin_rec709")));
    return HdRetainedContainerDataSource::New(
        HdMeshSchema::GetSchemaToken(), mesh,
        HdPrimvarsSchema::GetSchemaToken(), primvars,
        HdXformSchema::GetSchemaToken(), Xform(GfMatrix4d(1.0)),
        HdVisibilitySchema::GetSchemaToken(), Visible(),
        HdPurposeSchema::GetSchemaToken(),
        HdPurposeSchema::Builder().SetPurpose(HdRetainedTypedSampledDataSource<TfToken>::New(HdRenderTagTokens->geometry)).Build());
}

HdContainerDataSourceHandle LightPrim(HdContainerDataSourceHandle const& light, GfMatrix4d const& matrix)
{
    prism::usd::LightColorSpaces spaces;
    spaces.color = TfToken("lin_rec709");
    return HdRetainedContainerDataSource::New(
        HdLightSchema::GetSchemaToken(), light,
        HdXformSchema::GetSchemaToken(), Xform(matrix),
        HdVisibilitySchema::GetSchemaToken(), Visible(),
        prism::usd::LightColorSpacesToken(), prism::usd::LightColorSpacesDataSource(spaces));
}

template <class T>
HdDataSourceBaseHandle Value(T const& value)
{
    return HdRetainedTypedSampledDataSource<T>::New(value);
}

} // namespace

struct PrismBackdropSceneIndex::State {
    prism::BackdropStyle style = prism::BackdropStyle::None;
    prism::UpAxis upAxis = prism::UpAxis::Y;
    prism::BackdropShape shape = prism::BackdropShape::Cyclorama;
    double azimuth = 0.0;
    // The quarter turn towards the facing point (0 without one).
    double turn = 0.0;
    bool present = false;
    prism::Bounds bounds;
    HdContainerDataSourceHandle mesh, key, dome, root;
};

TfRefPtr<PrismBackdropSceneIndex> PrismBackdropSceneIndex::New(HdSceneIndexBaseRefPtr const& input)
{
    return TfCreateRefPtr(new PrismBackdropSceneIndex(input));
}

PrismBackdropSceneIndex::PrismBackdropSceneIndex(HdSceneIndexBaseRefPtr const& input)
    : HdSingleInputFilteringSceneIndexBase(input), _state(std::make_shared<State>())
{
    // The delegate and the scene bridge find it by its tag (scene_filters.h).
    AddTag(PrismSceneFilterTag(PrismSceneFilter::Backdrop));
}

SdfPath const& PrismBackdropSceneIndex::RootPath()
{
    static const SdfPath path("/__PrismBackdrop");
    return path;
}

bool PrismBackdropSceneIndex::IsBackdropPath(SdfPath const& path) { return path.HasPrefix(RootPath()); }

std::shared_ptr<const PrismBackdropSceneIndex::State> PrismBackdropSceneIndex::_State() const
{
    std::lock_guard lock(_mutex);
    return _state;
}

std::shared_ptr<const PrismBackdropSceneIndex::State> PrismBackdropSceneIndex::_Build(prism::BackdropStyle style,
                                                                                    prism::UpAxis upAxis,
                                                                                    double azimuth,
                                                                                    prism::BackdropShape shape) const
{
    auto state = std::make_shared<State>();
    state->style = style;
    state->upAxis = upAxis;
    state->shape = shape;
    state->azimuth = azimuth;
    if (style == prism::BackdropStyle::None) return state;
    prism::Bounds bounds;
    for (auto const& [path, box] : _bounds) Extend(bounds, box);
    state->bounds = bounds;
    if (!prism::backdrop::Usable(bounds)) return state;
    std::optional<GfVec3d> facing;
    {
        std::lock_guard lock(_mutex);
        facing = _facing;
    }
    // As AddBackdrop: without a facing point the turn is the azimuth itself.
    if (facing)
        state->turn = prism::backdrop::FacingTurn(bounds, upAxis, {(*facing)[0], (*facing)[1], (*facing)[2]});
    const prism::backdrop::Geometry g =
        prism::backdrop::Make(bounds, style, upAxis, facing ? state->turn + azimuth : azimuth, shape);
    state->present = true;
    state->root = Xform(GfMatrix4d(1.0));
    state->mesh = MeshPrim(g);
    state->key = LightPrim(
        HdRetainedContainerDataSource::New(
            HdLightTokens->intensity, Value(g.key.intensity), HdLightTokens->exposure, Value(0.0f),
            HdLightTokens->color, Value(GfVec3f(g.key.color.x(), g.key.color.y(), g.key.color.z())),
            HdLightTokens->width, Value(g.key.width), HdLightTokens->height, Value(g.key.height),
            HdLightTokens->normalize, Value(true)),
        AsGf(g.key.transform));
    state->dome = LightPrim(
        HdRetainedContainerDataSource::New(
            HdLightTokens->intensity, Value(1.0f), HdLightTokens->exposure, Value(0.0f),
            HdLightTokens->color, Value(GfVec3f(g.dome.x(), g.dome.y(), g.dome.z()))),
        GfMatrix4d(1.0));
    return state;
}

void PrismBackdropSceneIndex::_Forget(SdfPath const& path)
{
    for (auto it = _bounds.begin(); it != _bounds.end();)
        it = it->first.HasPrefix(path) ? _bounds.erase(it) : std::next(it);
}

void PrismBackdropSceneIndex::_Measure(SdfPath const& root)
{
    HdSceneIndexBaseRefPtr const& input = _GetInputSceneIndex();
    std::vector<SdfPath> pending{root};
    prism::hydra::bridge::ShadowCatcherValues catchers;
    while (!pending.empty()) {
        const SdfPath path = pending.back();
        pending.pop_back();
        _bounds.erase(path);
        const HdSceneIndexPrim prim = input->GetPrim(path);
        const bool mesh = prim.primType == HdPrimTypeTokens->mesh;
        const bool curves = prim.primType == HdPrimTypeTokens->basisCurves;
        if ((mesh || curves || prim.primType == HdPrimTypeTokens->sphere) && prim.dataSource) {
            // The prim's own box: its points, or the sphere's. Curves have
            // none: each placement takes all their control points.
            prism::Bounds local;
            VtVec3fArray points;
            prism::CurvesDesc desc;
            if (curves) {
                desc = CurvesOf(path, prim);
            } else if (mesh) {
                const VtValue value = _Primvar(HdPrimvarsSchema::GetFromParent(prim.dataSource), HdTokens->points).value;
                if (value.IsHolding<VtVec3fArray>()) points = value.UncheckedGet<VtVec3fArray>();
                for (GfVec3f const& p : points) Extend(local, GfVec3d(p));
            } else {
                double radius = 1.0;
                if (auto source = HdSphereSchema::GetFromParent(prim.dataSource).GetRadius())
                    radius = std::abs(source->GetTypedValue(0.0f));
                Extend(local, GfVec3d(-radius));
                Extend(local, GfVec3d(radius));
            }
            prism::Bounds world;
            if (!HdInstancedBySchema::GetFromParent(prim.dataSource)) {
                if (_PlacementEligible(input, path, prim.dataSource, {}, {}) &&
                    !_IsShadowCatcher(input, path, {}, &catchers)) {
                    const GfMatrix4d matrix = _WorldTransform(input, path);
                    if (curves)
                        prism::backdrop::ExtendByCurves(world, desc, _defaultCurveWidth, prism::usd::ToMatrix4d(matrix));
                    else if (mesh)
                        for (GfVec3f const& p : points) Extend(world, matrix.Transform(GfVec3d(p)));
                    else
                        ExtendCorners(world, local, matrix);
                }
            } else {
                for (auto const& placement : _InstancePlacements(input, path, prim.dataSource)) {
                    if (!_PlacementEligible(input, path, prim.dataSource, placement.chain, {}) ||
                        _IsShadowCatcher(input, path, placement.chain, &catchers)) continue;
                    if (curves)
                        prism::backdrop::ExtendByCurves(world, desc, _defaultCurveWidth,
                                                        prism::usd::ToMatrix4d(placement.transform));
                    else
                        ExtendCorners(world, local, placement.transform);
                }
            }
            if (!world.empty()) _bounds[path] = world;
        }
        for (SdfPath const& child : input->GetChildPrimPaths(path)) pending.push_back(child);
    }
}

void PrismBackdropSceneIndex::_MeasureAll()
{
    _bounds.clear();
    _Measure(SdfPath::AbsoluteRootPath());
    _measured = true;
}

void PrismBackdropSceneIndex::SetBackdrop(prism::BackdropStyle style, prism::UpAxis upAxis, double azimuth,
                                       prism::BackdropShape shape, double defaultCurveWidth)
{
    const std::shared_ptr<const State> before = _State();
    const bool widthChanged = _defaultCurveWidth != defaultCurveWidth;
    _defaultCurveWidth = defaultCurveWidth;
    if (style != prism::BackdropStyle::None && (!_measured || widthChanged)) _MeasureAll();
    if (style == prism::BackdropStyle::None) {
        _bounds.clear();
        _measured = false;
    }
    std::shared_ptr<const State> after = _Build(style, upAxis, azimuth, shape);
    {
        std::lock_guard lock(_mutex);
        _state = after;
    }
    if (after->present && !before->present) {
        _SendPrimsAdded({{RootPath(), TfToken()}, {MeshPath(), HdPrimTypeTokens->mesh},
                         {KeyPath(), HdPrimTypeTokens->rectLight}, {DomePath(), HdPrimTypeTokens->domeLight}});
    } else if (!after->present && before->present) {
        _SendPrimsRemoved({{RootPath()}});
    } else if (after->present && (after->style != before->style || after->upAxis != before->upAxis ||
                                   after->azimuth != before->azimuth || after->shape != before->shape ||
                                   after->bounds.min != before->bounds.min ||
                                   after->bounds.max != before->bounds.max)) {
        const HdDataSourceLocatorSet all{HdDataSourceLocator::EmptyLocator()};
        _SendPrimsDirtied({{MeshPath(), all}, {KeyPath(), all}, {DomePath(), all}});
    }
}

void PrismBackdropSceneIndex::SetFacing(GfVec3d const& viewpoint)
{
    if (!std::isfinite(viewpoint[0]) || !std::isfinite(viewpoint[1]) || !std::isfinite(viewpoint[2])) return;
    {
        std::lock_guard lock(_mutex);
        if (_facing && *_facing == viewpoint) return;
        _facing = viewpoint;
    }
    const std::shared_ptr<const State> before = _State();
    if (!before->present) return;
    std::shared_ptr<const State> after = _Build(before->style, before->upAxis, before->azimuth, before->shape);
    // The same quarter turn builds the same backdrop (turn 0 + azimuth is
    // the azimuth): the camera moving within it rebuilds nothing.
    if (after->turn == before->turn) return;
    {
        std::lock_guard lock(_mutex);
        _state = after;
    }
    _SendPrimsDirtied({{MeshPath(), HdDataSourceLocatorSet{HdPrimvarsSchema::GetDefaultLocator()}},
                       {KeyPath(), HdDataSourceLocatorSet{HdLightSchema::GetDefaultLocator(),
                                                          HdXformSchema::GetDefaultLocator()}}});
}

void PrismBackdropSceneIndex::_Update()
{
    const std::shared_ptr<const State> before = _State();
    if (before->style == prism::BackdropStyle::None) return;
    std::shared_ptr<const State> after = _Build(before->style, before->upAxis, before->azimuth, before->shape);
    if (after->present == before->present && after->bounds.min == before->bounds.min &&
        after->bounds.max == before->bounds.max && after->turn == before->turn)
        return;
    {
        std::lock_guard lock(_mutex);
        _state = after;
    }
    if (after->present && !before->present) {
        _SendPrimsAdded({{RootPath(), TfToken()}, {MeshPath(), HdPrimTypeTokens->mesh},
                         {KeyPath(), HdPrimTypeTokens->rectLight}, {DomePath(), HdPrimTypeTokens->domeLight}});
    } else if (!after->present && before->present) {
        _SendPrimsRemoved({{RootPath()}});
    } else if (after->present) {
        // Only the geometry and the key light follow the bounds; the dome's
        // colour depends on the style alone.
        _SendPrimsDirtied({{MeshPath(), HdDataSourceLocatorSet{HdPrimvarsSchema::GetDefaultLocator()}},
                           {KeyPath(), HdDataSourceLocatorSet{HdLightSchema::GetDefaultLocator(),
                                                              HdXformSchema::GetDefaultLocator()}}});
    }
}

HdSceneIndexPrim PrismBackdropSceneIndex::GetPrim(SdfPath const& primPath) const
{
    if (IsBackdropPath(primPath)) {
        const std::shared_ptr<const State> state = _State();
        if (!state->present) return {};
        if (primPath == RootPath()) return {TfToken(), state->root};
        if (primPath == MeshPath()) return {HdPrimTypeTokens->mesh, state->mesh};
        if (primPath == KeyPath()) return {HdPrimTypeTokens->rectLight, state->key};
        if (primPath == DomePath()) return {HdPrimTypeTokens->domeLight, state->dome};
        return {};
    }
    return _GetInputSceneIndex()->GetPrim(primPath);
}

SdfPathVector PrismBackdropSceneIndex::GetChildPrimPaths(SdfPath const& primPath) const
{
    if (IsBackdropPath(primPath)) {
        if (primPath == RootPath() && _State()->present) return {MeshPath(), KeyPath(), DomePath()};
        return {};
    }
    SdfPathVector children = _GetInputSceneIndex()->GetChildPrimPaths(primPath);
    if (primPath == SdfPath::AbsoluteRootPath() && _State()->present) children.push_back(RootPath());
    return children;
}

void PrismBackdropSceneIndex::_PrimsAdded(HdSceneIndexBase const&, HdSceneIndexObserver::AddedPrimEntries const& entries)
{
    _SendPrimsAdded(entries);
    if (_State()->style == prism::BackdropStyle::None) return;
    // Many prims at once (a stage loading): measure everything once.
    if (entries.size() > 64) {
        _MeasureAll();
    } else {
        for (auto const& entry : entries) {
            // An instancer places prototypes elsewhere in the scene.
            if (entry.primType == HdPrimTypeTokens->instancer) {
                _MeasureAll();
                break;
            }
            _Measure(entry.primPath);
        }
    }
    _Update();
}

void PrismBackdropSceneIndex::_PrimsRemoved(HdSceneIndexBase const&,
                                            HdSceneIndexObserver::RemovedPrimEntries const& entries)
{
    _SendPrimsRemoved(entries);
    if (_State()->style == prism::BackdropStyle::None) return;
    for (auto const& entry : entries) _Forget(entry.primPath);
    // Removed instancers leave their prototypes unplaced.
    _MeasureAll();
    _Update();
}

void PrismBackdropSceneIndex::_PrimsDirtied(HdSceneIndexBase const&,
                                            HdSceneIndexObserver::DirtiedPrimEntries const& entries)
{
    _SendPrimsDirtied(entries);
    if (_State()->style == prism::BackdropStyle::None) return;
    static const HdDataSourceLocatorSet subtree{HdXformSchema::GetDefaultLocator(),
                                                HdVisibilitySchema::GetDefaultLocator(),
                                                HdPurposeSchema::GetDefaultLocator()};
    static const HdDataSourceLocatorSet own{HdPrimvarsSchema::GetDefaultLocator(), HdSphereSchema::GetDefaultLocator(),
                                            HdMeshSchema::GetDefaultLocator(),
                                            HdBasisCurvesSchema::GetDefaultLocator()};
    bool changed = false, all = false;
    std::vector<SdfPath> roots;
    for (auto const& entry : entries) {
        const bool moves = entry.dirtyLocators.Intersects(subtree);
        if (!moves && !entry.dirtyLocators.Intersects(own)) continue;
        changed = true;
        // Instancers place prototypes elsewhere; the instance transforms are primvars.
        if (_GetInputSceneIndex()->GetPrim(entry.primPath).primType == HdPrimTypeTokens->instancer) {
            all = true;
            break;
        }
        roots.push_back(entry.primPath);
    }
    if (!changed) return;
    if (all || roots.size() > 64) {
        _MeasureAll();
    } else {
        for (SdfPath const& path : roots) {
            _Forget(path);
            _Measure(path);
        }
    }
    _Update();
}

void PrismBackdropSceneIndex::_PrimsRenamed(HdSceneIndexBase const&,
                                            HdSceneIndexObserver::RenamedPrimEntries const& entries)
{
    _SendPrimsRenamed(entries);
    if (_State()->style == prism::BackdropStyle::None) return;
    _MeasureAll();
    _Update();
}

PXR_NAMESPACE_CLOSE_SCOPE
