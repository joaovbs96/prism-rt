// The pick task: picks from the delegate's id, depth and normal buffers, or
// by rays through the frame's pick scene.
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

PrismRenderBuffer::ReadView CaptureBuffer(HdRenderBuffer* buffer) {
    auto* native=dynamic_cast<PrismRenderBuffer*>(buffer);
    return native ? native->Capture() : PrismRenderBuffer::ReadView{};
}
template<class T> std::vector<T> ReadBuffer(PrismRenderBuffer::ReadView const& view, HdFormat format) {
    if(view.format!=format || !view.pixels) return {};
    const size_t count=size_t(view.width)*view.height*HdGetComponentCount(format);
    if(view.pixels->size()<count*sizeof(T)) return {};
    const T* data=reinterpret_cast<const T*>(view.pixels->data());
    return std::vector<T>(data,data+count);
}

class NativePickTask final : public HdxTask {
public:
    NativePickTask(HdSceneDelegate* delegate,SdfPath const& id,
                   std::shared_ptr<prism::hydra::TaskContext> context)
        : HdxTask(id), context(std::move(context)) {}
    bool IsConverged() const override { return true; }
    void Prepare(HdTaskContext*,HdRenderIndex* index) override {
        auto get = [&](SdfPath const& p) { return dynamic_cast<HdRenderBuffer*>(index->GetBprim(HdPrimTypeTokens->renderBuffer,p)); };
        prim = get(params.primIdBufferPath); instance = get(params.instanceIdBufferPath);
        element = get(params.elementIdBufferPath); normal = get(params.normalBufferPath); depth = get(params.depthBufferPath);
        camera = dynamic_cast<HdCamera*>(index->GetSprim(HdPrimTypeTokens->camera,params.cameraId));
    }
    void Execute(HdTaskContext*) override {
        TaskTimer timer(&context->pickNanoseconds, &context->pickCalls);
        prism::hydra::SceneBridge * const bridge = context->bridge.load();
        if (!bridge || !pick.outHits || !prim || !depth || !camera) return;
        if ((pick.pickTarget != HdxPickTokens->pickPrimsAndInstances && pick.pickTarget != HdxPickTokens->pickFaces) ||
            pick.resolveMode == HdxPickTokens->resolveDeep) {
            TF_WARN("PrismRT supports visible prim, instance and face picking only"); return;
        }
        const auto primView=CaptureBuffer(prim), instanceView=CaptureBuffer(instance),
            elementView=CaptureBuffer(element), depthView=CaptureBuffer(depth), normalView=CaptureBuffer(normal);
        const auto frame=primView.frame;
        if(!frame || !frame->picking || depthView.frame!=frame ||
           (instance && instanceView.frame!=frame) || (element && elementView.frame!=frame) ||
           (normal && normalView.frame!=frame)) return;
        const auto& rayScene=frame->pickScene;
        const auto ids=rayScene?std::vector<int>{}:ReadBuffer<int>(primView,HdFormatInt32),
                   instances=rayScene?std::vector<int>{}:ReadBuffer<int>(instanceView,HdFormatInt32),
                   elements=rayScene?std::vector<int>{}:ReadBuffer<int>(elementView,HdFormatInt32);
        const auto depths=rayScene?std::vector<float>{}:ReadBuffer<float>(depthView,HdFormatFloat32),
                   normals=rayScene?std::vector<float>{}:ReadBuffer<float>(normalView,HdFormatFloat32Vec3);
        if (!rayScene && (ids.empty() || depths.size()!=ids.size())) return;
        const int w=int(rayScene?frame->width:primView.width),
                  h=int(rayScene?frame->height:primView.height);
        if(w<=0 || h<=0) return;
        const GfMatrix4d projection=frame->camera.projection;
        const GfMatrix4d view=frame->camera.worldToView;
        const GfMatrix4d toClip=view*projection;
        const GfMatrix4d toWorld=toClip.GetInverse();
        const GfMatrix4d toPick=pick.viewMatrix*pick.projectionMatrix;
        // The sides of the pick frustum give way by the rounding of the
        // published camera's float lens: a click on a pixel's edge puts pixel
        // centres exactly on them.
        const auto side=[&](int axis) {
            return 1+8*std::numeric_limits<float>::epsilon()*
                std::abs(pick.projectionMatrix[axis][axis]/projection[axis][axis]);
        };
        const double sideX=side(0),sideY=side(1);
        const auto bounds=rayScene
            ? prism::hydra::GetPickRasterBounds(toClip,toPick.GetInverse(),w,h)
            : prism::hydra::PickRasterBounds{0,w,0,h};
        std::set<std::tuple<int,int,int>> seen;
        double best=std::numeric_limits<double>::infinity();
        HdxPickHit nearest{};
        for(int y=bounds.yBegin;y<bounds.yEnd;++y) for(int x=bounds.xBegin;x<bounds.xEnd;++x) {
            const size_t i=size_t(y)*w+x;
            prism::hydra::PublishedPickHit rayHit;
            if(rayScene && !rayScene->PickPixel(x,h-1-y,&rayHit)) continue;
            const int primId=rayScene?rayHit.primId:ids[i];
            const float hitDepth=rayScene?rayHit.normalizedDepth:depths[i];
            if(primId<0 || !std::isfinite(hitDepth) || hitDepth<0 || hitDepth>=1) continue;
            // The point on the pixel's centre line: a ray's float hit point
            // strays from it.
            const GfVec3d center=toWorld.Transform(GfVec3d(2*(x+.5)/w-1,2*(y+.5)/h-1,
                rayScene?toClip.Transform(rayHit.worldPoint)[2]:2*hitDepth-1));
            const GfVec3d world=rayScene?rayHit.worldPoint:center;
            const GfVec3d ndc=toPick.Transform(center);
            if(std::abs(ndc[0])>sideX || std::abs(ndc[1])>sideY || std::abs(ndc[2])>1) continue;
            HdxPickHit hit{};
            if(size_t(primId)>=frame->picking->primPaths.size()) continue;
            hit.objectId=frame->picking->primPaths[primId];
            if(hit.objectId.IsEmpty()) continue;
            if(size_t(primId)<frame->picking->instancerPaths.size())
                hit.instancerId=frame->picking->instancerPaths[primId];
            const auto matches = [&](SdfPath const& root) {
                return hit.objectId.HasPrefix(root) ||
                    (!hit.instancerId.IsEmpty() && hit.instancerId.HasPrefix(root));
            };
            const auto& roots = pick.collection.GetRootPaths();
            const auto& excluded = pick.collection.GetExcludePaths();
            if ((!roots.empty() && !std::any_of(roots.begin(),roots.end(),matches)) ||
                std::any_of(excluded.begin(),excluded.end(),matches)) continue;
            bool clipped = false;
            for (const auto& plane : pick.clipPlanes) {
                if (plane[0]*world[0]+plane[1]*world[1]+plane[2]*world[2]+plane[3] < 0) {
                    clipped = true; break;
                }
            }
            if (clipped) continue;
            hit.instanceIndex=rayScene?rayHit.instanceId:(instances.size()==ids.size()?instances[i]:-1);
            hit.elementIndex=rayScene?rayHit.elementId:(elements.size()==ids.size()?elements[i]:-1);
            hit.edgeIndex=hit.pointIndex=-1;
            hit.worldSpaceHitPoint=world;
            hit.normalizedDepth=hitDepth;
            if(rayScene) hit.worldSpaceHitNormal=rayHit.worldNormal;
            else if(normals.size()==ids.size()*3)
                hit.worldSpaceHitNormal=GfVec3f(view.GetInverse().TransformDir(GfVec3d(normals[i*3],normals[i*3+1],normals[i*3+2])));
            const double metric=pick.resolveMode==HdxPickTokens->resolveNearestToCenter
                ? ndc[0]*ndc[0]+ndc[1]*ndc[1] : double(hitDepth);
            if(metric<best) {best=metric;nearest=hit;}
            if(pick.resolveMode==HdxPickTokens->resolveAll) pick.outHits->push_back(hit);
            else if(pick.resolveMode==HdxPickTokens->resolveUnique &&
                seen.emplace(primId,hit.instanceIndex,pick.pickTarget==HdxPickTokens->pickFaces?hit.elementIndex:-1).second)
                pick.outHits->push_back(hit);
        }
        if((pick.resolveMode==HdxPickTokens->resolveNearestToCenter || pick.resolveMode==HdxPickTokens->resolveNearestToCamera) && nearest.IsValid())
            pick.outHits->push_back(nearest);
    }
protected:
    void _Sync(HdSceneDelegate* delegate,HdTaskContext* context,HdDirtyBits* dirty) override {
        _GetTaskContextData(context,HdxPickTokens->pickParams,&pick);
        if(*dirty & HdChangeTracker::DirtyParams) _GetTaskParams(delegate,&params);
        *dirty=HdChangeTracker::Clean;
    }
private:
    std::shared_ptr<prism::hydra::TaskContext> context;
    HdxPickFromRenderBufferTaskParams params;
    HdxPickTaskContextParams pick;
    HdRenderBuffer *prim=nullptr,*instance=nullptr,*element=nullptr,*normal=nullptr,*depth=nullptr;
    HdCamera* camera=nullptr;
};

}

HdTaskSharedPtr MakeNativePickTask(HdSceneDelegate* delegate, SdfPath const& id,
    std::shared_ptr<prism::hydra::TaskContext> const& context) {
    return std::make_shared<NativePickTask>(delegate,id,context);
}
PXR_NAMESPACE_CLOSE_SCOPE
