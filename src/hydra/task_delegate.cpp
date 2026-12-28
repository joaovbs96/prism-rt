#include "task_delegate.h"
#include "backdrop_scene_index.h"

#include "index_rprims.h"
#include "render_buffer.h"
#include "render_drive.h"
#include "render_pass.h"
#include "scene_filters.h"
#include "scene_bridge.h"
#include "selection_settings.h"
#include "native_tasks.h"
#include "stock_cards.h"
#include "transport_filter.h"
#include "device/device.h"
#include "device/device_teardown.h"
#include "output/aov.h"
#include "core/frame_timeline.h"
#include "core/load_profile.h"
#include "prism/version.h"
#include "renderer/render_setting_table.h"
#include "renderer/logger.h"

#include "pxr/imaging/hd/aov.h"
#include "pxr/imaging/hd/camera.h"
#include "pxr/imaging/hd/driver.h"
#include "pxr/imaging/hd/instancer.h"
#include "pxr/imaging/hd/instancedBySchema.h"
#include "pxr/imaging/hd/instancerTopologySchema.h"
#include "pxr/imaging/hd/rprim.h"
#include "pxr/imaging/hd/material.h"
#include "pxr/imaging/hd/renderThread.h"
#include "pxr/imaging/hd/resourceRegistry.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/imaging/hd/legacyTaskSchema.h"
#include "pxr/imaging/hd/lightSchema.h"
#include "pxr/imaging/hd/renderProductSchema.h"
#include "pxr/imaging/hd/renderSettingsSchema.h"
#include "pxr/imaging/hd/sceneGlobalsSchema.h"
#include "pxr/imaging/hd/utils.h"
#include "pxr/imaging/hd/selectionsSchema.h"
#include "pxr/imaging/hgi/hgi.h"
#include "pxr/imaging/hgi/tokens.h"
#include "pxr/base/tf/diagnostic.h"
#include "pxr/usd/sdf/assetPath.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <mutex>
#include <limits>
#include <map>
#include <utility>

PXR_NAMESPACE_OPEN_SCOPE
// Hydra's per-resource reload (HdResourceRegistry::ReloadResource): textures
// go to the scene bridge. Hosts keep the registry after the delegate is
// destroyed, so the delegate detaches it; the lock spans the call for that.
class PrismResourceRegistry final : public HdResourceRegistry
{
public:
    using Reload = std::function<void(std::string const &)>;
    void SetReload(Reload reload)
    {
        std::lock_guard lock(_mutex);
        _reload = std::move(reload);
    }
    void ReloadResource(TfToken const &resourceType, std::string const &path) override
    {
        if (resourceType != HdResourceTypeTokens->texture) {
            prism::logging::Current().debug("hydra", "ReloadResource: ignoring the " +
                resourceType.GetString() + " resource '" + path + "'");
            return;
        }
        std::lock_guard lock(_mutex);
        if (_reload) _reload(path);
    }
private:
    std::mutex _mutex;
    Reload _reload;
};

PrismTaskDelegate::PrismTaskDelegate()
    : _renderThread(std::make_unique<HdRenderThread>()),
      _thread(_renderThread.get()),
      _drive(std::make_shared<prism::hydra::RenderDrive>()),
      _taskContext(std::make_shared<prism::hydra::TaskContext>()),
      _stockCards(std::make_shared<prism::hydra::StockCards>()),
      _selectionSettings(_taskContext->selectionSettings),
      _rprimIds(std::make_shared<PrismRprimIds>(_drive)),
      _resources(std::make_shared<PrismResourceRegistry>())
{
    static_cast<PrismResourceRegistry &>(*_resources).SetReload([this](std::string const &path) {
        if (_bridge) _bridge->ReloadResource(path);
    });
    _stockCards->SetPresentation(_taskContext->cardPresentation);
}

void PrismTaskDelegate::SetDrivers(HdDriverVector const &drivers)
{
    for (HdDriver const *driver : drivers)
        if (driver && driver->name == HgiTokens->renderDriver && driver->driver.IsHolding<Hgi *>())
            _stockCards->SetHgi(driver->driver.UncheckedGet<Hgi *>());
}

PrismTaskDelegate::~PrismTaskDelegate()
{
    static_cast<PrismResourceRegistry &>(*_resources).SetReload({});
    if (_sourceSceneIndex)
        _sourceSceneIndex->RemoveObserver(HdSceneIndexObserverPtr(this));
    if (_taskContext)
        _taskContext->bridge.store(nullptr);
    // The preparation worker and running preparation first, so neither the
    // render thread nor the teardown waits for them.
    if (_bridge)
        _bridge->Shutdown();
    if (_renderThread) {
        prism::load_profile::Scope profile("teardown.render_thread");
        _renderThread->StopThread();
    }
    prism::frame_timeline::Flush();
    _ownedBridge.reset();
    _bridge = nullptr;
}

