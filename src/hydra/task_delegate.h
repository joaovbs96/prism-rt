#pragma once

#include "backdrop_scene_index.h"
#include "scene_filters.h"

#include "pxr/imaging/hd/renderDelegate.h"
#include "pxr/imaging/hd/sceneIndexObserver.h"
#include "pxr/base/vt/dictionary.h"

#include <set>
#include <string>
#include <memory>
#include <map>
#include <vector>

namespace prism::hydra {
class SceneBridge;
struct RenderSettings;
struct SelectionSettings;
struct TaskContext;
class RenderDrive;
class StockCards;
}

PXR_NAMESPACE_OPEN_SCOPE
class HdRenderThread;
class PrismTransportFilter;
class PrismRprimIds;

class PrismTaskDelegate final : public HdRenderDelegate,
                                public HdSceneIndexObserver
{
public:
    PrismTaskDelegate();
    ~PrismTaskDelegate() override;

    // Keeps the host's Hgi, for the previews that stay on the graphics card.
    void SetDrivers(HdDriverVector const &drivers) override;
    void SetTerminalSceneIndex(
        HdSceneIndexBaseRefPtr const &terminalSceneIndex) override;
    void Update() override;

    void PrimsAdded(HdSceneIndexBase const &, AddedPrimEntries const &) override;
    void PrimsRemoved(HdSceneIndexBase const &, RemovedPrimEntries const &) override;
    void PrimsDirtied(HdSceneIndexBase const &, DirtiedPrimEntries const &) override;
    void PrimsRenamed(HdSceneIndexBase const &, RenamedPrimEntries const &) override;

    const TfTokenVector &GetSupportedRprimTypes() const override;
    const TfTokenVector &GetSupportedSprimTypes() const override;
    const TfTokenVector &GetSupportedBprimTypes() const override;
    HdResourceRegistrySharedPtr GetResourceRegistry() const override;
    HdRenderPassSharedPtr CreateRenderPass(
        HdRenderIndex *index, HdRprimCollection const &collection) override;
    HdInstancer *CreateInstancer(HdSceneDelegate *, SdfPath const &) override;
    void DestroyInstancer(HdInstancer *) override;
    HdRprim *CreateRprim(TfToken const &, SdfPath const &) override;
    void DestroyRprim(HdRprim *) override;
    HdSprim *CreateSprim(TfToken const &, SdfPath const &) override;
    HdSprim *CreateFallbackSprim(TfToken const &) override;
    void DestroySprim(HdSprim *) override;
    HdBprim *CreateBprim(TfToken const &, SdfPath const &) override;
    HdBprim *CreateFallbackBprim(TfToken const &) override;
    void DestroyBprim(HdBprim *) override;
    void CommitResources(HdChangeTracker *) override;

    HdAovDescriptor GetDefaultAovDescriptor(TfToken const &name) const override;
    TfToken GetMaterialBindingPurpose() const override;
    TfTokenVector GetMaterialRenderContexts() const override;
    TfTokenVector GetRenderSettingsNamespaces() const override;
    bool RequiresStormTasks() const override { return false; }

    HdRenderSettingDescriptorList GetRenderSettingDescriptors() const override;
    // Every setting of the table (GetRenderSettingDescriptors lists only the
    // everyday ones when PRISM_HYDRA_SETTINGS=basic): the resets, the contract
    // and hosts listing them all.
    HdRenderSettingDescriptorList AllRenderSettingDescriptors() const;
    // AllRenderSettingDescriptors as JSON, with each setting's group, label and
    // choices: the value of the read-only prism:device:settingDescriptors.
    std::string SettingDescriptorsJson() const;
    VtValue GetRenderSetting(TfToken const &key) const override;
    void SetRenderSetting(TfToken const &key, VtValue const &value) override;
    VtDictionary GetRenderStats() const override;

    bool IsPauseSupported() const override { return true; }
    // The render thread's state: HdRenderDelegate's defaults say never paused
    // and always stopped, so a host would see a running render as stopped.
    bool IsPaused() const override;
    bool Pause() override;
    bool Resume() override;
    bool IsStopSupported() const override { return true; }
    bool IsStopped() const override;
    bool Stop(bool blocking = true) override;
    bool Restart() override;

private:
    void _SyncAuthoredSettings();
    prism::hydra::RenderSettings _CurrentSettings() const;
    // A setting's default: its descriptor's, except prism:denoise:enabled,
    // which follows Hydra's enableInteractive (on in an interactive host,
    // off in a batch one, as in the CLI and the SDK).
    VtValue _DefaultSetting(TfToken const &key) const;
    // Passes the backdrop style, up axis and azimuth to PrismBackdropSceneIndex.
    // During Update it waits for CommitResources: the render index takes no
    // scene index notices while it syncs.
    void _SyncBackdrop(prism::hydra::RenderSettings const &settings);
    bool _updating = false;
    bool _backdropPending = false;
    void _RefreshRenderSettingsPaths();
    std::vector<size_t> _GetSceneIndexOrder(SdfPath const &path) const;

    HdSceneIndexBaseRefPtr _sourceSceneIndex;
    // The studio backdrop's scene index in _sourceSceneIndex's inputs.
    TfRefPtr<PrismBackdropSceneIndex> _backdropFilter;
    PrismSceneFilterCounts _sceneFilterCounts;
    std::unique_ptr<HdRenderThread> _renderThread;
    std::unique_ptr<prism::hydra::SceneBridge> _ownedBridge;
    prism::hydra::SceneBridge *_bridge = nullptr;
    // Settings set before SetTerminalSceneIndex created the bridge.
    std::unique_ptr<prism::hydra::RenderSettings> _pendingSettings;
    HdRenderThread *_thread = nullptr;
    std::shared_ptr<prism::hydra::RenderDrive> _drive;
    std::shared_ptr<prism::hydra::TaskContext> _taskContext;
    // The textures that the render buffers give a host's own tasks.
    std::shared_ptr<prism::hydra::StockCards> _stockCards;
    std::shared_ptr<prism::hydra::SelectionSettings> _selectionSettings;
    PrismTransportFilter *_transport = nullptr;
    // The delegate's rprims in the render index (index_rprims.h).
    std::shared_ptr<PrismRprimIds> _rprimIds;
    HdResourceRegistrySharedPtr _resources;
    bool _authoredSettingsDirty = true;
    SdfPathVector _renderSettingsPaths;
    std::map<SdfPath, std::vector<size_t>> _renderSettingsOrder;
    VtDictionary _authoredSettings;
    // Settings the host set through SetRenderSetting: the prim no longer
    // overrides them.
    std::set<std::string> _hostSettings;
    void _SetSetting(TfToken const &key, VtValue const &value);
    // The render settings prim the prism:* settings and the material binding
    // purposes came from (empty: none).
    SdfPath _activeRenderSettings;
    std::map<SdfPath, TfToken> _knownPrimTypes;
};

PXR_NAMESPACE_CLOSE_SCOPE
