#include "native_tasks.h"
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

// One render-index task that runs either Prism's replacement or the host's
// stock task (prism:hydra:nativeTasks, docs/hydra_settings.md), made only when
// the setting is on as the task is created. Both are synced with every
// change, so either can take over at the next Prepare with current
// parameters; only the active one prepares and executes. An HdxTask, so that
// HdxTask::AreTasksConverged still asks the active task.
class SwitchedTask final : public HdxTask {
public:
    SwitchedTask(SdfPath const& id, HdTaskSharedPtr native, HdTaskSharedPtr host,
                 std::shared_ptr<prism::hydra::TaskContext> context)
        : HdxTask(id), native(std::move(native)), host(std::move(host)),
          context(std::move(context)), useNative(this->context->nativeTasks.load()) {}
    bool IsConverged() const override { return Active().IsConverged(); }
    void Prepare(HdTaskContext* ctx, HdRenderIndex* index) override {
        const bool native = context->nativeTasks.load();
        if (native != useNative && delegate) {
            // The task taking over reads its parameters again: the selection
            // outline settings apply to PrismRT's task only (transport_filter.cpp).
            HdDirtyBits dirty = HdChangeTracker::DirtyParams;
            (native ? this->native : host)->Sync(delegate, ctx, &dirty);
        }
        useNative = native;
        Active().Prepare(ctx, index);
    }
    void Execute(HdTaskContext* ctx) override {
        Active().Execute(ctx);
        (useNative ? context->nativeTaskRuns : context->hostTaskRuns)
            .fetch_add(1, std::memory_order_relaxed);
    }
    TfTokenVector const& GetRenderTags() const override { return Active().GetRenderTags(); }
    HdDirtyBits GetInitialDirtyBitsMask() const override {
        return native->GetInitialDirtyBitsMask() | host->GetInitialDirtyBitsMask();
    }
protected:
    void _Sync(HdSceneDelegate* sceneDelegate, HdTaskContext* ctx, HdDirtyBits* dirty) override {
        delegate = sceneDelegate;
        HdDirtyBits nativeDirty = *dirty, hostDirty = *dirty;
        native->Sync(delegate, ctx, &nativeDirty);
        host->Sync(delegate, ctx, &hostDirty);
        *dirty = HdChangeTracker::Clean;
    }
private:
    HdTask& Active() const { return useNative ? *native : *host; }
    HdTaskSharedPtr native, host;
    std::shared_ptr<prism::hydra::TaskContext> context;
    HdSceneDelegate* delegate = nullptr;
    bool useNative;
};

class Factory final : public HdLegacyTaskFactory {
public:
    Factory(HdLegacyTaskFactorySharedPtr original,HdSceneIndexBaseRefPtr scene,
            std::shared_ptr<prism::hydra::TaskContext> context)
        : original(std::move(original)),scene(std::move(scene)),context(std::move(context)) {}
    HdTaskSharedPtr Create(HdSceneDelegate* delegate,SdfPath const& id) override {
        auto task=original->Create(delegate,id);
        // With prism:hydra:nativeTasks off when the host creates its tasks
        // (the default), the stock tasks stay as they are; turning it on
        // later needs the renderer created again.
        if(!context->nativeTasks.load()) return task;
        HdTaskSharedPtr native;
        if(dynamic_cast<HdxAovInputTask*>(task.get())) native=MakePresentationInputTask(delegate,id,context);
        else if(dynamic_cast<HdxPickFromRenderBufferTask*>(task.get())) native=MakeNativePickTask(delegate,id,context);
        else if(dynamic_cast<HdxColorizeSelectionTask*>(task.get())) native=MakeNativeSelectionTask(delegate,id,scene,context);
        if(!native) return task;
        return std::make_shared<SwitchedTask>(id,std::move(native),std::move(task),context);
    }
private:
    HdLegacyTaskFactorySharedPtr original;
    HdSceneIndexBaseRefPtr scene;
    std::shared_ptr<prism::hydra::TaskContext> context;
};
}
HdLegacyTaskFactorySharedPtr PrismWrapTaskFactory(HdLegacyTaskFactorySharedPtr const& original,
    HdSceneIndexBaseRefPtr const& scene,
    std::shared_ptr<prism::hydra::TaskContext> const& context) {
    return std::make_shared<Factory>(original,scene,context);
}
PXR_NAMESPACE_CLOSE_SCOPE