void PrismTaskDelegate::SetTerminalSceneIndex(
    HdSceneIndexBaseRefPtr const &terminalSceneIndex)
{
    _transport = dynamic_cast<PrismTransportFilter *>(terminalSceneIndex.operator->());
    if (_transport) {
        // The transport filter's context replaces the delegate's own; a value
        // the host set before the render index existed carries over.
        _transport->GetTaskContext()->nativeTasks.store(_taskContext->nativeTasks.load());
        _transport->GetTaskContext()->cardPresentation->Enable(_taskContext->cardPresentation->Enabled());
        _taskContext = _transport->GetTaskContext();
        _sourceSceneIndex = _transport->GetSourceSceneIndex();
        _selectionSettings = _taskContext->selectionSettings;
        _stockCards->SetPresentation(_taskContext->cardPresentation);
    } else if (terminalSceneIndex) {
        // A host that builds its own HdRenderIndex for the delegate
        // (HdRenderIndex::New, as Hydra 1 hosts do) bypasses the plugin's
        // _CreateRenderer. Its render index applies the scene filters as
        // scene index plugins when the delegate came from the renderer plugin
        // registry; the ones it did not apply (a delegate made by
        // CreateRenderDelegate() has no renderer name to look them up by)
        // are applied here, so implicit surfaces, light linking and render
        // settings work in such hosts too.
        _sourceSceneIndex = PrismAppendMissingSceneFilters(terminalSceneIndex);
    }
    if (!_sourceSceneIndex)
        return;
    _backdropFilter = TfDynamic_cast<TfRefPtr<PrismBackdropSceneIndex>>(
        PrismFindSceneFilter(_sourceSceneIndex, PrismSceneFilter::Backdrop));
    _sceneFilterCounts = PrismCountSceneFilters(_sourceSceneIndex);

    _ownedBridge = std::make_unique<prism::hydra::SceneBridge>(
        _sourceSceneIndex, _renderThread.get(), _drive);
    _bridge = _ownedBridge.get();
    _bridge->SetCardPresentation(_taskContext->cardPresentation);
    {
        // Before the walk below: it then knows the backdrop's prims.
        const prism::hydra::RenderSettings settings =
            _pendingSettings ? *_pendingSettings : _bridge->GetSettings();
        _SyncBackdrop(settings);
    }
    if (_pendingSettings) {
        _bridge->SetSettings(*_pendingSettings);
        _pendingSettings.reset();
    }
    _taskContext->bridge.store(_bridge);
    _renderThread->SetRenderCallback([this] {
        _bridge->Render();
        if (!_renderThread->IsStopRequested()) prism::frame_timeline::Flush();
    });
    _renderThread->StartThread();
    _knownPrimTypes.clear();
    SdfPathVector pending{SdfPath::AbsoluteRootPath()};
    while (!pending.empty()) {
        auto path = pending.back(); pending.pop_back();
        _knownPrimTypes[path] = _sourceSceneIndex->GetPrim(path).primType;
        auto children = _sourceSceneIndex->GetChildPrimPaths(path);
        pending.insert(pending.end(), children.begin(), children.end());
    }
    _RefreshRenderSettingsPaths();
    _sourceSceneIndex->AddObserver(HdSceneIndexObserverPtr(this));
}

void PrismTaskDelegate::Update()
{
    _updating = true;
    _SyncAuthoredSettings();
    _updating = false;
}

const TfTokenVector &PrismTaskDelegate::GetSupportedRprimTypes() const
{ return PrismRprimIds::SupportedTypes(); }
const TfTokenVector &PrismTaskDelegate::GetSupportedSprimTypes() const
{ static const TfTokenVector v{HdPrimTypeTokens->camera}; return v; }
const TfTokenVector &PrismTaskDelegate::GetSupportedBprimTypes() const
{ static const TfTokenVector v{HdPrimTypeTokens->renderBuffer}; return v; }
HdResourceRegistrySharedPtr PrismTaskDelegate::GetResourceRegistry() const
{ return _resources; }

