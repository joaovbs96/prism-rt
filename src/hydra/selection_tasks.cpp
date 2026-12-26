// The selection highlight: a selection tracker that encodes the delegate's
// picking ids, and the colorize-selection task that draws with it.
#include "native_tasks_impl.h"
#include "scene_bridge.h"
#include "render_buffer.h"
#include "selection_settings.h"
#include <pxr/imaging/hd/camera.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/selection.h>
#include <pxr/imaging/hd/selectionsSchema.h>
#include <pxr/imaging/hd/selectionSchema.h>
#include <pxr/imaging/hd/instanceIndicesSchema.h>
#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdx/colorizeSelectionTask.h>
#include <pxr/imaging/hdx/aovInputTask.h>
#include <pxr/imaging/hdx/pickFromRenderBufferTask.h>
#include <pxr/imaging/hdx/selectionTracker.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/imaging/hdx/effectsShader.h>
#include <pxr/imaging/hdx/hgiConversions.h>
#include <pxr/imaging/cameraUtil/conformWindow.h>
#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/blitCmds.h>
#include <pxr/imaging/hgi/blitCmdsOps.h>
#include <pxr/imaging/hgi/shaderFunction.h>
#include <pxr/imaging/hgi/shaderProgram.h>
#include <pxr/imaging/hgi/sampler.h>
#include <cstring>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <set>
#include <tuple>
#include <map>
#include <mutex>

