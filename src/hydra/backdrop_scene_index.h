#pragma once

#include "renderer/render_defaults.h"

#include <prism/backdrop.h>

#include <pxr/imaging/hd/filteringSceneIndex.h>
#include <pxr/pxr.h>

#include <pxr/base/gf/vec3d.h>

#include <memory>
#include <optional>
#include <mutex>
#include <unordered_map>

PXR_NAMESPACE_OPEN_SCOPE

// The studio backdrop of prism:geometry:backdrop (prism/backdrop.h) as
// prims under /__PrismBackdrop: the backdrop mesh (its displayColor, no
// material: the delegate's fallback Diffuse renders it), its key rect light
// and its dome light, built from the world bounds of the input's visible
// meshes, spheres and curves (default and render purpose) as the CLI's
// SceneBounds reads them (shadow catchers left out): each point of a mesh that is not instanced, the
// corners of the point bounds of an instanced one, the control points of
// curves with their widest radius, at shutter offset 0. While no style is set,
// or the input has no such geometry, the filter adds nothing.
//
// The bounds are kept per prim and updated on the notice thread from the
// input's notices; when their union changes the filter sends its prims'
// notices after forwarding the input's. GetPrim reads an immutable state, so
// the delegate's parallel capture may call it at any time. The task delegate
// sets the style (SetBackdrop) on the host's thread, which sends the prims'
// notices; the bridge then rebuilds its scene.
class PrismBackdropSceneIndex : public HdSingleInputFilteringSceneIndexBase {
public:
    static TfRefPtr<PrismBackdropSceneIndex> New(HdSceneIndexBaseRefPtr const& input);

    static SdfPath const& RootPath();
    // True for the backdrop's prims (the root and below).
    static bool IsBackdropPath(SdfPath const& path);

    // Sets the style, up axis, azimuth (degrees), shape and the diameter of
    // curves without widths, and sends the notices of the prims that appear,
    // go or change.
    void SetBackdrop(prism::BackdropStyle style, prism::UpAxis upAxis, double azimuth = 0.0,
                     prism::BackdropShape shape = prism::BackdropShape::Cyclorama,
                     double defaultCurveWidth = prism::defaults::kDefaultCurveWidth);
    // The render camera's position (SceneBridge::Prepare, every pass): the
    // backdrop takes the quarter turn whose open side faces it, plus the
    // azimuth (BackdropOptions::facing). Sends the notices of the prims only
    // when that quarter turn changes.
    void SetFacing(GfVec3d const& viewpoint);

    HdSceneIndexPrim GetPrim(SdfPath const& primPath) const override;
    SdfPathVector GetChildPrimPaths(SdfPath const& primPath) const override;

protected:
    explicit PrismBackdropSceneIndex(HdSceneIndexBaseRefPtr const& input);
    void _PrimsAdded(HdSceneIndexBase const&, HdSceneIndexObserver::AddedPrimEntries const&) override;
    void _PrimsRemoved(HdSceneIndexBase const&, HdSceneIndexObserver::RemovedPrimEntries const&) override;
    void _PrimsDirtied(HdSceneIndexBase const&, HdSceneIndexObserver::DirtiedPrimEntries const&) override;
    void _PrimsRenamed(HdSceneIndexBase const&, HdSceneIndexObserver::RenamedPrimEntries const&) override;

private:
    struct State;
    std::shared_ptr<const State> _State() const;
    // The state for the current style and bounds.
    std::shared_ptr<const State> _Build(prism::BackdropStyle style, prism::UpAxis upAxis, double azimuth,
                                         prism::BackdropShape shape) const;
    // The per-prim bounds: all of them again, or those at and below `path`.
    void _MeasureAll();
    void _Measure(SdfPath const& path);
    void _Forget(SdfPath const& path);
    // After the input's notices: the new state, and its notices when it changed.
    void _Update();

    mutable std::mutex _mutex;
    std::shared_ptr<const State> _state;
    std::optional<GfVec3d> _facing;
    std::unordered_map<SdfPath, prism::Bounds, SdfPath::Hash> _bounds;
    double _defaultCurveWidth = prism::defaults::kDefaultCurveWidth;
    bool _measured = false;
};

PXR_NAMESPACE_CLOSE_SCOPE