HdRenderPassSharedPtr PrismTaskDelegate::CreateRenderPass(
    HdRenderIndex *index, HdRprimCollection const &collection)
{ return std::make_shared<PrismRenderPass>(index, collection, _bridge, _thread, _rprimIds); }
// The bridge reads instancers from the scene index, but a host's own render
// index (HdRenderIndex::New) inserts every instancer it is given and later
// marks it dirty: without an instancer to track, its change tracker reports a
// coding error for each one. A plain HdInstancer, never synced, keeps the
// tracker consistent.
HdInstancer *PrismTaskDelegate::CreateInstancer(HdSceneDelegate *delegate, SdfPath const &id)
{ return new HdInstancer(delegate, id); }
void PrismTaskDelegate::DestroyInstancer(HdInstancer *p) { delete p; }
// Rprims without data (index_rprims.h): the render pass renders from the
// scene index, and Hydra's pick and selection tasks resolve and encode the
// render index's prim ids through them.
HdRprim *PrismTaskDelegate::CreateRprim(TfToken const &type, SdfPath const &id)
{
    auto const &types = PrismRprimIds::SupportedTypes();
    if (std::find(types.begin(), types.end(), type) == types.end()) return nullptr;
    return new PrismIndexRprim(id, _rprimIds);
}
void PrismTaskDelegate::DestroyRprim(HdRprim *p) { delete p; }
HdSprim *PrismTaskDelegate::CreateSprim(TfToken const &type, SdfPath const &id)
{ return type == HdPrimTypeTokens->camera ? new HdCamera(id) : nullptr; }
HdSprim *PrismTaskDelegate::CreateFallbackSprim(TfToken const &type)
{ return type == HdPrimTypeTokens->camera ? new HdCamera(SdfPath::EmptyPath()) : nullptr; }
void PrismTaskDelegate::DestroySprim(HdSprim *p) { delete p; }
HdBprim *PrismTaskDelegate::CreateBprim(TfToken const &type, SdfPath const &id)
{ return type == HdPrimTypeTokens->renderBuffer ? new PrismRenderBuffer(id, _thread, _drive, _stockCards->MakeOutput()) : nullptr; }
HdBprim *PrismTaskDelegate::CreateFallbackBprim(TfToken const &type)
{ return type == HdPrimTypeTokens->renderBuffer
    ? new PrismRenderBuffer(SdfPath::EmptyPath(), _thread, _drive, _stockCards->MakeOutput()) : nullptr; }
void PrismTaskDelegate::DestroyBprim(HdBprim *p)
{
    if (_bridge)
        _bridge->RemoveRenderBuffer(dynamic_cast<HdRenderBuffer *>(p));
    delete p;
}
// After the sync and before the tasks execute: the first frame has the backdrop.
void PrismTaskDelegate::CommitResources(HdChangeTracker *)
{
    if (std::exchange(_backdropPending, false)) _SyncBackdrop(_CurrentSettings());
}

HdAovDescriptor PrismTaskDelegate::GetDefaultAovDescriptor(TfToken const &name) const
{
    // The colour and the denoised colour clear to transparent black, so the
    // pixels a pass has not reached yet composite as empty.
    if (name == HdAovTokens->color)
        return {HdFormatFloat32Vec4, false, VtValue(GfVec4f(0, 0, 0, 0))};
    if (name == HdAovTokens->depth)
        return {HdFormatFloat32, false, VtValue(1.0f)};
    if (name == HdAovTokens->cameraDepth)
        return {HdFormatFloat32, false,
                VtValue(std::numeric_limits<float>::infinity())};
    // World position (Pworld, also P) and the light AOVs (albedo, diffuse,
    // specular, emission; src/output/aov.h).
    const auto kind = prism::output::AovKindFromName(name.GetString());
    // The denoised colour (docs/denoising.md), like the colour.
    if (kind == prism::output::AovKind::Denoised)
        return {HdFormatFloat32Vec4, false, VtValue(GfVec4f(0, 0, 0, 0))};
    if (name == HdAovTokens->normal || name == HdAovTokens->Neye ||
        name == HdAovTokens->Peye || kind == prism::output::AovKind::Pworld ||
        prism::output::LightAov(kind))
        return {HdFormatFloat32Vec3, false, VtValue(GfVec3f(0))};
    if (name == TfToken("primvars:st"))
        return {HdFormatFloat32Vec2, false, VtValue(GfVec2f(0))};
    if (name == HdAovTokens->primId || name == HdAovTokens->instanceId ||
        name == HdAovTokens->elementId)
        return {HdFormatInt32, false, VtValue(-1)};
    // A material's value ("shader:<name>"): three floats whatever its type,
    // which the materials alone know.
    if (HdParsedAovToken const parsed(name); parsed.isShader && !parsed.name.IsEmpty())
        return {HdFormatFloat32Vec3, false, VtValue(GfVec3f(0))};
    return {};
}

TfToken PrismTaskDelegate::GetMaterialBindingPurpose() const { return HdTokens->full; }
TfTokenVector PrismTaskDelegate::GetMaterialRenderContexts() const
{ return {TfToken("mtlx"), TfToken()}; }
TfTokenVector PrismTaskDelegate::GetRenderSettingsNamespaces() const
{ return {TfToken("prism")}; }

prism::hydra::RenderSettings PrismTaskDelegate::_CurrentSettings() const
{
    if (_bridge) return _bridge->GetSettings();
    return _pendingSettings ? *_pendingSettings : prism::hydra::RenderSettings{};
}