PXR_NAMESPACE_OPEN_SCOPE
namespace {

void AppendInstanceSelection(
    std::vector<prism::hydra::PickingTable::InstanceLevel> const &chain,
    HdSelectionSchema const& selection, std::set<int>* selected)
{
    std::map<SdfPath,std::set<int>> constraints;
    const auto nested = selection.GetNestedInstanceIndices();
    for (size_t i=0;i<nested.GetNumElements();++i) {
        const auto level=nested.GetElement(i);
        if (!level.GetInstancer() || !level.GetInstanceIndices()) return;
        const auto values=level.GetInstanceIndices()->GetTypedValue(0);
        constraints[level.GetInstancer()->GetTypedValue(0)]={values.begin(),values.end()};
    }
    if (chain.empty()) return;
    auto translated = prism::hydra::TranslatePickingInstanceSelection(
        chain, constraints, false);
    selected->insert(translated.begin(), translated.end());
}

void AppendUsdviewSelection(
    std::vector<prism::hydra::PickingTable::InstanceLevel> const &chain,
    SdfPath const &path,
    std::map<SdfPath, std::set<int>> const& selections,
    std::set<int>* selected,
    bool* fullySelected,
    bool* constrainedByIndexedSelection,
    bool* constrainedByWholeSelection)
{
    if (selections.empty()) return;
    // A whole authored prim selection applies to renderable descendants.
    for (const auto& [selectionPath, indices] : selections) {
        if (indices.count(-1) && path.HasPrefix(selectionPath)) {
            *constrainedByWholeSelection = true;
            *fullySelected = true;
            return;
        }
    }
    if (chain.empty()) return;

    bool constrained = false;
    for (auto const &level : chain) {
        const auto constraint = selections.find(level.instancerPath);
        constrained = constrained || constraint != selections.end();
        if (constraint != selections.end()) {
            if (constraint->second.count(-1))
                *constrainedByWholeSelection = true;
            else
                *constrainedByIndexedSelection = true;
        }
    }
    if (constrained) {
        auto translated = prism::hydra::TranslatePickingInstanceSelection(
            chain, selections, true);
        selected->insert(translated.begin(), translated.end());
    }
}

// Hdx's compositor is reusable; only its legacy Rprim-ID encoding is replaced.
class NativeSelectionTracker final : public HdxSelectionTracker {
public:
    std::shared_ptr<const prism::hydra::PublishedFrame> frame;
    NativeSelectionTracker(HdSceneIndexBaseRefPtr scene,
                           std::shared_ptr<prism::hydra::TaskContext> context)
        : scene(std::move(scene)), context(std::move(context)) {}
    void SetInputs(
        std::shared_ptr<const prism::hydra::PublishedFrame> nextFrame,
        HdxSelectionTrackerSharedPtr const &source,
        bool selectEnabled, bool locateEnabled)
    {
        std::lock_guard lock(cacheMutex);
        const uint64_t sourceVersion = source ? source->GetVersion() : 0;
        const uint64_t sceneRevision =
            context->selectionSceneRevision.load(std::memory_order_relaxed);
        const uint64_t settingsRevision =
            context->selectionSettings->revision.load(std::memory_order_relaxed);
        const uint64_t topologyRevision =
            context->instanceTopologyRevision.load(std::memory_order_relaxed);
        auto const nextPicking = nextFrame ? nextFrame->picking : nullptr;
        const bool pickingChanged = nextPicking != picking;
        const bool changed = pickingChanged || source != sourceTracker ||
            sourceVersion != sourceTrackerVersion ||
            sceneRevision != cachedSceneRevision ||
            settingsRevision != cachedSettingsRevision ||
            selectEnabled != cachedSelectEnabled ||
            locateEnabled != cachedLocateEnabled;
        frame = std::move(nextFrame);
        if (pickingChanged) pickingTopologyRevision = topologyRevision;
        topologyStale = topologyRevision != pickingTopologyRevision;
        if (!changed) return;
        picking = std::move(nextPicking);
        sourceTracker = source;
        sourceTrackerVersion = sourceVersion;
        cachedSceneRevision = sceneRevision;
        cachedSettingsRevision = settingsRevision;
        cachedSelectEnabled = selectEnabled;
        cachedLocateEnabled = locateEnabled;
        SetSelection(source ? source->GetSelectionMap() : HdSelectionSharedPtr());
        for (CacheEntry &entry : cache) entry.valid = false;
        _IncrementVersion();
    }
    void UpdateSelection(HdRenderIndex*) override {}
    bool GetSelectionOffsetBuffer(HdRenderIndex const*, bool select, bool locate,
                                  VtIntArray* output) const override {
        TaskTimer timer(&context->selectionOffsetNanoseconds,
                        &context->selectionOffsetCalls);
        std::lock_guard lock(cacheMutex);
        const size_t cacheIndex = (select ? 1u : 0u) | (locate ? 2u : 0u);
        CacheEntry &cached = cache[cacheIndex];
        if (cached.valid) {
            context->selectionOffsetCacheHits.fetch_add(
                1, std::memory_order_relaxed);
            *output = cached.data;
            return cached.any;
        }
        context->selectionOffsetCacheMisses.fetch_add(
            1, std::memory_order_relaxed);
        // Hdx invokes this from the render-index task thread. Cache misses may
        // traverse live selection and instancer data here; no background
        // snapshot worker calls this tracker.
        prism::hydra::SceneBridge * const bridge = context->bridge.load();
        if (!bridge) {
            output->clear();
            return false;
        }
        const std::vector<SdfPath> paths = frame && frame->picking
            ? frame->picking->primPaths : std::vector<SdfPath>{};
        context->selectionPathsVisited.fetch_add(
            static_cast<uint64_t>(paths.size()) *
                static_cast<uint64_t>(select) +
            static_cast<uint64_t>(paths.size()) *
                static_cast<uint64_t>(locate),
            std::memory_order_relaxed);
        std::vector<int> data{2,0,0};
        bool any = false;
        const auto legacy = GetSelectionMap();
        bool usdviewActive = false;
        std::map<SdfPath, std::set<int>> usdviewSelection;
        {
            const auto& settings = context->selectionSettings;
            std::lock_guard<std::mutex> lock(settings->usdviewMutex);
            usdviewActive = settings->usdviewSelectionActive;
            usdviewSelection = settings->usdviewSelection;
        }
        const bool usdviewHasWholeSelection = std::any_of(
            usdviewSelection.begin(), usdviewSelection.end(),
            [](const auto& entry) { return entry.second.count(-1) != 0; });
        for (int mode = 0; mode < 2; ++mode) {
            if (!(mode == 0 ? select : locate) || paths.empty()) continue;
            const size_t table = data.size();
            data[mode+1] = int(table);
            data.push_back(0); data.push_back(int(paths.size()));
            data.resize(data.size()+paths.size(),0);
            for (size_t id = 0; id < paths.size(); ++id) {
                static const std::vector<
                    prism::hydra::PickingTable::InstanceLevel> emptyTopology;
                auto const &instanceTopology = frame && frame->picking &&
                    id < frame->picking->instanceTopologies.size()
                    ? frame->picking->instanceTopologies[id] : emptyTopology;
                bool full = false;
                bool constrainedByIndexedSelection = false;
                bool constrainedByWholeSelection = false;
                std::set<int> instances, elements;
                if (legacy && !(mode == 0 && usdviewActive)) {
                    if (auto state = legacy->GetPrimSelectionState(HdSelection::HighlightMode(mode), paths[id])) {
                        full = state->fullySelected;
                        for (auto const& a : state->instanceIndices) instances.insert(a.begin(),a.end());
                        for (auto const& a : state->elementIndices) elements.insert(a.begin(),a.end());
                    }
                }
                if (mode == 0) {
                    if (usdviewActive) {
                        AppendUsdviewSelection(
                            instanceTopology, paths[id], usdviewSelection,
                            &instances, &full,
                            &constrainedByIndexedSelection,
                            &constrainedByWholeSelection);
                    }
                    if (!usdviewActive || constrainedByWholeSelection ||
                        (!constrainedByIndexedSelection &&
                         usdviewHasWholeSelection)) {
                    // Mesh-conversion filters create renderable descendants
                    // below the authored selected prim.  Use the nearest
                    // ancestor carrying selection data, then stop: continuing
                    // to a fully selected point-instancer ancestor would mark
                    // every prototype and instance selected.
                    for (auto selectionPath = paths[id];
                         !selectionPath.IsEmpty();
                         selectionPath = selectionPath.GetParentPath()) {
                        auto selections = HdSelectionsSchema::GetFromParent(
                            scene->GetPrim(selectionPath).dataSource);
                        if (selections.GetNumElements() == 0) continue;
                        for (size_t j = 0; j < selections.GetNumElements(); ++j) {
                            auto selection = selections.GetElement(j);
                            auto nested = selection.GetNestedInstanceIndices();
                            if (nested.GetNumElements()) {
                                if (!topologyStale)
                                    AppendInstanceSelection(
                                        instanceTopology, selection, &instances);
                            } else if (auto selected = selection.GetFullySelected()) {
                                full = full || selected->GetTypedValue(0);
                            }
                        }
                        break;
                    }
                    }
                }
                const size_t slot = table+2+id;
                if (full) { data[slot] = 1; any = true; continue; }
                // Hdx selection encoding: low bit = selected, high bits = next table.
                auto append = [&](const std::set<int>& indices, int type) -> int {
                    if (indices.empty() || *indices.begin() < 0) return 0;
                    const int first = *indices.begin(), last = *indices.rbegin()+1;
                    if (last-first > 10000000) return 0;
                    const int offset = int(data.size());
                    data.insert(data.end(),{type,first,last});
                    data.resize(data.size()+size_t(last-first),0);
                    for (int i : indices) data[offset+3+i-first] = 1;
                    return offset;
                };
                const int elementTable = append(elements,0);
                // HdxColorizeSelectionTask's CPU decoder uses 3 for INSTANCE
                // in OpenUSD 26.05 and 26.08 (the GPU shader's newer enum uses 4).
                const int instanceTable = append(instances,3);
                if (instanceTable) {
                    if (elementTable) for (int i : instances)
                        data[instanceTable+3+i-*instances.begin()] = elementTable << 1;
                    data[slot] = instanceTable << 1;
                } else if (elementTable) data[slot] = elementTable << 1;
                any = any || data[slot] != 0;
            }
        }
        data.resize(std::max(size_t(8),data.size()),0);
        cached.data = VtIntArray(data.begin(),data.end());
        cached.any = any;
        cached.valid = true;
        *output = cached.data;
        return cached.any;
    }
private:
    struct CacheEntry {
        bool valid = false;
        bool any = false;
        VtIntArray data;
    };
    HdSceneIndexBaseRefPtr scene;
    std::shared_ptr<prism::hydra::TaskContext> context;
    mutable std::mutex cacheMutex;
    mutable std::array<CacheEntry, 4> cache;
    std::shared_ptr<const prism::hydra::PickingTable> picking;
    HdxSelectionTrackerSharedPtr sourceTracker;
    uint64_t sourceTrackerVersion = 0;
    uint64_t cachedSceneRevision = 0;
    uint64_t cachedSettingsRevision = 0;
    bool cachedSelectEnabled = false;
    bool cachedLocateEnabled = false;
    uint64_t pickingTopologyRevision = 0;
    bool topologyStale = false;
};

class NativeSelectionTask final : public HdxColorizeSelectionTask {
public:
    NativeSelectionTask(HdSceneDelegate* delegate, SdfPath const& id,
                        HdSceneIndexBaseRefPtr const& scene,
                        std::shared_ptr<prism::hydra::TaskContext> const& context)
        : HdxColorizeSelectionTask(delegate,id),
          tracker(std::make_shared<NativeSelectionTracker>(scene,context)),
          taskContext(context), sceneDelegate(delegate) {}
    ~NativeSelectionTask() override { Unpin(); }
    void Execute(HdTaskContext* context) override {
        HdxColorizeSelectionTask::Execute(context);
        Unpin();
    }
    bool IsConverged() const override {
        return (!primId || primId->IsConverged()) &&
               (!instanceId || instanceId->IsConverged()) &&
               (!elementId || elementId->IsConverged());
    }
    void Prepare(HdTaskContext* context, HdRenderIndex* index) override {
        Unpin();
        std::shared_ptr<const prism::hydra::PublishedFrame> selectedFrame;
        // A preview that lies on the card is not read, unless something is highlighted in it.
        const auto cardFrame=CardFrame();
        if(cardFrame) selectedFrame=cardFrame;
        else selectedFrame=PinFrame();
        // HdRenderDelegate::Update runs from inside SyncAll, where emitting a
        // scene-index dirty notice is forbidden.  Refresh these lightweight
        // presentation parameters directly before Prepare instead.  The
        // filter's sampled task data source reads the same shared settings.
        const uint64_t revision = taskContext->selectionSettings->revision.load();
        if (revision != selectionRevision) {
            HdDirtyBits dirty = HdChangeTracker::DirtyParams;
            _GetTaskParams(sceneDelegate, &params);
            HdxColorizeSelectionTask::_Sync(sceneDelegate, context, &dirty);
            selectionRevision = revision;
        }
        auto it = context->find(HdxTokens->selectionState);
        const bool hadOriginal = it != context->end();
        VtValue original = hadOriginal ? it->second : VtValue();
        HdxSelectionTrackerSharedPtr sourceTracker;
        if (original.IsHolding<HdxSelectionTrackerSharedPtr>())
            sourceTracker = original.UncheckedGet<HdxSelectionTrackerSharedPtr>();
        tracker->SetInputs(std::move(selectedFrame), sourceTracker,
                           params.enableSelectionHighlight,
                           params.enableLocateHighlight);
        if (VtIntArray offsets; cardFrame && tracker->GetSelectionOffsetBuffer(
                index, params.enableSelectionHighlight, params.enableLocateHighlight, &offsets))
            tracker->SetInputs(PinFrame(), sourceTracker, params.enableSelectionHighlight,
                               params.enableLocateHighlight);
        (*context)[HdxTokens->selectionState] = VtValue(HdxSelectionTrackerSharedPtr(tracker));
        HdxColorizeSelectionTask::Prepare(context,index);
        primId = dynamic_cast<HdRenderBuffer*>(index->GetBprim(
            HdPrimTypeTokens->renderBuffer, params.primIdBufferPath));
        instanceId = dynamic_cast<HdRenderBuffer*>(index->GetBprim(
            HdPrimTypeTokens->renderBuffer, params.instanceIdBufferPath));
        elementId = dynamic_cast<HdRenderBuffer*>(index->GetBprim(
            HdPrimTypeTokens->renderBuffer, params.elementIdBufferPath));
        if (hadOriginal) (*context)[HdxTokens->selectionState] = original;
        else context->erase(HdxTokens->selectionState);
    }
protected:
    void _Sync(HdSceneDelegate* delegate, HdTaskContext* context,
               HdDirtyBits* dirty) override {
        const bool paramsDirty = (*dirty & HdChangeTracker::DirtyParams) != 0;
        if (paramsDirty)
            _GetTaskParams(delegate, &params);
        HdxColorizeSelectionTask::_Sync(delegate, context, dirty);
        if (paramsDirty)
            selectionRevision = taskContext->selectionSettings->revision.load();
    }
private:
    using Frame = std::shared_ptr<const prism::hydra::PublishedFrame>;
    // Pin one coherent published frame through all Hdx Execute calls.
    // Nested Map calls made by Hdx upload/selection see these same pixels,
    // while render workers can continue publishing later generations.
    Frame PinFrame() {
        if(auto* bridge=taskContext->bridge.load()) {
            for(int attempt=0;attempt<2;++attempt) {
                pinned=bridge->GetRenderBuffers();
                bool consistent=!pinned.empty();
                Frame frame;
                for(auto* buffer:pinned) buffer->Pin();
                for(auto* buffer:pinned) {
                    const auto captured=buffer->Capture();
                    if(!frame) frame=captured.frame;
                    if(!captured.frame || captured.frame!=frame) consistent=false;
                }
                if(consistent) return frame;
                Unpin();
            }
        }
        return {};
    }
    // The frame that every buffer shows as one picture on the card; null when one does not.
    Frame CardFrame() const {
        auto* bridge=taskContext->bridge.load();
        if(!bridge) return {};
        Frame frame;
        for(auto* buffer:bridge->GetRenderBuffers()) {
            const auto view=buffer->CaptureCard();
            if(!view.picture || (frame && frame!=view.frame)) return {};
            frame=view.frame;
        }
        return frame;
    }
    void Unpin() {
        for(auto* buffer:pinned) buffer->Unmap();
        pinned.clear();
    }
    std::vector<PrismRenderBuffer*> pinned;
    std::shared_ptr<NativeSelectionTracker> tracker;
    std::shared_ptr<prism::hydra::TaskContext> taskContext;
    HdSceneDelegate* sceneDelegate;
    uint64_t selectionRevision = std::numeric_limits<uint64_t>::max();
    HdxColorizeSelectionTaskParams params;
    HdRenderBuffer *primId = nullptr;
    HdRenderBuffer *instanceId = nullptr;
    HdRenderBuffer *elementId = nullptr;
};

}

HdTaskSharedPtr MakeNativeSelectionTask(HdSceneDelegate* delegate, SdfPath const& id,
    HdSceneIndexBaseRefPtr const& scene, std::shared_ptr<prism::hydra::TaskContext> const& context) {
    return std::make_shared<NativeSelectionTask>(delegate,id,scene,context);
}
PXR_NAMESPACE_CLOSE_SCOPE
