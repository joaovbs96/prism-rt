// hdPrism's scene filters (scene_filters.h) as Hydra scene index plugins of
// the renderer named "PrismRT", the display name of HdPrismRendererPlugin in
// plugInfo.json. Hosts append them through HdSceneIndexPluginRegistry with
// the other plugins of the renderer, as for hdPrman's or Storm's filters.
// plugInfo.json orders them too (its `ordering` entries), for hosts that order
// plugins by their JSON metadata only.

#include "scene_filters.h"

#include <pxr/imaging/hd/sceneIndexPlugin.h>
#include <pxr/imaging/hd/sceneIndexPluginRegistry.h>

PXR_NAMESPACE_OPEN_SCOPE

namespace {
constexpr char const* kRendererDisplayName = "PrismRT";
constexpr int kFirstPhase = 1000;

template <PrismSceneFilter Filter>
class PrismSceneFilterPlugin : public HdSceneIndexPlugin {
protected:
    HdSceneIndexBaseRefPtr _AppendSceneIndex(HdSceneIndexBaseRefPtr const& inputScene,
                                             HdContainerDataSourceHandle const&) override
    {
        return PrismAppendSceneFilter(Filter, inputScene);
    }
};
} // namespace

class PrismImplicitSurfaceSceneIndexPlugin final
    : public PrismSceneFilterPlugin<PrismSceneFilter::ImplicitSurfaces> {};
class PrismComputedPrimvarSceneIndexPlugin final
    : public PrismSceneFilterPlugin<PrismSceneFilter::ComputedPrimvars> {};
class PrismLightLinkingSceneIndexPlugin final
    : public PrismSceneFilterPlugin<PrismSceneFilter::LightLinking> {};
class PrismRenderSettingsSceneIndexPlugin final
    : public PrismSceneFilterPlugin<PrismSceneFilter::RenderSettings> {};
class PrismBackdropSceneIndexPlugin final
    : public PrismSceneFilterPlugin<PrismSceneFilter::Backdrop> {};

TF_REGISTRY_FUNCTION(TfType)
{
    HdSceneIndexPluginRegistry::Define<PrismImplicitSurfaceSceneIndexPlugin>();
    HdSceneIndexPluginRegistry::Define<PrismComputedPrimvarSceneIndexPlugin>();
    HdSceneIndexPluginRegistry::Define<PrismLightLinkingSceneIndexPlugin>();
    HdSceneIndexPluginRegistry::Define<PrismRenderSettingsSceneIndexPlugin>();
    HdSceneIndexPluginRegistry::Define<PrismBackdropSceneIndexPlugin>();
}

TF_REGISTRY_FUNCTION(HdSceneIndexPlugin)
{
    // One phase each, in the order of scene_filters.h. The phases are high so
    // the filters follow the plugins a host applies for all renderers, such
    // as generative procedurals, whose prims they convert too.
    auto& registry = HdSceneIndexPluginRegistry::GetInstance();
    auto add = [&](char const* plugin, int phase) {
        registry.RegisterSceneIndexForRenderer(kRendererDisplayName, TfToken(plugin), nullptr, phase,
                                               HdSceneIndexPluginRegistry::InsertionOrderAtEnd);
    };
    add("PrismImplicitSurfaceSceneIndexPlugin", kFirstPhase);
    add("PrismComputedPrimvarSceneIndexPlugin", kFirstPhase + 1);
    add("PrismLightLinkingSceneIndexPlugin", kFirstPhase + 2);
    add("PrismRenderSettingsSceneIndexPlugin", kFirstPhase + 3);
    add("PrismBackdropSceneIndexPlugin", kFirstPhase + 4);
}

PXR_NAMESPACE_CLOSE_SCOPE