VtDictionary PrismTaskDelegate::GetRenderStats() const
{
    VtDictionary result = _bridge ? _bridge->GetStats() : VtDictionary{};
    // After the bridge's converged state: the number of a finished render is
    // its final image's.
    result["imageRevision"] = VtValue(static_cast<int64_t>(_drive->ImageRevision()));
    // The build's version, for hosts that gate on it before they build a
    // render index: the string, and major * 10000 + minor * 100 + patch to compare.
    const std::string version = prism::Version();
    int parts[3] = {0, 0, 0};
    std::sscanf(version.c_str(), "%d.%d.%d", &parts[0], &parts[1], &parts[2]);
    result["prismVersion"] = VtValue(version);
    result["prismVersionNumber"] = VtValue(parts[0] * 10000 + parts[1] * 100 + parts[2]);
    result["activeRenderSettings"] = VtValue(_activeRenderSettings.GetString());
    // Where the scene filters (scene_filters.h) came from: the host's scene
    // index plugins, or the delegate.
    result["sceneFiltersFromHost"] = VtValue(static_cast<int64_t>(_sceneFilterCounts.fromHost));
    result["sceneFiltersOwn"] = VtValue(static_cast<int64_t>(_sceneFilterCounts.own));
    // Process-wide: GPU devices handed to a teardown thread (device_teardown.h).
    const auto teardowns = prism::device::Teardowns();
    result["gpuTeardowns"] = VtValue(static_cast<int64_t>(teardowns.started));
    result["gpuTeardownsRunning"] = VtValue(static_cast<int64_t>(teardowns.running));
    // Process-wide: device creations running (a GPU device's takes seconds).
    result["deviceCreationsRunning"] = VtValue(static_cast<int64_t>(prism::device::DeviceCreationsRunning()));
    result["selectionOffsetMilliseconds"] = VtValue(
        _taskContext->selectionOffsetNanoseconds.load(
            std::memory_order_relaxed) / 1.0e6);
    result["selectionOffsetCalls"] = VtValue(static_cast<int64_t>(
        _taskContext->selectionOffsetCalls.load(std::memory_order_relaxed)));
    result["selectionPathsVisited"] = VtValue(static_cast<int64_t>(
        _taskContext->selectionPathsVisited.load(std::memory_order_relaxed)));
    result["selectionOffsetCacheHits"] = VtValue(static_cast<int64_t>(
        _taskContext->selectionOffsetCacheHits.load(
            std::memory_order_relaxed)));
    result["selectionOffsetCacheMisses"] = VtValue(static_cast<int64_t>(
        _taskContext->selectionOffsetCacheMisses.load(
            std::memory_order_relaxed)));
    result["pickMilliseconds"] = VtValue(
        _taskContext->pickNanoseconds.load(std::memory_order_relaxed) / 1.0e6);
    result["pickCalls"] = VtValue(static_cast<int64_t>(
        _taskContext->pickCalls.load(std::memory_order_relaxed)));
    result["presentationUploadBytes"] = VtValue(static_cast<int64_t>(
        _taskContext->presentationUploadBytes.load(std::memory_order_relaxed)));
    result["presentationUploadCalls"] = VtValue(static_cast<int64_t>(
        _taskContext->presentationUploadCalls.load(std::memory_order_relaxed)));
    result["presentationSkippedUploads"] = VtValue(static_cast<int64_t>(
        _taskContext->presentationSkippedUploads.load(std::memory_order_relaxed)));
    result["presentationAtlasBytes"] = VtValue(static_cast<int64_t>(
        _taskContext->presentationAtlasBytes.load(std::memory_order_relaxed)));
    result["presentationAtlasDraws"] = VtValue(static_cast<int64_t>(
        _taskContext->presentationAtlasDraws.load(std::memory_order_relaxed)));
    // prism:hydra:gpuPresentation: where the last preview lay ("gpu" or "host"), why not on the
    // GPU, and the previews that stayed there and were copied into a viewport there.
    auto const &presentation = *_taskContext->cardPresentation;
    result["presentationPath"] = VtValue(std::string(presentation.Path()));
    result["presentationFallbackReason"] = VtValue(presentation.Fallback());
    result["presentationCardPreviews"] = VtValue(static_cast<int64_t>(presentation.published.load()));
    result["presentationCardCopies"] = VtValue(static_cast<int64_t>(presentation.drawn.load()));
    // Outputs of such previews whose readers waited for a copy to host memory.
    result["presentationCardReads"] = VtValue(static_cast<int64_t>(presentation.read.load()));
    // A host's own tasks, or a program that asks the colour buffer for its texture
    // (HdRenderBuffer::GetResource): the textures given, the working copies drawn for them, and the
    // draws that got none, by reason.
    result["presentationTextures"] = VtValue(static_cast<int64_t>(presentation.StockAnswers()));
    result["presentationTextureDraws"] = VtValue(static_cast<int64_t>(presentation.stockDraws.load()));
    VtDictionary refused;
    for (auto const &[reason, count] : presentation.StockEmptyAnswers())
        refused[reason] = VtValue(static_cast<int64_t>(count));
    result["presentationNoTextures"] = VtValue(refused);
    // The switched tasks (prism:hydra:nativeTasks): executions of Prism's own
    // and of the host's stock tasks.
    result["nativeTaskRuns"] = VtValue(static_cast<int64_t>(
        _taskContext->nativeTaskRuns.load(std::memory_order_relaxed)));
    result["hostTaskRuns"] = VtValue(static_cast<int64_t>(
        _taskContext->hostTaskRuns.load(std::memory_order_relaxed)));
    return result;
}
bool PrismTaskDelegate::IsPaused() const { return _thread->IsPauseRequested(); }
bool PrismTaskDelegate::IsStopped() const { return !_thread->IsRendering(); }
bool PrismTaskDelegate::Pause()
{
    _thread->PauseRender();
    if (_bridge) _bridge->RestoreHostThread();
    return true;
}
bool PrismTaskDelegate::Resume() { _thread->ResumeRender(); return true; }
bool PrismTaskDelegate::Stop(bool) {
    // HdRenderThread exposes only the blocking StopRender operation here.
    // The bridge also keeps its preparation worker from restarting it.
    if (_bridge) _bridge->Stop();
    else _thread->StopRender();
    return true;
}
bool PrismTaskDelegate::Restart()
{ if (_bridge) _bridge->RestartAccumulation(); return true; }

