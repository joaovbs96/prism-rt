// The selection highlight: a selection tracker that encodes the delegate's
// picking ids, and the task that draws the highlight of the encoded ids.
#include "native_tasks_impl.h"
#include "scene_bridge.h"
#include "render_buffer.h"
#include "screen_pass.h"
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
#include <pxr/imaging/hdx/hgiConversions.h>
#include <pxr/imaging/cameraUtil/conformWindow.h>
#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/blitCmds.h>
#include <pxr/imaging/hgi/blitCmdsOps.h>
#include <pxr/imaging/hgi/shaderFunctionDesc.h>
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

// What a table of the encoded selection lists below a prim.
constexpr int kElementTable = 0, kInstanceTable = 3;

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

// As HdxSelectionTracker encodes the selection, by the delegate's picking ids instead of rprim ids.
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
                const int elementTable = append(elements,kElementTable);
                const int instanceTable = append(instances,kInstanceTable);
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

// Whether the encoded selection has the pixel of these ids in `mode`.
bool IsHighlighted(int const *offsets, int mode, int prim, int instance, int element)
{
    // A table has its first and its end id, and a value for each id: bit 0 when all of it is
    // selected, above it the offset of the table for its instances or elements.
    auto value = [&](int table, int id) {
        const int first = offsets[table], end = offsets[table + 1];
        return id >= first && id < end ? offsets[table + 2 + id - first] : 0;
    };
    auto continues = [&](int found, int type) { return !(found & 1) && found >> 1 && offsets[found >> 1] == type; };
    if (mode >= offsets[0] || offsets[mode + 1] == 0) return false;
    int found = value(offsets[mode + 1], prim);
    if (continues(found, kInstanceTable)) found = value((found >> 1) + 1, instance);
    if (continues(found, kElementTable)) found = value((found >> 1) + 1, element);
    return found & 1;
}

// The constants of the highlight's shader.
struct HighlightConstants {
    GfVec2f texelSize;
    int enableOutline, radius;
};

// Draws the highlight over the picture: its colours, or an outline around them that fades with the
// distance. The alpha of a colour is what stays of the picture.
std::unique_ptr<prism::hydra::ScreenPass> MakeHighlightPass(Hgi* hgi)
{
    HgiShaderFunctionDesc fragment;
    HgiShaderFunctionAddTexture(&fragment, "highlight", 0);
    HgiShaderFunctionAddConstantParam(&fragment, "texelSize", "vec2");
    HgiShaderFunctionAddConstantParam(&fragment, "enableOutline", "int");
    HgiShaderFunctionAddConstantParam(&fragment, "radius", "int");
    fragment.shaderCode = R"(
        bool isHighlighted(vec4 c) { return max(c.r, max(c.g, c.b)) > 0.0001; }
        void main() {
            vec4 color = vec4(HgiGet_highlight(uvOut));
            bool inside = isHighlighted(color);
            hd_FragColor = vec4(0.0, 0.0, 0.0, 1.0);
            if (enableOutline == 0) {
                if (inside) hd_FragColor = color;
            } else if (!inside) {
                float limit = float(radius * radius);
                float nearest = limit;
                for (int y = -radius; y <= radius; ++y)
                    for (int x = -radius; x <= radius; ++x) {
                        float d = float(x * x + y * y);
                        if (d >= nearest) continue;
                        vec4 c = vec4(HgiGet_highlight(uvOut + vec2(x, y) * texelSize));
                        if (isHighlighted(c)) { nearest = d; color = c; }
                    }
                if (nearest < limit) {
                    float fade = (limit - nearest) / limit;
                    hd_FragColor = vec4(color.rgb * (fade * fade), 1.0);
                }
            }
        })";
    HgiAttachmentDesc blending;
    blending.blendEnabled = true;
    blending.srcColorBlendFactor = HgiBlendFactorOne;
    blending.dstColorBlendFactor = HgiBlendFactorSrcAlpha;
    blending.srcAlphaBlendFactor = HgiBlendFactorZero;
    blending.dstAlphaBlendFactor = HgiBlendFactorOne;
    return std::make_unique<prism::hydra::ScreenPass>(hgi, "Prism selection", std::move(fragment),
                                                      uint32_t(sizeof(HighlightConstants)), blending);
}

