#include "scene_filters.h"

#include "backdrop_scene_index.h"
#include "implicit_mesh_scene_index.h"

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/filteringSceneIndex.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdsi/extComputationPrimvarPruningSceneIndex.h>
#include <pxr/imaging/hdsi/implicitSurfaceSceneIndex.h>
#include <pxr/imaging/hdsi/lightLinkingSceneIndex.h>
#include <pxr/imaging/hdsi/renderSettingsFilteringSceneIndex.h>

#include <array>
#include <unordered_set>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

namespace {
struct FilterNames {
    char const* tag;
    char const* displayName;
};

// Tags mark the filters for PrismFindSceneFilter; they are part of the scene
// index, so they are found whichever module created it. Display names are for
// scene index debuggers.
constexpr std::array<FilterNames, PrismSceneFilterCount> kFilterNames{{
    {"prism:sceneFilter:implicitSurfaces", "PrismRT: implicit surface normals"},
    {"prism:sceneFilter:computedPrimvars", "PrismRT: computed primvars"},
    {"prism:sceneFilter:lightLinking", "PrismRT: light linking"},
    {"prism:sceneFilter:renderSettings", "PrismRT: render settings"},
    {"prism:sceneFilter:backdrop", "PrismRT: studio backdrop"},
}};
} // namespace

TfToken const& PrismSceneFilterTag(PrismSceneFilter filter)
{
    static const std::array<TfToken, PrismSceneFilterCount> tags = [] {
        std::array<TfToken, PrismSceneFilterCount> result;
        for (size_t i = 0; i < result.size(); ++i) result[i] = TfToken(kFilterNames[i].tag);
        return result;
    }();
    return tags[static_cast<size_t>(filter)];
}

namespace {
TfToken const& OwnTag()
{
    static const TfToken tag("prism:sceneFilter:own");
    return tag;
}

constexpr std::array<PrismSceneFilter, PrismSceneFilterCount> kOrder{
    PrismSceneFilter::ImplicitSurfaces, PrismSceneFilter::ComputedPrimvars, PrismSceneFilter::LightLinking,
    PrismSceneFilter::RenderSettings, PrismSceneFilter::Backdrop};

// Every scene index `scene` reads, itself first, nearest first: the inputs of
// filtering scene indices, and the scenes an encapsulating scene index (as
// HD_USE_ENCAPSULATING_SCENE_INDICES makes of a plugin chain) hides behind its
// own inputs.
std::vector<HdSceneIndexBaseRefPtr> InputGraph(HdSceneIndexBaseRefPtr const& scene)
{
    std::vector<HdSceneIndexBaseRefPtr> order;
    std::unordered_set<HdSceneIndexBase*> visited;
    std::vector<HdSceneIndexBaseRefPtr> pending{scene};
    for (size_t next = 0; next < pending.size(); ++next) {
        HdSceneIndexBase* const index = get_pointer(pending[next]);
        if (!index || !visited.insert(index).second) continue;
        order.push_back(pending[next]);
        if (auto* filtering = dynamic_cast<HdFilteringSceneIndexBase*>(index)) {
            for (auto const& input : filtering->GetInputScenes()) pending.push_back(input);
        }
        if (auto* encapsulating = dynamic_cast<HdEncapsulatingSceneIndexBase*>(index)) {
            for (auto const& inner : encapsulating->GetEncapsulatedScenes()) pending.push_back(inner);
        }
    }
    return order;
}

HdSceneIndexBaseRefPtr Named(HdSceneIndexBaseRefPtr const& index, PrismSceneFilter filter)
{
    index->SetDisplayName(kFilterNames[static_cast<size_t>(filter)].displayName);
    if (!index->HasTag(PrismSceneFilterTag(filter))) index->AddTag(PrismSceneFilterTag(filter));
    return index;
}
} // namespace

HdSceneIndexBaseRefPtr PrismAppendSceneFilter(PrismSceneFilter filter, HdSceneIndexBaseRefPtr const& input)
{
    if (!input) return input;
    switch (filter) {
    case PrismSceneFilter::ImplicitSurfaces: {
        const auto toMesh = HdRetainedTypedSampledDataSource<TfToken>::New(
            HdsiImplicitSurfaceSceneIndexTokens->toMesh);
        const auto conversion = HdRetainedContainerDataSource::New(
            HdPrimTypeTokens->cube, toMesh,
            HdPrimTypeTokens->cone, toMesh,
            HdPrimTypeTokens->cylinder, toMesh,
            HdPrimTypeTokens->capsule, toMesh,
            HdPrimTypeTokens->plane, toMesh);
        HdSceneIndexBaseRefPtr meshes = HdsiImplicitSurfaceSceneIndex::New(input, conversion);
        meshes->SetDisplayName("PrismRT: implicit surfaces to meshes");
        // The generated meshes have no normals; give them the shapes' own.
        return Named(PrismImplicitMeshSceneIndex::New(meshes, input), filter);
    }
    case PrismSceneFilter::ComputedPrimvars:
        return Named(HdSiExtComputationPrimvarPruningSceneIndex::New(input), filter);
    case PrismSceneFilter::LightLinking:
        return Named(HdsiLightLinkingSceneIndex::New(input, nullptr), filter);
    case PrismSceneFilter::RenderSettings: {
        // docs/hydra.md, "Render settings and products".
        VtArray<TfToken> prefixes{TfToken("prism:")};
        return Named(HdsiRenderSettingsFilteringSceneIndex::New(input,
            HdRetainedContainerDataSource::New(
                HdsiRenderSettingsFilteringSceneIndexTokens->namespacePrefixes,
                HdRetainedTypedSampledDataSource<VtArray<TfToken>>::New(prefixes))), filter);
    }
    case PrismSceneFilter::Backdrop:
        return Named(PrismBackdropSceneIndex::New(input), filter);
    }
    return input;
}

HdSceneIndexBaseRefPtr PrismFindSceneFilter(HdSceneIndexBaseRefPtr const& scene, PrismSceneFilter filter)
{
    for (HdSceneIndexBaseRefPtr const& index : InputGraph(scene)) {
        if (index->HasTag(PrismSceneFilterTag(filter))) return index;
    }
    return {};
}

HdSceneIndexBaseRefPtr PrismAppendMissingSceneFilters(HdSceneIndexBaseRefPtr const& scene)
{
    if (!scene) return scene;
    std::array<bool, PrismSceneFilterCount> present{};
    for (HdSceneIndexBaseRefPtr const& index : InputGraph(scene)) {
        for (PrismSceneFilter filter : kOrder) {
            if (index->HasTag(PrismSceneFilterTag(filter))) present[static_cast<size_t>(filter)] = true;
        }
    }
    HdSceneIndexBaseRefPtr result = scene;
    for (PrismSceneFilter filter : kOrder) {
        if (present[static_cast<size_t>(filter)]) continue;
        result = PrismAppendSceneFilter(filter, result);
        result->AddTag(OwnTag());
    }
    return result;
}

PrismSceneFilterCounts PrismCountSceneFilters(HdSceneIndexBaseRefPtr const& scene)
{
    PrismSceneFilterCounts counts;
    for (HdSceneIndexBaseRefPtr const& index : InputGraph(scene)) {
        for (PrismSceneFilter filter : kOrder) {
            if (!index->HasTag(PrismSceneFilterTag(filter))) continue;
            ++(index->HasTag(OwnTag()) ? counts.own : counts.fromHost);
        }
    }
    return counts;
}

PXR_NAMESPACE_CLOSE_SCOPE