std::vector<size_t> PrismTaskDelegate::_GetSceneIndexOrder(
    SdfPath const &path) const
{
    SdfPathVector ancestry;
    for (SdfPath current = path;
         current != SdfPath::AbsoluteRootPath() && !current.IsEmpty();
         current = current.GetParentPath())
        ancestry.push_back(current);
    std::reverse(ancestry.begin(), ancestry.end());

    std::vector<size_t> order;
    order.reserve(ancestry.size());
    SdfPath parent = SdfPath::AbsoluteRootPath();
    for (SdfPath const &child : ancestry) {
        const SdfPathVector children = _sourceSceneIndex->GetChildPrimPaths(parent);
        const auto found = std::find(children.begin(), children.end(), child);
        order.push_back(found == children.end()
            ? std::numeric_limits<size_t>::max()
            : static_cast<size_t>(found - children.begin()));
        parent = child;
    }
    return order;
}

void PrismTaskDelegate::_RefreshRenderSettingsPaths()
{
    _renderSettingsPaths.clear();
    _renderSettingsOrder.clear();
    for (auto const &[path, type] : _knownPrimTypes) {
        if (type != HdPrimTypeTokens->renderSettings) continue;
        _renderSettingsPaths.push_back(path);
        _renderSettingsOrder.emplace(path, _GetSceneIndexOrder(path));
    }
    std::sort(_renderSettingsPaths.begin(), _renderSettingsPaths.end(),
        [this](SdfPath const &a, SdfPath const &b) {
            const auto &aOrder = _renderSettingsOrder.at(a);
            const auto &bOrder = _renderSettingsOrder.at(b);
            const size_t common = std::min(aOrder.size(), bOrder.size());
            for (size_t i = 0; i < common; ++i) {
                if (aOrder[i] != bOrder[i])
                    // Initial population visits the last child first because
                    // it pushes children onto a LIFO traversal stack.
                    return aOrder[i] > bOrder[i];
            }
            return aOrder.size() < bOrder.size();
        });
}

// The prims of a view or a host, which the snapshots do not hold.
static bool _IsViewPrim(TfToken const &type)
{
    return type == HdPrimTypeTokens->camera || type == HdPrimTypeTokens->renderSettings ||
        type == HdPrimTypeTokens->renderBuffer || type == HdPrimTypeTokens->task;
}

static bool _NeedsSceneRebuild(HdSceneIndexPrim const &prim)
{
    if (_IsViewPrim(prim.primType) ||
        HdLegacyTaskSchema::GetFromParent(prim.dataSource)) return false;
    // Light filters and other light-like prims Prism does not render.
    if (!HdPrimTypeIsLight(prim.primType) &&
        HdLightSchema::GetFromParent(prim.dataSource)) return false;
    return true;
}

// True when a prim and its descendants hold only materials (anything below a
// material is part of its network) under untyped or scope prims: nothing that
// renders until a binding names a material.
static bool _OnlyMaterialsBelow(HdSceneIndexBase const &sender, SdfPath const &root)
{
    std::vector<SdfPath> pending{root};
    bool material = false;
    while (!pending.empty()) {
        const SdfPath path = pending.back();
        pending.pop_back();
        const TfToken type = sender.GetPrim(path).primType;
        if (type == HdPrimTypeTokens->material) {
            material = true;
            continue;
        }
        if (!type.IsEmpty() && type != TfToken("scope")) return false;
        const SdfPathVector children = sender.GetChildPrimPaths(path);
        pending.insert(pending.end(), children.begin(), children.end());
    }
    return material;
}