class NativeSelectionTask final : public HdxTask {
public:
    NativeSelectionTask(HdSceneDelegate* delegate, SdfPath const& id,
                        HdSceneIndexBaseRefPtr const& scene,
                        std::shared_ptr<prism::hydra::TaskContext> const& context)
        : HdxTask(id),
          tracker(std::make_shared<NativeSelectionTracker>(scene,context)),
          taskContext(context), sceneDelegate(delegate) {}
    ~NativeSelectionTask() override {
        Unpin();
        if (texture) _GetHgi()->DestroyTexture(&texture);
    }
    void Execute(HdTaskContext* context) override {
        Highlight(context);
        Unpin();
    }
    bool IsConverged() const override {
        return (!primId || primId->IsConverged()) &&
               (!instanceId || instanceId->IsConverged()) &&
               (!elementId || elementId->IsConverged());
    }
    void Prepare(HdTaskContext* context, HdRenderIndex* index) override {
        Unpin();
        Frame selectedFrame;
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
            _GetTaskParams(sceneDelegate, &params);
            selectionRevision = revision;
        }
        HdxSelectionTrackerSharedPtr sourceTracker;
        if (auto it = context->find(HdxTokens->selectionState);
            it != context->end() && it->second.IsHolding<HdxSelectionTrackerSharedPtr>())
            sourceTracker = it->second.UncheckedGet<HdxSelectionTrackerSharedPtr>();
        auto encode = [&](Frame frame) {
            tracker->SetInputs(std::move(frame), sourceTracker, params.enableSelectionHighlight,
                               params.enableLocateHighlight);
            highlighted = tracker->GetSelectionOffsetBuffer(index, params.enableSelectionHighlight,
                                                            params.enableLocateHighlight, &offsets);
        };
        encode(std::move(selectedFrame));
        if (cardFrame && highlighted) {
            taskContext->cardPresentation->HostRead();
            encode(PinFrame());
        }
        auto find = [&](SdfPath const& path) {
            return dynamic_cast<PrismRenderBuffer*>(index->GetBprim(HdPrimTypeTokens->renderBuffer, path));
        };
        primId = find(params.primIdBufferPath);
        instanceId = find(params.instanceIdBufferPath);
        elementId = find(params.elementIdBufferPath);
    }
protected:
    void _Sync(HdSceneDelegate* delegate, HdTaskContext*, HdDirtyBits* dirty) override {
        if (*dirty & HdChangeTracker::DirtyParams) {
            _GetTaskParams(delegate, &params);
            selectionRevision = taskContext->selectionSettings->revision.load();
        }
        *dirty = HdChangeTracker::Clean;
    }
