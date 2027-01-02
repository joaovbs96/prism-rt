#include "plugin.h"

#include "native_tasks.h"
#include "scene_filters.h"
#include "task_delegate.h"
#include "transport_filter.h"
#include "core/exit_guard.h"
#include "renderer/install_paths.h"

#include <prism/version.h>

#include "pxr/imaging/hd/renderDelegateInfo.h"
#include "pxr/imaging/hd/renderer.h"
#include "pxr/imaging/hd/rendererCreateArgsSchema.h"
#include "pxr/imaging/hd/rendererPluginRegistry.h"
#include "pxr/imaging/hd/retainedDataSource.h"
#include "pxr/imaging/hd/sceneIndexCreateArgsSchema.h"
#include "pxr/imaging/hd/tokens.h"

PXR_NAMESPACE_OPEN_SCOPE

TF_REGISTRY_FUNCTION(TfType)
{
    HdRendererPluginRegistry::Define<HdPrismRendererPlugin>();
}

HdRenderDelegate *HdPrismRendererPlugin::CreateRenderDelegate()
{
    // An install path past Windows' 260-character limit breaks material loading
    // (docs/deployment.md, "Path length"): say so once, early and clearly.
    static const bool checked = [] {
        const std::string problem = prism::CheckInstallPathLength(/*includeAll=*/true);
        if (!problem.empty()) TF_RUNTIME_ERROR("%s", problem.c_str());
        return true;
    }();
    (void)checked;
    // The version header, once per process (not on every renderer switch).
    static const bool announced = [] {
        TF_STATUS("%s", prism::VersionHeader().c_str());
        TF_STATUS("PrismRT built against: %s", prism::DependencyLine().c_str());
        TF_STATUS("%s", prism::MdlSdkLine().c_str());
        for (auto const& warning : prism::MdlSdk().warnings) TF_WARN("PrismRT: %s", warning.c_str());
        return true;
    }();
    (void)announced;
    // The host may exit without deleting it (core/exit_guard.h).
    prism::exit_guard::ArmHosted();
    return new PrismTaskDelegate();
}
void HdPrismRendererPlugin::DeleteRenderDelegate(HdRenderDelegate *d)
{
    delete d;
    // usdview and usdrecord delete it on the way out, while a material
    // pre-warm or a conversion job left running may still be in the MDL SDK:
    // exit, not this deletion, waits for them (core/exit_guard.h), so a
    // delegate deleted while it prepares returns at once.
    prism::exit_guard::Arm();
}

bool HdPrismRendererPlugin::IsSupported(HdRendererCreateArgsSchema const &,
                                        std::string *) const
{ return true; }

HdContainerDataSourceHandle HdPrismRendererPlugin::GetSceneIndexCreateArgs() const
{
    HdRenderDelegateInfo info;
    info.materialBindingPurpose = HdTokens->full;
    info.materialRenderContexts = {TfToken("mtlx"), TfToken()};
    info.renderSettingsNamespaces = {TfToken("prism")};
    info.isPrimvarFilteringNeeded = false;
    info.isCoordSysSupported = false;
    return HdSceneIndexCreateArgsSchema::Builder()
        // The CPU device blurs moving geometry and cameras (docs/motion_blur.md).
        .SetMotionBlurSupport(HdRetainedTypedSampledDataSource<bool>::New(true))
        .SetCameraMotionBlurSupport(HdRetainedTypedSampledDataSource<bool>::New(true))
        .SetLegacyRenderDelegateInfo(
            HdRetainedTypedSampledDataSource<HdRenderDelegateInfo>::New(info))
        .Build();
}

std::unique_ptr<HdRenderer> HdPrismRendererPlugin::_CreateRenderer(
    HdSceneIndexBaseRefPtr const &sceneIndex,
    HdRendererCreateArgsSchema const &createArgs)
{
    auto context = std::make_shared<prism::hydra::TaskContext>();
    // The scene filters (scene_filters.h) the host's scene index plugins did
    // not apply, then the transport filter that admits only tasks, cameras and
    // render buffers to the render index.
    auto transport = PrismTransportFilter::New(PrismAppendMissingSceneFilters(sceneIndex), context);
    // Let OpenUSD allocate the stock adapter.  This keeps HdRenderer and the
    // terminal HdRenderIndex constructor entirely on the OpenUSD side of the
    // DLL boundary while SetTerminalSceneIndex gives our delegate native scene
    // access.
    return _CreateRendererFromRenderDelegate(transport, createArgs);
}

PXR_NAMESPACE_CLOSE_SCOPE