// True when a removal takes only view prims, as a host's AOV switch does, and
// the scopes or untyped prims above them (without any below: an instance).
static bool _OnlyViewPrimsBelow(std::map<SdfPath, TfToken> const &types, SdfPath const &root)
{
    bool view = false;
    for (auto it = types.lower_bound(root); it != types.end() && it->first.HasPrefix(root);) {
        auto const &[path, type] = *it++;
        view = _IsViewPrim(type);
        if (!view && ((!type.IsEmpty() && type != TfToken("scope")) ||
                      it == types.end() || !it->first.HasPrefix(path))) return false;
    }
    return view;
}

void PrismTaskDelegate::PrimsAdded(HdSceneIndexBase const &sender,
                                   AddedPrimEntries const &entries)
{
    if (!entries.empty()) {
        _taskContext->selectionSceneRevision.fetch_add(1, std::memory_order_relaxed);
        _taskContext->instanceTopologyRevision.fetch_add(1, std::memory_order_relaxed);
    }
    using prism::hydra::StructuralChange;
    std::vector<prism::hydra::SceneDirtyNotice> notices;
    bool renderSettingsChanged = false;
    for (auto const& entry : entries) {
        auto previous = _knownPrimTypes.find(entry.primPath);
        const TfToken previousType = previous == _knownPrimTypes.end() ? TfToken{} : previous->second;
        auto next = previous == _knownPrimTypes.end() ? _knownPrimTypes.upper_bound(entry.primPath) : std::next(previous);
        const bool hadChildren = next != _knownPrimTypes.end() && next->first.HasPrefix(entry.primPath);
        const bool previousWasRenderSettings = previousType == HdPrimTypeTokens->renderSettings;
        renderSettingsChanged = renderSettingsChanged ||
            entry.primType == HdPrimTypeTokens->renderSettings || previousWasRenderSettings;
        auto const &geometryTypes = PrismRprimIds::SupportedTypes();
        const bool previousWasGeometry =
            std::find(geometryTypes.begin(), geometryTypes.end(), previousType) != geometryTypes.end();
        if (HdPrimTypeIsLight(entry.primType) && !previousWasGeometry && !hadChildren &&
            (previousType.IsEmpty() || HdPrimTypeIsLight(previousType))) {
            // Lights are rebuilt on their own, without the geometry.
            notices.push_back({prism::hydra::SceneDirtyKind::Environment, {entry.primPath},
                               entry.primPath.GetString() + ": light added"});
        } else if (entry.primType == HdPrimTypeTokens->material && previous == _knownPrimTypes.end() &&
                   !hadChildren) {
            // A new material changes nothing until something binds it, and
            // that binding arrives as its own notice: it is captured as a
            // material edit, without converting the geometry again.
            notices.push_back({prism::hydra::SceneDirtyKind::Material, {entry.primPath},
                               entry.primPath.GetString() + ": material added"});
        } else if ((entry.primType.IsEmpty() || entry.primType == TfToken("scope")) &&
                   previous == _knownPrimTypes.end() && !hadChildren &&
                   _OnlyMaterialsBelow(sender, entry.primPath)) {
            // A new group of materials (a looks scope): each material below
            // is added as a material edit by its own entry.
        } else if (_NeedsSceneRebuild(sender.GetPrim(entry.primPath)) || previousWasGeometry || hadChildren) {
            StructuralChange change{previous == _knownPrimTypes.end() ? StructuralChange::Operation::Add :
                StructuralChange::Operation::Replace, entry.primPath,previousType,entry.primType,hadChildren};
            notices.push_back({prism::hydra::SceneDirtyKind::Structure,{entry.primPath},{},{change}});
        }
        _knownPrimTypes[entry.primPath] = entry.primType;
        if (entry.primType == HdPrimTypeTokens->renderSettings || previousWasRenderSettings)
            _authoredSettingsDirty = true;
    }
    if (renderSettingsChanged) _RefreshRenderSettingsPaths();
    if (_bridge && !notices.empty()) _bridge->MarkSceneDirtyBatch(notices);
}