private:
    using Frame = std::shared_ptr<const prism::hydra::PublishedFrame>;
    // Pin one coherent published frame through all Execute calls.
    // Nested Map calls see these same pixels, while render workers can
    // continue publishing later generations.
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
    // The frame of a buffer that shows a picture on the card; null when none does.
    Frame CardFrame() const {
        if(auto* bridge=taskContext->bridge.load())
            for(auto* buffer:bridge->GetRenderBuffers())
                if(auto view=buffer->CaptureCard(); view.picture) return view.frame;
        return {};
    }
    void Unpin() {
        for(auto* buffer:pinned) buffer->Unmap();
        pinned.clear();
    }
    // Draws the colours of the highlighted pixels over the picture.
    void Highlight(HdTaskContext* context) {
        HgiTextureHandle picture;
        if (!highlighted || !primId || !_HasTaskContextData(context, HdAovTokens->color) ||
            !_GetTaskContextData(context, HdAovTokens->color, &picture) || !picture) return;
        if (!pass) pass = MakeHighlightPass(_GetHgi());
        const GfVec3i size(int(primId->GetWidth()), int(primId->GetHeight()), 1);
        if (!pass->IsValid() || !ColourPixels(size_t(size[0]) * size_t(size[1]))) return;
        if (texture && texture->GetDescriptor().dimensions != size) _GetHgi()->DestroyTexture(&texture);
        if (texture) {
            HgiTextureCpuToGpuOp upload;
            upload.cpuSourceBuffer = pixels.data();
            upload.bufferByteSize = pixels.size() * sizeof(Pixel);
            upload.gpuDestinationTexture = texture;
            HgiBlitCmdsUniquePtr commands = _GetHgi()->CreateBlitCmds();
            commands->CopyTextureCpuToGpu(upload);
            _GetHgi()->SubmitCmds(commands.get());
        } else {
            HgiTextureDesc description;
            description.debugName = "Prism selection";
            description.usage = HgiTextureUsageBitsShaderRead;
            description.format = HgiFormatUNorm8Vec4;
            description.dimensions = size;
            description.initialData = pixels.data();
            description.pixelsByteSize = pixels.size() * sizeof(Pixel);
            texture = _GetHgi()->CreateTexture(description);
        }
        const HighlightConstants constants{GfVec2f(1.0f / float(size[0]), 1.0f / float(size[1])),
                                           params.enableOutline, int(params.outlineRadius)};
        pass->Draw(texture, picture, &constants, true);
    }
    // Fills `pixels` from the id buffers; false when they cannot be read.
    bool ColourPixels(size_t count) {
        // Capture has the renderer's own prim ids, which the tracker encodes; Map gives the render index's.
        using View = PrismRenderBuffer::ReadView;
        auto capture = [](PrismRenderBuffer const* buffer) { return buffer ? buffer->Capture() : View{}; };
        const View prims = capture(primId), instances = capture(instanceId), elements = capture(elementId);
        auto holds = [count](View const& view) {
            return view.pixels && view.format == HdFormatInt32 && view.pixels->size() == count * sizeof(int);
        };
        if (count == 0 || !holds(prims) || (instanceId && !holds(instances)) ||
            (elementId && !holds(elements))) return false;
        auto ids = [](View const& view) {
            return view.pixels ? reinterpret_cast<int const*>(view.pixels->data()) : nullptr;
        };
        int const *const prim = ids(prims), *const instance = ids(instances), *const element = ids(elements);
        // The colour of each combination of the two modes, selected and located.
        std::array<Pixel, 4> colours;
        for (size_t modes = 0; modes < colours.size(); ++modes) {
            GfVec4f colour(0, 0, 0, 1);
            for (size_t mode = 0; mode < 2; ++mode) {
                if (!(modes & (size_t(1) << mode))) continue;
                GfVec4f const& over = mode == 0 ? params.selectionColor : params.locateColor;
                for (int i = 0; i < 3; ++i) colour[i] = over[3] * over[i] + (1 - over[3]) * colour[i];
                colour[3] *= 1 - over[3];
            }
            for (int i = 0; i < 4; ++i)
                colours[modes][size_t(i)] = uint8_t(std::clamp(colour[i], 0.0f, 1.0f) * 255.0f);
        }
        pixels.resize(count);
        int const* const encoded = offsets.cdata();
        for (size_t i = 0; i < count; ++i) {
            auto isIn = [&](int mode) {
                return size_t(IsHighlighted(encoded, mode, prim[i], instance ? instance[i] : -1,
                                            element ? element[i] : -1));
            };
            pixels[i] = colours[isIn(0) | isIn(1) << 1];
        }
        return true;
    }
    std::vector<PrismRenderBuffer*> pinned;
    std::shared_ptr<NativeSelectionTracker> tracker;
    std::shared_ptr<prism::hydra::TaskContext> taskContext;
    HdSceneDelegate* sceneDelegate;
    uint64_t selectionRevision = std::numeric_limits<uint64_t>::max();
    HdxColorizeSelectionTaskParams params;
    PrismRenderBuffer *primId = nullptr, *instanceId = nullptr, *elementId = nullptr;
    // What the tracker encoded for this draw, and whether it highlights anything.
    VtIntArray offsets;
    bool highlighted = false;
    using Pixel = std::array<uint8_t, 4>;
    std::vector<Pixel> pixels;
    HgiTextureHandle texture; // of `pixels`
    std::unique_ptr<prism::hydra::ScreenPass> pass;
};

}

HdTaskSharedPtr MakeNativeSelectionTask(HdSceneDelegate* delegate, SdfPath const& id,
    HdSceneIndexBaseRefPtr const& scene, std::shared_ptr<prism::hydra::TaskContext> const& context) {
    return std::make_shared<NativeSelectionTask>(delegate,id,scene,context);
}
PXR_NAMESPACE_CLOSE_SCOPE
