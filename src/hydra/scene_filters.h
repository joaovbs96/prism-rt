#pragma once

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/pxr.h>

PXR_NAMESPACE_OPEN_SCOPE

// The scene index filters hdPrism's converters rely on, in the order they
// apply:
//   ImplicitSurfaces  cubes, cones, cylinders, capsules and planes as meshes,
//                     with the shapes' own normals;
//   ComputedPrimvars  CPU-computed primvars as values, pulled before
//                     owner-thread snapshot capture severs their live
//                     data-source handles;
//   LightLinking      light/shadow-link collections as categories on lights
//                     and geometry;
//   RenderSettings    render settings prims with their `active` flag and only
//                     prism:* namespaced settings;
//   Backdrop          the studio backdrop's prims (prism:geometry:backdrop);
//                     last, so its bounds see the converted meshes and its
//                     lights no links.
//
// hdPrism registers each one as a Hydra scene index plugin for the renderer
// named "PrismRT" (scene_index_plugins.cpp). Hosts that apply their renderer's
// scene index plugins (UsdImagingGLEngine, HdRenderIndex::New with a delegate
// made by the renderer plugin registry) then build them like any other
// renderer's, and scene index debuggers list them. For hosts that do not, the
// renderer plugin and the delegate append the ones the scene lacks
// (PrismAppendMissingSceneFilters), so each filter applies exactly once.
enum class PrismSceneFilter { ImplicitSurfaces, ComputedPrimvars, LightLinking, RenderSettings, Backdrop };
constexpr int PrismSceneFilterCount = 5;

// The tag that marks the last scene index of `filter`. A PrismBackdropSceneIndex
// carries its tag however it was created.
TfToken const& PrismSceneFilterTag(PrismSceneFilter filter);

// Appends one filter to `input`. The filter's last scene index carries its
// tag, which PrismFindSceneFilter looks for.
HdSceneIndexBaseRefPtr PrismAppendSceneFilter(PrismSceneFilter filter, HdSceneIndexBaseRefPtr const& input);

// The tagged scene index of `filter` nearest to `scene` in its inputs
// (`scene` included), or null.
HdSceneIndexBaseRefPtr PrismFindSceneFilter(HdSceneIndexBaseRefPtr const& scene, PrismSceneFilter filter);

// Appends, in order, each filter that `scene`'s inputs do not have yet, and
// tags those as the delegate's own. A scene that has them all is returned
// unchanged.
HdSceneIndexBaseRefPtr PrismAppendMissingSceneFilters(HdSceneIndexBaseRefPtr const& scene);

// How many filter scene indices `scene`'s inputs hold: from the host's scene
// index plugins, and appended by PrismAppendMissingSceneFilters.
struct PrismSceneFilterCounts {
    int fromHost = 0;
    int own = 0;
};
PrismSceneFilterCounts PrismCountSceneFilters(HdSceneIndexBaseRefPtr const& scene);

PXR_NAMESPACE_CLOSE_SCOPE