void PrismTaskDelegate::PrimsRemoved(HdSceneIndexBase const &,
                                     RemovedPrimEntries const &entries)
{
    if (!entries.empty()) {
        _taskContext->selectionSceneRevision.fetch_add(1, std::memory_order_relaxed);
        _taskContext->instanceTopologyRevision.fetch_add(1, std::memory_order_relaxed);
    }
    using prism::hydra::StructuralChange;
    std::vector<prism::hydra::SceneDirtyNotice> notices;
    bool renderSettingsChanged = false;
    for (auto const& entry : entries) {
        auto previous = _knownPrimTypes.find(entry.primPath);
        const TfToken previousType = previous == _knownPrimTypes.end() ? TfToken{} : previous->second;
        auto next = previous == _knownPrimTypes.end() ? _knownPrimTypes.lower_bound(entry.primPath) : std::next(previous);
        const bool hadChildren = next != _knownPrimTypes.end() && next->first.HasPrefix(entry.primPath);
        StructuralChange change{previous == _knownPrimTypes.end() ? StructuralChange::Operation::Unknown :
            StructuralChange::Operation::Remove,entry.primPath,previousType,{},hadChildren};
        if (previous != _knownPrimTypes.end() && !hadChildren && HdPrimTypeIsLight(previousType))
            notices.push_back({prism::hydra::SceneDirtyKind::Environment, {entry.primPath},
                               entry.primPath.GetString() + ": light removed"});
        else if (!_OnlyViewPrimsBelow(_knownPrimTypes, entry.primPath))
            notices.push_back({prism::hydra::SceneDirtyKind::Structure,{entry.primPath},{},{change}});
        if (previous != _knownPrimTypes.end() && !hadChildren) {
            if (previousType == HdPrimTypeTokens->renderSettings) {
                _authoredSettingsDirty = true; renderSettingsChanged = true;
            }
            _knownPrimTypes.erase(previous);
        } else {
            // Ancestor/unknown removal remains a conservative subtree operation.
            for (auto it = _knownPrimTypes.lower_bound(entry.primPath);
                 it != _knownPrimTypes.end() && it->first.HasPrefix(entry.primPath);) {
                if (it->second == HdPrimTypeTokens->renderSettings) {
                    _authoredSettingsDirty = true; renderSettingsChanged = true;
                }
                it = _knownPrimTypes.erase(it);
            }
        }
    }
    if (renderSettingsChanged) _RefreshRenderSettingsPaths();
    if (_bridge && !notices.empty()) _bridge->MarkSceneDirtyBatch(notices);
}

void PrismTaskDelegate::PrimsDirtied(HdSceneIndexBase const &sender,
                                     DirtiedPrimEntries const &entries)
{
    std::vector<prism::hydra::SceneDirtyNotice> notices;
    for (const DirtiedPrimEntry &entry : entries) {
        const auto prim = sender.GetPrim(entry.primPath);
        bool selectionEncodingChanged = entry.dirtyLocators.IsEmpty();
        bool instanceTopologyChanged = entry.dirtyLocators.IsEmpty();
        for (HdDataSourceLocator const &locator : entry.dirtyLocators) {
            auto intersects = [&](HdDataSourceLocator const &schema) {
                return locator.HasPrefix(schema) || schema.HasPrefix(locator);
            };
            selectionEncodingChanged = selectionEncodingChanged ||
                intersects(HdSelectionsSchema::GetDefaultLocator()) ||
                intersects(HdInstancedBySchema::GetDefaultLocator()) ||
                intersects(HdInstancerTopologySchema::GetDefaultLocator());
            instanceTopologyChanged = instanceTopologyChanged ||
                intersects(HdInstancedBySchema::GetDefaultLocator()) ||
                intersects(HdInstancerTopologySchema::GetDefaultLocator());
        }
        if (selectionEncodingChanged)
            _taskContext->selectionSceneRevision.fetch_add(
                1, std::memory_order_relaxed);
        if (instanceTopologyChanged)
            _taskContext->instanceTopologyRevision.fetch_add(
                1, std::memory_order_relaxed);
        if (prim.primType == HdPrimTypeTokens->renderSettings) {
            _authoredSettingsDirty = true;
            continue;
        }
        bool selectionOnly = !entry.dirtyLocators.IsEmpty();
        for (const HdDataSourceLocator &locator : entry.dirtyLocators) {
            if (!locator.HasPrefix(HdSelectionsSchema::GetDefaultLocator())) {
                selectionOnly = false;
                break;
            }
        }
        if (selectionOnly) continue;
        // Timeline changes arrive as root sceneGlobals notices as well as
        // per-prim notices for animated data. The renderer captures sampled
        // values from those prims, so the root notice must not force a global
        // scene recapture and cancel that targeted work.
        if (entry.primPath == SdfPath::AbsoluteRootPath() &&
            prim.primType.IsEmpty()) {
            // A new active render settings prim (scene globals).
            for (HdDataSourceLocator const &locator : entry.dirtyLocators)
                if (locator.Intersects(HdSceneGlobalsSchema::GetActiveRenderSettingsPrimLocator()))
                    _authoredSettingsDirty = true;
            continue;
        }
        if (_NeedsSceneRebuild(prim)) {
            if (_bridge) {
                bool marked = false;
                for (const HdDataSourceLocator &locator : entry.dirtyLocators) {
                    prism::hydra::SceneDirtyKind kind =
                        prism::hydra::SceneDirtyKind::Unknown;
                    const std::string text = locator.GetString();
                    // These locators affect Hydra's display representation,
                    // but are not consumed by Prism's retained snapshot.
                    if (text.rfind("extent", 0) == 0 ||
                        text.rfind("displayStyle", 0) == 0) {
                        marked = true;
                        continue;
                    }
                    SdfPathVector dirtyPaths{entry.primPath};
                    if (HdPrimTypeIsLight(prim.primType))
                        kind = prism::hydra::SceneDirtyKind::Environment;
                    else if (prim.primType == HdPrimTypeTokens->material)
                        kind = prism::hydra::SceneDirtyKind::Material;
                    else if (prim.primType == HdPrimTypeTokens->geomSubset) {
                        // Subset data is captured with its parent mesh. Hydra
                        // exposes materialBindings at the root, while subset
                        // topology lives below geomSubset.
                        kind = text.rfind("materialBindings", 0) == 0
                            ? prism::hydra::SceneDirtyKind::Material
                            : prism::hydra::SceneDirtyKind::Prototype;
                        dirtyPaths.push_back(entry.primPath.GetParentPath());
                    }
                    else if (prim.primType == HdPrimTypeTokens->volume ||
                             prim.primType == TfToken("openvdbAsset") ||
                             prim.primType == TfToken("field3dAsset")) {
                        // Volumes are read when the snapshot is built: any edit rebuilds it.
                    }
                    else if (text.rfind("xform", 0) == 0 ||
                        text.rfind("visibility", 0) == 0 ||
                        text.rfind("purpose", 0) == 0 ||
                        text.rfind("instancerTopology", 0) == 0 ||
                        (prim.primType == HdPrimTypeTokens->instancer && text.rfind("primvars", 0) == 0))
                        kind = prism::hydra::SceneDirtyKind::Placement;
                    else if (text.rfind("mesh", 0) == 0 || text.rfind("sphere", 0) == 0 ||
                             text.rfind("basisCurves", 0) == 0 || text.rfind("primvars", 0) == 0)
                        kind = prism::hydra::SceneDirtyKind::Prototype;
                    else if (text.rfind("materialBindings", 0) == 0)
                        kind = prism::hydra::SceneDirtyKind::Material;
                    else if (!prim.dataSource) {
                        // UsdImaging also announces edits of class prims and
                        // instance proxies, which the scene leaves out.
                        marked = true;
                        continue;
                    }
                    notices.push_back({kind, std::move(dirtyPaths),
                        entry.primPath.GetString() + ": " + text});
                    marked = true;
                }
                if (!marked) notices.push_back({
                    prism::hydra::SceneDirtyKind::Unknown, {entry.primPath},
                    entry.primPath.GetString() + ": empty dirty locator set"});
            }
        }
    }
    if (_bridge) _bridge->MarkSceneDirtyBatch(notices);
}

void PrismTaskDelegate::PrimsRenamed(HdSceneIndexBase const &,
                                     RenamedPrimEntries const &entries)
{
    _taskContext->selectionSceneRevision.fetch_add(1, std::memory_order_relaxed);
    _taskContext->instanceTopologyRevision.fetch_add(1, std::memory_order_relaxed);
    SdfPathVector paths;
    std::vector<prism::hydra::StructuralChange> changes;
    bool renderSettingsChanged = false;
    for (auto const& entry : entries) {
        auto previous = _knownPrimTypes.find(entry.oldPrimPath);
        TfToken oldType = previous == _knownPrimTypes.end() ? TfToken{} : previous->second;
        changes.push_back({prism::hydra::StructuralChange::Operation::Rename,
            entry.oldPrimPath,oldType,oldType,true,entry.newPrimPath});
        std::vector<std::pair<SdfPath, TfToken>> moved;
        for (auto it = _knownPrimTypes.lower_bound(entry.oldPrimPath);
             it != _knownPrimTypes.end() && it->first.HasPrefix(entry.oldPrimPath);) {
            renderSettingsChanged = renderSettingsChanged ||
                it->second == HdPrimTypeTokens->renderSettings;
            moved.emplace_back(it->first.ReplacePrefix(entry.oldPrimPath, entry.newPrimPath), it->second);
            it = _knownPrimTypes.erase(it);
        }
        for (auto const& item : moved) _knownPrimTypes.insert(item);
        paths.push_back(entry.oldPrimPath);
        paths.push_back(entry.newPrimPath);
    }
    if (renderSettingsChanged) {
        _authoredSettingsDirty = true;
        _RefreshRenderSettingsPaths();
    }
    if (_bridge && !paths.empty())
        _bridge->MarkSceneDirtyBatch({{prism::hydra::SceneDirtyKind::Structure,paths,{},changes}});
}

PXR_NAMESPACE_CLOSE_SCOPE
