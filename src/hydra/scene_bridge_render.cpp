// SceneBridge::Render and the queries the delegate polls: prim and instancer paths, the
// bound render buffers, progress and the statistics (GetStats).
#include "scene_bridge_impl.h"
#include "card_presentation.h"
#include "stock_output.h"
#include "camera/camera_ray_diagnostics.h"
#include "camera/camera_rays.h"
#include "core/frame_timeline.h"
#include "core/resource_limits.h"
#include "material/materialx/resolved_resource.h"
#include "usd/gf_convert.h"

#include "pxr/imaging/hd/renderBuffer.h"
#include "pxr/imaging/hd/tokens.h"

#include <tbb/parallel_for.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <stdexcept>

PXR_NAMESPACE_USING_DIRECTIVE

namespace prism::hydra {
namespace bridge {

// Once per renderer (the calling thread's logger: the delegate binds its own).
void _WarnUnsupportedAov(TfToken const &name)
{
    prism::logging::Current().warnOnce("hydra", "aov:" + name.GetString(),
        "AOV '" + name.GetString() + "' is not supported");
}

size_t _EnvironmentImportanceBytes(Snapshot const *snapshot)
{
    if (!snapshot || !snapshot->environment) return 0;
    if (auto const* cached = dynamic_cast<CachedTransformedEnvironment const*>(snapshot->environment.get()))
        return cached->importanceBytes();
    auto const *map = dynamic_cast<EnvironmentMap const *>(
        snapshot->environment.get());
    if (!map) return 0;
    return map->importanceBytes();
}

class PublishedSnapshotPickScene final : public PublishedPickScene {
public:
    PublishedSnapshotPickScene(std::shared_ptr<const Snapshot> snapshot,
        CameraState const& camera, unsigned int width, unsigned int height,
        std::shared_ptr<prism::device::RenderDevice> renderDevice)
        : snapshot(std::move(snapshot)), camera(camera),
          parameters(_CameraParameters(camera)), width(width), height(height),
          device(this->snapshot->device), renderDevice(std::move(renderDevice))
    { rtcRetainDevice(device); }
    ~PublishedSnapshotPickScene() override {
        // Release all Embree scenes/geometries before the explicit device pin.
        snapshot.reset();
        rtcReleaseDevice(device);
    }
    bool PickPixel(unsigned int x, unsigned int y, PublishedPickHit* result) const override {
        if (!result || x>=width || y>=height) return false;
        const RTCRay ray=prism::MakeCameraRayWithLens(parameters,
            static_cast<float>(x)+.5f,static_cast<float>(y)+.5f,width,height,nullptr);
        RTCRayHit raw=renderDevice->Intersect(*snapshot->scene, prism::PathRay{ray,{}});
        if(raw.hit.geomID==RTC_INVALID_GEOMETRY_ID) return false;
        const unsigned int placementId=raw.hit.instID[0]!=RTC_INVALID_GEOMETRY_ID
            ? raw.hit.instID[0] : raw.hit.geomID;
        Geometry* geom=snapshot->scene->placedGeometry(int(placementId));
        if(!geom) return false;
        RTCGeometry interpolation=geom->geom;
        auto const* placement=snapshot->scene->placementTransform(int(placementId));
        Float3 localAnalyticNormal;
        Float3 const* analyticNormal=nullptr;
        const auto transform=[](Float3 const& v,std::array<float,9> const& m) {
            return Float3(v.x()*m[0]+v.y()*m[3]+v.z()*m[6],
                          v.x()*m[1]+v.y()*m[4]+v.z()*m[7],
                          v.x()*m[2]+v.y()*m[5]+v.z()*m[8]);
        };
        if(placement) {
            Float3 normal(raw.hit.Ng_x,raw.hit.Ng_y,raw.hit.Ng_z);
            if(geom->type==RTC_GEOMETRY_TYPE_SPHERE_POINT) {
                localAnalyticNormal=normal; analyticNormal=&localAnalyticNormal;
            }
            normal=transform(normal,placement->normal);
            raw.hit.Ng_x=normal.x(); raw.hit.Ng_y=normal.y(); raw.hit.Ng_z=normal.z();
        }
        RayHit hit(raw,&interpolation,geom->type,analyticNormal);
        hit.geomid=static_cast<int>(placementId);
        if(placement) {
            if(geom->type==RTC_GEOMETRY_TYPE_TRIANGLE)
                hit.n=transform(hit.n,placement->normal).normalize();
        }
        result->primId=_PrimIdForHit(snapshot.get(),hit);
        result->instanceId=-1; result->elementId=-1;
        if(auto instance=snapshot->geomToInstanceId.find(placementId);
           instance!=snapshot->geomToInstanceId.end()) result->instanceId=instance->second;
        if(auto faces=snapshot->geomToCoarseFaces.find(placementId);
           faces!=snapshot->geomToCoarseFaces.end() && hit.primid>=0 &&
           static_cast<size_t>(hit.primid)<faces->second.size())
            result->elementId=faces->second[hit.primid];
        result->worldPoint=GfVec3d(hit.p.x(),hit.p.y(),hit.p.z());
        result->worldNormal=GfVec3f(hit.n.x(),hit.n.y(),hit.n.z());
        GfVec4d clip(hit.p.x(),hit.p.y(),hit.p.z(),1.0);
        clip=clip*camera.worldToView*camera.projection;
        if(std::abs(clip[3])<=1e-12) return false;
        result->normalizedDepth=static_cast<float>(.5*clip[2]/clip[3]+.5);
        return result->primId>=0;
    }
private:
    std::shared_ptr<const Snapshot> snapshot;
    CameraState camera;
    prism::CameraRayParameters parameters;
    unsigned int width,height;
    RTCDevice device;
    std::shared_ptr<prism::device::RenderDevice> renderDevice;
};

// The value an AOV holds where a render made no image: what a render of an
// empty scene writes (transparent colour, primary-ray misses), so a host
// that saves a converged frame never gets an earlier render's pixels.
// Unsupported AOVs take the binding's clear value.
VtValue _NoImageValue(HdRenderPassAovBinding const &binding)
{
    switch (_AovKind(binding.aovName)) {
    case AovKind::Depth: return VtValue(1.0f);
    case AovKind::CameraDepth: return VtValue(std::numeric_limits<float>::infinity());
    case AovKind::PrimId: case AovKind::ElementId: case AovKind::InstanceId: return VtValue(-1);
    case AovKind::Unknown:
        if (!binding.clearValue.IsEmpty()) return binding.clearValue;
        [[fallthrough]];
    default: return VtValue(GfVec4f(0.0f));
    }
}

// Publishes the no-image value in every bound buffer (render thread).
void _PublishNoImage(HdRenderPassAovBindingVector const &bindings)
{
    for (HdRenderPassAovBinding const &binding : bindings)
        if (auto *buffer = dynamic_cast<PrismRenderBuffer *>(binding.renderBuffer))
            buffer->PublishCleared(_NoImageValue(binding));
}

} // namespace bridge

void SceneBridge::Render()
{
    // The exit of the process waits for a run, which it stops with the device's
    // preparation, and none begins after it (core/exit_guard.h).
    const prism::exit_guard::Work work;
    struct CancelAtExit {
        prism::Session &session;
        ~CancelAtExit() { if (prism::exit_guard::Exiting()) SessionAccess::cancelJobs(session); }
    } cancelAtExit{_impl->session};
    if (prism::exit_guard::Exiting()) return;
    // A converged render lowers the host thread back (NoteHostExecute).
    struct HostThreadRestore {
        SceneBridge &bridge;
        ~HostThreadRestore()
        {
            if (bridge._converged.load()) bridge._impl->hostBoost.Restore();
        }
    } hostThreadRestore{*this};
    // The delegate's diagnostics and progress on the render thread.
    prism::logging::Bind logBinding(&_impl->renderer->logger());
    prism::progress::Bind progressBinding(&_impl->progress);
    // Every way out of the run ends the host's wait for its preview. The
    // camera changes only while no run is active.
    struct RunEnd {
        Impl &impl;
        uint64_t cameraRevision = 0;
        ~RunEnd()
        {
            {
                std::lock_guard lock(impl.mutex);
                impl.endedCameraRevision = cameraRevision;
                // Ended without a picture: a later run of this camera starts
                // later, so its time is not that of a preview.
                if (impl.previewTimedCamera == cameraRevision) impl.previewTimedCamera = 0;
            }
            impl.previewWake.notify_all();
        }
    } runEnd{*_impl};
    std::shared_ptr<Snapshot> snapshot;
    CameraState camera;
    HdRenderPassAovBindingVector bindings;
    RenderSettings settings;
    OutputState output;
    bool preparing = false;
    uint64_t generation = 0;
    uint64_t cameraRevision = 0;
    unsigned int width, height;
    std::shared_ptr<prism::device::RenderDevice> renderDevice;
    double timeCodesPerSecond = 24.0;
    {
        std::lock_guard lock(_impl->mutex);
        settings = _impl->settings;
        runEnd.cameraRevision = _impl->cameraRevision;
    }
    // Device creation runs outside the bridge mutex, which Hydra's Execute
    // and render statistics take on the host thread.
    renderDevice = _impl->AcquireRenderDevice(settings.device);
    if (!renderDevice) return;
    {
        std::lock_guard lock(_impl->mutex);
        snapshot = _impl->snapshot; camera = _impl->camera;
        bindings = _impl->bindings; settings = _impl->settings;
        output = _impl->output;
        timeCodesPerSecond = _impl->timeCodesPerSecond;
        width = _impl->width; height = _impl->height;
        generation = _impl->activeGeneration;
        cameraRevision = _impl->cameraRevision;
        // A spare bank job never changes what is displayed.
        preparing = _impl->sceneDirty || _impl->captureActive ||
            (_impl->buildFuture.valid() && !_impl->buildIsSpare);
    }
    // Published edits replace the snapshot or advance its generation; camera
    // changes do neither. Outside the bridge mutex, as the device may wait
    // for a superseded preparation.
    if (snapshot && snapshot->scene)
        SessionAccess::noteScene(_impl->session, *snapshot->scene, generation);
    // A host can bind one destination more than once. Each physical output
    // must be accumulated and published once: a second Publish would swap in
    // recycled old pixels. Distinct destinations still share AOV staging.
    HdRenderPassAovBindingVector uniqueBindings;
    uniqueBindings.reserve(bindings.size());
    for (auto const &binding : bindings) {
        if (binding.renderBuffer && std::any_of(uniqueBindings.begin(), uniqueBindings.end(),
                [&](auto const &other) {
                    return binding.renderBuffer == other.renderBuffer && binding.aovName == other.aovName;
                })) continue;
        uniqueBindings.push_back(binding);
    }
    bindings = std::move(uniqueBindings);
    if (!snapshot || !snapshot->scene || width == 0 || height == 0) {
        // While a scene is being prepared the previous frame stays on show,
        // unconverged. Otherwise there is no image to make: the buffers
        // converge empty instead of presenting an earlier render as this one.
        if (!preparing) _PublishNoImage(bindings);
        for (HdRenderPassAovBinding const &binding : bindings)
            if (auto *buffer = dynamic_cast<PrismRenderBuffer *>(binding.renderBuffer))
                buffer->SetConverged(!preparing);
        {
            std::lock_guard lock(_impl->mutex);
            _impl->lastRunWithoutImage = true;
            _impl->renderSeconds = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - _impl->startTime).count();
        }
        _converged.store(!preparing); return;
    }

    // The render buffers as the progressive loop's outputs
    // (src/session/progressive_target.h).
    struct BufferTarget final : prism::session::ProgressiveTarget {
        using Frame = prism::session::Frame;
        Impl &impl;
        HdRenderPassAovBindingVector const &bindings;
        std::vector<PrismRenderBuffer *> buffers;
        std::shared_ptr<Snapshot> snapshot;
        CameraState camera;
        unsigned int width, height;
        uint64_t generation, cameraRevision;
        struct DisplayTarget {
            PrismRenderBuffer *buffer;
            PrismRenderBuffer::ReadView base;
            std::vector<std::shared_ptr<const PrismRenderBuffer::PresentationTile>> tiles;
        };
        std::vector<DisplayTarget> displays;
        uint64_t presentationRevision = 0;
        // The accumulation's frame (CurrentFrame).
        Frame currentFrame;
        // Test hook (PRISM_TEST_RENDER_FAILURE): fail once this many frames
        // were published; 0 or less: never.
        int failAfterFrames = 0;
        int framesPublished = 0;
        // The programs of the bound material AOVs, by output.
        std::vector<ShaderAovOutputs> shaderAovs;
        std::shared_ptr<prism::device::RenderDevice> cardDevice; // makes the previews that stay on the card
        std::string refusal; // why it did not keep the next one
        // Working space to output space (empty: none), for the traced AOVs.
        PrismRenderBuffer::OutputTransform transform;

        BufferTarget(Impl &impl, HdRenderPassAovBindingVector const &bindings, std::shared_ptr<Snapshot> snapshot,
                     CameraState const &camera, unsigned int width, unsigned int height, uint64_t generation,
                     uint64_t cameraRevision, PrismRenderBuffer::OutputTransform transform)
            : impl(impl), bindings(bindings), snapshot(std::move(snapshot)), camera(camera), width(width),
              height(height), generation(generation), cameraRevision(cameraRevision), transform(std::move(transform))
        {
            for (auto const &binding : bindings) {
                auto *buffer = dynamic_cast<PrismRenderBuffer *>(binding.renderBuffer);
                buffers.push_back(buffer);
                // The colour, denoised and light AOVs follow the output
                // space; data AOVs do not.
                if (buffer)
                    buffer->SetOutputTransform(_TracedAov(_AovKind(binding.aovName))
                        ? this->transform : PrismRenderBuffer::OutputTransform{});
            }
        }
        // Compiles what the bound material AOVs show; false when a stop came first.
        bool ResolveShaderAovs(RenderSettings const &settings)
        {
            ShaderAovCompiler::Inputs inputs{impl.renderer, {}, static_cast<uint64_t>(settings.resourceRevision)};
            {
                std::lock_guard lock(impl.mutex);
                inputs.resolverContext = impl.jobResolverContext;
            }
            std::vector<std::string> sources(bindings.size());
            for (size_t i = 0; i < bindings.size(); ++i)
                if (buffers[i]) sources[i] = _ShaderAovSource(bindings[i].aovName);
            auto resolved = impl.shaderAovs.Resolve(sources, *snapshot, inputs, [this] { return StopRequested(); });
            if (resolved) shaderAovs = std::move(*resolved);
            return resolved.has_value();
        }
        // Converts `rgb` in place to the output space.
        void ToOutput(float *rgb) const
        {
            if (!transform) return;
            auto const &m = *transform;
            const float r = rgb[0], g = rgb[1], b = rgb[2];
            rgb[0] = m[0] * r + m[1] * g + m[2] * b;
            rgb[1] = m[3] * r + m[4] * g + m[5] * b;
            rgb[2] = m[6] * r + m[7] * g + m[8] * b;
        }
        static PrismRenderBuffer::Frame Published(Frame const &frame)
        {
            return std::static_pointer_cast<const PublishedFrame>(frame);
        }

        bool StopRequested() const override { return impl.RenderStopRequested(); }
        bool PauseRequested() const override { return impl.renderThread->IsPauseRequested(); }
        // Gives back the memory of previews on the card, at once when none are made any more; false
        // to ask again. Short stops of a move keep it.
        bool TrimPreviews() const
        {
            if (!impl.cardPresentation || impl.cardPresentation->published.load() == 0) return true;
            return cardDevice->TrimPreviews(std::chrono::milliseconds(impl.cardPresentation->Usable() ? 1000 : 0));
        }
        void PassBoundary() override { (void)TrimPreviews(); }
        Frame CurrentFrame(bool resumed, std::shared_ptr<prism::device::RenderDevice> const &device) override
        {
            std::shared_ptr<const PublishedFrame> frame;
            if (resumed) {
                std::lock_guard lock(impl.mutex);
                frame = impl.lastPublishedFrame;
                // A run stopped before it published left an older frame.
                if (frame && (frame->generation != generation || frame->cameraRevision != cameraRevision))
                    frame.reset();
            }
            if (!frame) {
                auto initialFrame = std::make_shared<PublishedFrame>();
                initialFrame->generation = generation;
                initialFrame->cameraRevision = cameraRevision;
                initialFrame->picking = snapshot->picking;
                initialFrame->camera = camera;
                initialFrame->width = width;
                initialFrame->height = height;
                initialFrame->withoutScene = std::make_shared<PublishedFrame>(*initialFrame);
                initialFrame->pickScene = std::make_shared<PublishedSnapshotPickScene>(
                    snapshot, camera, width, height, device);
                frame = std::move(initialFrame);
            }
            currentFrame = frame;
            return frame;
        }
        void FramePublished(Frame const &frame) override
        {
            {
                std::lock_guard lock(impl.mutex);
                impl.lastPublishedFrame = Published(frame);
                impl.lastRunWithoutImage = false;
                // A run that publishes succeeds: an earlier run's failure
                // no longer describes what is shown.
                impl.ClearRenderFailureLocked();
                if (impl.previewTimedCamera != 0 && impl.previewTimedCamera == cameraRevision) {
                    impl.previewWait.Measured(std::chrono::steady_clock::now() - impl.previewTimedStart);
                    impl.previewTimedCamera = 0;
                }
            }
            impl.previewWake.notify_all();
            if (failAfterFrames > 0 && ++framesPublished >= failAfterFrames)
                throw std::runtime_error("PRISM_TEST_RENDER_FAILURE: forced render failure");
        }
        int RefinementDelay(std::chrono::steady_clock::time_point &start) override
        {
            std::lock_guard lock(impl.mutex);
            // Lighting held back during camera motion was published after
            // the camera came to rest: the quiet interval started then.
            // Material values edited faster than the delay (a slider drag)
            // wait for it as camera moves do.
            if (impl.refinedCameraKnown && impl.refinedCameraRevision == cameraRevision &&
                !(impl.rapidMaterialGeneration != 0 && impl.rapidMaterialGeneration == generation))
                return 0;
            if (impl.refineFromCameraChange) start = std::min(start, impl.lastCameraChange);
            return impl.settings.refinementDelayMs;
        }
        bool SkipPreview() override
        {
            std::lock_guard lock(impl.mutex);
            return impl.refinedCameraKnown && impl.refinedCameraRevision == cameraRevision &&
                impl.materialValueGeneration != 0 && impl.materialValueGeneration == generation;
        }
        void WarnUnsupported(size_t output) override { _WarnUnsupportedAov(bindings[output].aovName); }
        void BeginFrame(size_t output, bool clearWorking) override
        {
            {
                std::lock_guard lock(impl.mutex);
                impl.refinedCameraRevision = cameraRevision;
                impl.refinedCameraKnown = true;
                impl.refinedGeneration = generation;
            }
            PrismRenderBuffer *buffer = buffers[output];
            // A new accumulation: the denoised AOV shows its preview, then its
            // denoises. Without a preview of this accumulation (offline
            // renders, edits that skip it) it holds no image until the first
            // denoise, never an earlier render's.
            if (_AovKind(bindings[output].aovName) == AovKind::Denoised &&
                buffer->CapturePublished().frame != Published(currentFrame))
                buffer->PublishCleared(_NoImageValue(bindings[output]));
            buffer->BeginFrame(bindings[output].clearValue, clearWorking);
        }
        void WriteFloat(size_t output, unsigned x, unsigned y, const float *values, size_t count,
                        bool accumulate) override
        {
            buffers[output]->WriteFloat(x, y, values, count, accumulate);
        }
        void WriteInt(size_t output, unsigned x, unsigned y, const int *values, size_t count) override
        {
            buffers[output]->WriteInt(x, y, values, count);
        }
        void KeepAccumulated(size_t output, unsigned x, unsigned y) override
        {
            buffers[output]->KeepAccumulated(x, y);
        }
        void RecordWriteNanoseconds(size_t output, uint64_t value) override
        {
            buffers[output]->RecordWriteNanoseconds(value);
        }
        void Publish(size_t output, Frame const &frame) override { buffers[output]->Publish(Published(frame)); }
        void SetConverged(size_t output, bool converged) override { buffers[output]->SetConverged(converged); }
        // The id outputs a task controller binds next to the displayed one
        // for picking and selection: their previews are magnified only when
        // something reads them (a pick, a selection highlight, a host that
        // displays them). Every other output publishes its preview at once.
        bool DeferPreview(size_t output) const
        {
            const AovKind kind = _AovKind(bindings[output].aovName);
            return kind == AovKind::PrimId || kind == AovKind::InstanceId || kind == AovKind::ElementId;
        }
        // The bytes a preview publishes at the view's size (none for a
        // deferred one).
        uint64_t PublishedBytes(size_t output) const override
        {
            if (DeferPreview(output)) return 0;
            return static_cast<uint64_t>(width) * height * HdDataSizeOfFormat(buffers[output]->GetFormat());
        }
        void PublishPreviewFloat(size_t output, unsigned previewWidth, unsigned previewHeight,
                                 std::vector<float> const &values, size_t components, Frame const &frame,
                                 bool smooth) override
        {
            buffers[output]->PublishPreviewFloat(previewWidth, previewHeight, values, components,
                                                 Published(frame), smooth, DeferPreview(output));
            if (impl.cardPresentation && _AovKind(bindings[output].aovName) == AovKind::Color)
                impl.cardPresentation->NotePreview(false, std::exchange(refusal, {}));
        }
        void CardPreviewRefused(std::string const &reason) override { refusal = reason; }
        void PublishPreviewInt(size_t output, unsigned previewWidth, unsigned previewHeight,
                               std::vector<int> const &values, size_t components, Frame const &frame) override
        {
            buffers[output]->PublishPreviewInt(previewWidth, previewHeight, values, components, Published(frame),
                                               DeferPreview(output));
        }
        bool PrepareCardPreview(prism::device::CardPreview &preview) override
        {
            // Other outputs and formats go through host memory.
            auto refuse = [&](size_t output, char const *what) {
                if (impl.cardPresentation && impl.cardPresentation->Usable())
                    refusal = std::string(what) + bindings[output].aovName.GetString() + " needs host memory";
                return false;
            };
            bool color = false;
            for (size_t i = 0; i < bindings.size(); ++i) {
                PrismRenderBuffer const *buffer = buffers[i];
                if (!buffer) continue;
                const AovKind kind = _AovKind(bindings[i].aovName);
                const HdFormat format = kind == AovKind::Color ? HdFormatFloat32Vec4
                    : kind == AovKind::Depth ? HdFormatFloat32
                    : DeferPreview(i) ? HdFormatInt32 : HdFormatInvalid;
                if (format == HdFormatInvalid) return refuse(i, "the output ");
                if (buffer->GetFormat() != format) return refuse(i, "the format of the output ");
                if (buffer->GetWidth() != width || buffer->GetHeight() != height)
                    return refuse(i, "the size of the output ");
                color = color || kind == AovKind::Color;
            }
            if (!color || !impl.cardPresentation || !impl.cardPresentation->NextPreview()) return false;
            // The projection's constant part of z / w is taken out, which leaves the shader's
            // single precision enough for the depth.
            const GfMatrix4d clip = camera.worldToView * camera.projection;
            const double k = camera.projection[2][3] != 0.0 ? camera.projection[2][2] / camera.projection[2][3] : 0.0;
            for (int row = 0; row < 4; ++row) {
                preview.depthZ[row] = float(0.5 * (clip[row][2] - k * clip[row][3]));
                preview.depthW[row] = float(clip[row][3]);
            }
            preview.depthBias = float(0.5 * k + 0.5);
            preview.transform = transform.has_value();
            if (transform) std::copy(transform->begin(), transform->end(), preview.matrix);
            return true;
        }
        void PublishCardPreview(std::shared_ptr<prism::device::CardPicture> const &picture, Frame const &frame) override
        {
            using Pixels = prism::device::CardPixels;
            using Role = PrismRenderBuffer::CardRole;
            auto publication = std::make_shared<CardPublication>();
            publication->serial = impl.cardPresentation->NextSerial();
            publication->frame = Published(frame);
            publication->geometry = picture->Geometry();
            publication->presentation = impl.cardPresentation;
            for (size_t i : prism::session::PublicationOrder(bindings.size(),
                     [&](size_t output) { return _AovKind(bindings[output].aovName); })) {
                if (!buffers[i]) continue;
                const AovKind kind = _AovKind(bindings[i].aovName);
                PrismRenderBuffer::CardValues values;
                Role role = Role::Id;
                if (kind == AovKind::Color) {
                    role = Role::Colour;
                    publication->colour = buffers[i]->GetStockOutput();
                    values = [](Pixels const &pixels, std::vector<float> *floats, std::vector<int> *) {
                        *floats = pixels.colour;
                    };
                } else if (kind == AovKind::Depth) {
                    role = Role::Depth;
                    values = [](Pixels const &pixels, std::vector<float> *floats, std::vector<int> *) {
                        *floats = pixels.depth;
                    };
                } else {
                    values = [kind, camera = camera, snapshot = snapshot](Pixels const &pixels, std::vector<float> *,
                                                                          std::vector<int> *ints) {
                        RTCRayHit miss{};
                        miss.hit.geomID = RTC_INVALID_GEOMETRY_ID;
                        ints->resize(pixels.hits.size() / 2);
                        tbb::parallel_for(size_t(0), ints->size(), [&](size_t pixel) {
                            RayHit hit(miss);
                            hit.geomid = static_cast<int>(pixels.hits[2 * pixel]);
                            hit.primid = static_cast<int>(pixels.hits[2 * pixel + 1]);
                            _ResolvePrimaryAov(kind, hit, camera, snapshot.get(), nullptr, &(*ints)[pixel]);
                        });
                    };
                }
                publication->outputs.push_back({buffers[i], role, std::move(values)});
            }
            for (CardPublication::Output const &output : publication->outputs)
                output.buffer->JoinCard(*publication);
            for (CardPublication::Output const &output : publication->outputs)
                output.buffer->PublishCard(picture, publication);
            impl.cardPresentation->NotePreview(true);
        }
        void PublishDenoised(size_t output, std::vector<float> const &rgba, unsigned width, unsigned height,
                             Frame const &frame) override
        {
            PrismRenderBuffer *buffer = buffers[output];
            tbb::parallel_for(0u, height, [&](unsigned int y) {
                for (unsigned int x = 0; x < width; ++x)
                    buffer->WriteFloat(x, height - 1 - y,
                        rgba.data() + (static_cast<size_t>(y) * width + x) * 4, 4, false);
            });
            buffer->Publish(Published(frame));
        }
        void PresentDenoisedColor(std::vector<float> const &rgba, unsigned width, unsigned height,
                                  Frame const &frame) override
        {
            // Render-buffer rows are bottom-up float4, as the colour's; the
            // denoiser ran in the working space.
            auto bytes = std::make_shared<std::vector<uint8_t>>(rgba.size() * sizeof(float));
            const size_t rowBytes = static_cast<size_t>(width) * 4 * sizeof(float);
            for (unsigned int y = 0; y < height; ++y)
                std::memcpy(bytes->data() + static_cast<size_t>(height - 1 - y) * rowBytes,
                            rgba.data() + static_cast<size_t>(y) * width * 4, rowBytes);
            if (transform) {
                float *pixels = reinterpret_cast<float *>(bytes->data());
                tbb::parallel_for(size_t(0), static_cast<size_t>(width) * height,
                    [&](size_t pixel) { ToOutput(pixels + pixel * 4); });
            }
            std::shared_ptr<const std::vector<uint8_t>> shown = std::move(bytes);
            // A colour buffer of another format (Float16Vec4, for example) gets
            // the same pixels in its own encoding, so Map() hands every host
            // the denoised colour.
            for (size_t i = 0; i < bindings.size(); ++i) {
                if (_AovKind(bindings[i].aovName) != AovKind::Color || !buffers[i]) continue;
                if (buffers[i]->GetFormat() == HdFormatFloat32Vec4)
                    buffers[i]->SetDenoisedPresentation(shown, Published(frame));
                else
                    buffers[i]->SetDenoisedPresentation(
                        buffers[i]->EncodeRgba(reinterpret_cast<float const *>(shown->data()),
                                               static_cast<size_t>(width) * height),
                        Published(frame));
            }
        }
        void ResolvePrimary(size_t output, AovKind kind, RayHit const &hit, float *values, int *id) const override
        {
            if (kind == AovKind::Material) _ResolveShaderAov(shaderAovs[output], *snapshot, hit, values);
            else _ResolvePrimaryAov(kind, hit, camera, snapshot.get(), values, id);
        }
        bool BeginPresentation(Frame const &frame, size_t tileCount) override
        {
            displays.clear();
            for (auto const &binding : bindings) {
                if (binding.aovName != HdAovTokens->color) continue;
                auto *buffer = dynamic_cast<PrismRenderBuffer *>(binding.renderBuffer);
                if (!buffer || std::any_of(displays.begin(), displays.end(),
                        [buffer](auto const &t) { return t.buffer == buffer; })) continue;
                auto base = buffer->CapturePublished();
                if (base.format != HdFormatFloat32Vec4 || base.frame != Published(frame) || !base.pixels) continue;
                if (buffer->HasDenoisedPresentation(Published(frame))) continue;
                displays.push_back({buffer, base, {}});
                displays.back().tiles.resize(tileCount);
            }
            return !displays.empty();
        }
        bool PresentTiles(prism::session::PassTiles const &pass, double &publicationMilliseconds) override
        {
            for (size_t j = 0; j != pass.completed.size(); ++j) {
                auto const &tile = pass.tiles[pass.completed[j]];
                for (auto &target : displays) {
                    auto payload = std::make_shared<PrismRenderBuffer::PresentationTile>();
                    payload->x = tile.x; payload->y = height - tile.y - tile.height;
                    payload->width = tile.width; payload->height = tile.height;
                    payload->rgba.resize(static_cast<size_t>(tile.width) * tile.height * 4);
                    auto const *previous = reinterpret_cast<float const *>(target.base.pixels->data());
                    const int sample = pass.sample;
                    for (unsigned y = 0; y < tile.height; ++y) {
                        for (unsigned x = 0; x < tile.width; ++x) {
                            const size_t pixel = static_cast<size_t>(tile.y + y) * width + tile.x + x;
                            const size_t offset = (static_cast<size_t>(height - 1 - tile.y - y) * width + tile.x + x) * 4;
                            float *dst = payload->rgba.data() + (static_cast<size_t>(tile.height - 1 - y) * tile.width + x) * 4;
                            const auto tint = pass.tint ? pass.tint(pixel) : prism::session::BackgroundTint{};
                            const Color3 c = pass.colors[pixel] + tint.color;
                            float values[4] = {c.x(), c.y(), c.z(), pass.tint ? tint.alpha : pass.coverage[pixel]};
                            ToOutput(values);
                            const bool fresh = pass.traced(pixel);
                            for (size_t component = 0; component < 4; ++component)
                                dst[component] = !fresh ? previous[offset + component] :
                                    sample == 0 ? values[component] :
                                    (previous[offset + component] * sample + values[component]) / (sample + 1);
                        }
                    }
                    target.tiles[tile.index] = std::move(payload);
                }
            }
            if (pass.completed.empty() || StopRequested()) return false;
            const auto publicationStart = std::chrono::steady_clock::now();
            ++presentationRevision;
            for (auto &target : displays) {
                auto packet = std::make_shared<PrismRenderBuffer::PresentationSnapshot>();
                packet->base = target.base;
                packet->pass = static_cast<uint64_t>(pass.sample);
                packet->revision = presentationRevision;
                packet->tiles = target.tiles;
                target.buffer->SetPresentationSnapshot(std::move(packet));
            }
            publicationMilliseconds = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - publicationStart).count();
            return true;
        }
        // Release previous raw image references so publication can recycle
        // their storage. The buffer keeps the immutable display override
        // alive until Publish.
        void EndPresentation() override { displays.clear(); }
        void ClearPresentation() override
        {
            for (auto *buffer : buffers)
                if (buffer) buffer->ClearPresentationPixels();
            displays.clear();
        }
    } target(*_impl, bindings, snapshot, camera, width, height, generation, cameraRevision, output.transform);
    target.cardDevice = renderDevice;

    prism::detail::HostedRun run;
    run.preference = settings.device;
    // The job and the passes own the snapshot, so a published replacement
    // cannot free or (as an inactive bank) edit the scene they read.
    run.scene = std::shared_ptr<SceneManager>(snapshot, snapshot->scene.get());
    for (std::size_t i = 0; i < bindings.size(); ++i)
        run.outputs.push_back({_AovKind(bindings[i].aovName), target.buffers[i] != nullptr});
    prism::session::ProgressiveSettings &progressive = run.settings;
    progressive.samples = settings.samples;
    progressive.seed = settings.seed;
    progressive.sampleClamp = settings.sampleClamp;
    progressive.directClamp = settings.directClamp;
    progressive.indirectClamp = settings.indirectClamp;
    progressive.pixelCenters = settings.pixelCenters;
    progressive.pixelFilter = settings.pixelFilter;
    progressive.adaptiveThreshold = settings.adaptiveThreshold;
    progressive.adaptiveMinSamples = settings.adaptiveMinSamples;
    progressive.timeLimitSeconds = settings.timeLimitSeconds;
    progressive.nee = {settings.neeProbabilityMin, settings.neeFromDepth, settings.spatialLights, settings.allLights,
                       settings.mediumGuiding, settings.emissiveSphereNee, settings.separateDome,
                       settings.rouletteMode, settings.sobolGroups, settings.domeFolding,
                       settings.mnee, settings.causticPass};
    progressive.transparentEscapes = snapshot->domeCount == 0 || !settings.domeLightCameraVisibility;
    progressive.previewEnabled = settings.previewEnabled && settings.enableInteractive;
    progressive.previewMode = settings.previewMode == RenderSettings::PreviewMode::Approximate
                                  ? prism::session::PreviewMode::Approximate
                              : settings.previewMode == RenderSettings::PreviewMode::Direct
                                  ? prism::session::PreviewMode::Direct
                                  : prism::session::PreviewMode::PathTraced;
    progressive.previewMinScale = settings.previewMinScale;
    progressive.previewDenoise = settings.previewDenoise;
    progressive.previewHoldSamples = settings.previewHoldSamples;
    progressive.previewHoldMs = settings.previewHoldMs;
    progressive.cpuReservedThreads = settings.cpuReservedThreads;
    progressive.cpuWorkerPriority = settings.cpuWorkerPriority;
    progressive.keepPassScratch = settings.keepPassScratch;
    progressive.adaptivePreview = settings.adaptivePreview;
    progressive.previewTargetMs = settings.previewTargetMs;
    progressive.previewMaxDimension = settings.previewMaxDimension;
    progressive.textureStreamingPrepass = settings.textureStreamingPrepass;
    progressive.denoise = settings.denoise;
    progressive.denoiseInterval = settings.denoiseInterval;
    progressive.denoiseSettings = settings.denoiseSettings;
    progressive.gpuPreparationPreview = settings.gpuPreparationPreview;
    progressive.gpuPreparationPreviewMaxMiB = settings.gpuPreparationPreviewMaxMiB;
    run.view.rays = _CameraParameters(camera);
    // Motion blur (docs/motion_blur.md): the camera's shutter and samples;
    // the session decides for its device whether the render blurs.
    run.view.rays.motion.shutter = prism::Shutter{camera.shutterOpen, camera.shutterClose};
    for (auto const &[time, matrix] : camera.cameraToWorldSamples)
        run.view.rays.motion.cameraToWorld.push_back({time, prism::usd::ToMatrix4d(matrix)});
    run.motionBlur = settings.MotionBlur();
    run.timeCodesPerSecond = timeCodesPerSecond;
    run.view.exposureScale = settings.exposure != 0.0f ? camera.linearExposureScale * std::exp2(settings.exposure)
                                                        : camera.linearExposureScale;
    run.view.width = width;
    run.view.height = height;
    run.generation = generation;
    run.diagnosticsLabel = "hydra";
    // A run that fails (an image over the GPU's buffer limits, a device that
    // breaks down) must not leave the render thread: an exception out of its
    // callback ends the process. The failure is reported, the buffers hold no
    // image (never the previous render's pixels, nor this run's partial ones),
    // the render counts as finished (the host stops waiting for it) and a
    // change of the view or the size starts a new run, from its first sample.
    // Test hook: PRISM_TEST_RENDER_FAILURE=N fails the run once it has
    // published N frames (0: before it starts).
    bool finished = false;
    std::string failure;
    try {
        if (const char *forced = std::getenv("PRISM_TEST_RENDER_FAILURE"); forced && *forced) {
            target.failAfterFrames = std::atoi(forced);
            if (target.failAfterFrames <= 0)
                throw std::runtime_error("PRISM_TEST_RENDER_FAILURE: forced render failure");
        }
        if (!target.ResolveShaderAovs(settings)) return;
        const frame_timeline::LabelScope labels({0, static_cast<uint32_t>(cameraRevision)});
        finished = SessionAccess::runHosted(_impl->session, run, target);
        std::lock_guard lock(_impl->mutex);
        if (finished) _impl->ClearRenderFailureLocked();
    } catch (std::bad_alloc const &) {
        failure = "out of memory while rendering the scene";
    } catch (std::exception const &error) {
        failure = *error.what() ? error.what() : "the render failed";
    } catch (...) {
        // A render device's exception of no standard type.
        failure = "the render device failed with an unknown exception";
    }
    if (!failure.empty()) {
        TF_WARN("PrismRT: the render failed: %s", failure.c_str());
        // The statistics report the failure before the buffers are cleared: a
        // host that maps them empty reads why.
        {
            std::lock_guard lock(_impl->mutex);
            _impl->renderFailure = failure;
            _impl->renderFailureGeneration = generation;
            _impl->renderFailureCameraRevision = cameraRevision;
            _impl->lastRunWithoutImage = true;
            _impl->PublishErrorLocked();
            _impl->renderSeconds = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - _impl->startTime).count();
        }
        _PublishNoImage(bindings);
        // The cleared buffers hold no accumulation (nor the geometric AOVs
        // that only the first sample writes): the next run starts over.
        SessionAccess::restartAccumulation(_impl->session);
        for (HdRenderPassAovBinding const &binding : bindings)
            if (auto *buffer = dynamic_cast<PrismRenderBuffer *>(binding.renderBuffer))
                buffer->SetConverged(!preparing);
        _converged.store(!preparing);
        return;
    }
    if (!finished) return;
    for (HdRenderPassAovBinding const &binding : bindings)
        if (auto *buffer = dynamic_cast<PrismRenderBuffer *>(binding.renderBuffer))
            buffer->SetConverged(!preparing);
    {
        std::lock_guard lock(_impl->mutex);
        _impl->renderSeconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - _impl->startTime).count();
    }
    _converged.store(!preparing);
    // The view rests: no pass boundary comes any more.
    if (_converged.load()) _impl->hostBoost.Restore();
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!target.StopRequested() && !target.TrimPreviews() && std::chrono::steady_clock::now() < limit)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
}

bool SceneBridge::IsConverged() const
{
    if (!_converged.load()) return false;
    std::lock_guard lock(_impl->mutex);
    if (_impl->lastRunWithoutImage) return true;
    if (_impl->PreparationFailedLocked()) return true;
    const uint64_t displayedCameraRevision = _impl->lastPublishedFrame
        ? _impl->lastPublishedFrame->cameraRevision : 0;
    return !_impl->DisplayedScenePredatesEditsLocked() && displayedCameraRevision != 0 &&
        displayedCameraRevision == _impl->cameraRevision;
}

SdfPath SceneBridge::GetPrimPath(int primId) const
{
    std::lock_guard lock(_impl->mutex);
    auto const picking = _impl->lastPublishedFrame
        ? _impl->lastPublishedFrame->picking : nullptr;
    if (!picking || primId < 0 ||
        static_cast<size_t>(primId) >= picking->primPaths.size()) return {};
    return picking->primPaths[primId];
}

SdfPath SceneBridge::GetInstancerPath(int primId) const
{
    std::lock_guard lock(_impl->mutex);
    auto const picking = _impl->lastPublishedFrame
        ? _impl->lastPublishedFrame->picking : nullptr;
    if (!picking || primId < 0 ||
        static_cast<size_t>(primId) >= picking->instancerPaths.size()) return {};
    return picking->instancerPaths[primId];
}

std::vector<PrismRenderBuffer *> SceneBridge::GetRenderBuffers() const
{
    std::vector<PrismRenderBuffer *> result;
    std::lock_guard lock(_impl->mutex);
    result.reserve(_impl->bindings.size());
    for (HdRenderPassAovBinding const &binding : _impl->bindings)
        if (auto *buffer = dynamic_cast<PrismRenderBuffer *>(binding.renderBuffer))
            result.push_back(buffer);
    return result;
}

void SceneBridge::RemoveRenderBuffer(HdRenderBuffer *buffer)
{
    if (!buffer) return;
    // The worker must not restart the render thread before the binding goes.
    Impl::HostDrive drive(*_impl);
    _impl->renderThread->StopRender();
    std::lock_guard lock(_impl->mutex);
    _impl->bindings.erase(std::remove_if(
        _impl->bindings.begin(), _impl->bindings.end(),
        [buffer](HdRenderPassAovBinding const &binding) {
            return binding.renderBuffer == buffer;
        }), _impl->bindings.end());
    _impl->stateDirty = true;
    _converged.store(false);
}

prism::Progress::Snapshot SceneBridge::GetProgress() const
{
    return _impl->progress.Read();
}

VtDictionary SceneBridge::GetProgressStats() const
{
    const auto progress = _impl->progress.Read();
    using prism::Phase;
    auto count = [&](Phase phase, bool total) {
        auto const &state = progress.phases[size_t(phase)];
        return VtValue(static_cast<int>(std::min<uint64_t>(
            total ? state.total : state.done, std::numeric_limits<int>::max())));
    };
    VtDictionary result;
    result["prismPhase"] = VtValue(progress.phase);
    result["prismPhaseDetail"] = VtValue(progress.detail);
    result["prismPhaseSeconds"] = VtValue(progress.phaseSeconds);
    result["prismDevice"] = VtValue(progress.device);
    result["prismError"] = VtValue(progress.error);
    // GPU shaders or pipelines that failed to compile or be created (the
    // scene then renders on the CPU, or partly wrong on the GPU): how many,
    // and the latest one's message (device/gpu/shader_failure.h).
    result["prismGpuShaderFailures"] = VtValue(static_cast<int>(
        std::min<uint64_t>(progress.gpuShaderFailures, std::numeric_limits<int>::max())));
    result["prismGpuShaderFailure"] = VtValue(progress.gpuShaderFailure);
    // True while the CPU device renders a preview for a GPU that is preparing.
    result["prismGpuPreview"] = VtValue(SessionAccess::counters(_impl->session).gpuPreviewActive);
    std::string active;
    for (size_t i = 0; i < progress.phases.size(); ++i) {
        if (!progress.phases[i].active) continue;
        if (!active.empty()) active += ',';
        active += prism::PhaseName(Phase(i));
    }
    result["prismActivePhases"] = VtValue(active);
    result["prismMeshesDone"] = count(Phase::Loading, false);
    result["prismMeshesTotal"] = count(Phase::Loading, true);
    result["prismMaterialsDone"] = count(Phase::Materials, false);
    result["prismMaterialsTotal"] = count(Phase::Materials, true);
    result["prismTexturesDone"] = count(Phase::Textures, false);
    result["prismTexturesTotal"] = count(Phase::Textures, true);
    result["prismUploadDone"] = count(Phase::Upload, false);
    result["prismUploadTotal"] = count(Phase::Upload, true);
    return result;
}

VtDictionary SceneBridge::GetStats() const
{
    // Progress first and lock-free: it must stay current while the bridge
    // mutex below is busy.
    VtDictionary result = GetProgressStats();
    std::lock_guard lock(_impl->mutex);
    // The flag first, under the mutex that a restart holds: once it is true,
    // every value read after it is the finished render's.
    const bool converged = _converged.load();
    const prism::detail::HostedCounters counters = SessionAccess::counters(_impl->session);
    const int64_t completed = static_cast<int64_t>(counters.samples);
    result["completedSamples"] = VtValue(completed);
    result["converged"] = VtValue(converged);
    // The progressive loop's statistics (under its own mutex, which may be
    // taken inside the bridge mutex but never around it).
    const prism::session::ProgressiveStats engineStats = SessionAccess::stats(_impl->session);
    // Standard Hydra progress keys that hosts such as usdview read:
    // numCompletedSamples (int) and percentDone (double, 0-100). A converged
    // pass reports 100 even below the target (adaptive early-out, time
    // limit). With adaptive sampling, pixels that stopped count as done and
    // the others by their samples, so the estimate keeps moving while the
    // last pixels refine; with a time limit, at least the elapsed fraction.
    // Colour: the working space and the presented AOVs' output space.
    if (auto color = _impl->renderer->colorManagement())
        result["prismWorkingColorSpace"] = VtValue(color->workingSpace());
    result["prismOutputColorSpace"] = VtValue(_impl->output.space);
    const int targetSamples = std::max(1, _impl->settings.samples);
    result["numCompletedSamples"] = VtValue(static_cast<int>(
        std::min<int64_t>(completed, std::numeric_limits<int>::max())));
    result["targetSamples"] = VtValue(targetSamples);
    const double active = completed > 0 ? counters.activePixelFraction : 1.0;
    const double progress = prism::detail::ProgressFraction(counters.samples, targetSamples, active,
        _impl->settings.timeLimitSeconds, counters.timeLimitFraction);
    result["percentDone"] = VtValue(converged ? 100.0 :
        std::clamp(100.0 * progress, 0.0, std::nextafter(100.0, 0.0)));
    result["activePixelFraction"] = VtValue(active);
    // Render progress timing (docs/hydra_internals.md): rendering time since the last
    // restart (loading and device preparation excluded), pixel-samples per
    // second of the last passes, and the estimated time left (-1 unknown).
    result["elapsedSeconds"] = VtValue(engineStats.elapsedSeconds);
    result["samplesPerSecond"] = VtValue(engineStats.samplesPerSecond);
    result["estimatedSecondsRemaining"] = VtValue(engineStats.estimatedSecondsRemaining);
    result["timeLimitReached"] = VtValue(counters.timeLimitReached);
    // Denoising (docs/denoising.md): denoises shown and the last one's time.
    result["denoises"] = VtValue(static_cast<int64_t>(counters.denoisesPublished));
    result["denoiseMilliseconds"] = VtValue(counters.lastDenoiseMilliseconds);
    // The passes the denoised colour and AOV stand for: 0 until this
    // accumulation has a denoise, and after a restart that has not run yet.
    result["denoisedSamples"] = VtValue(static_cast<int64_t>(
        counters.denoisedSamples <= counters.samples ? counters.denoisedSamples : 0));
    result["denoiser"] = VtValue(engineStats.denoiserName);
    result["refinementPublishes"] = VtValue(static_cast<int64_t>(engineStats.refinementPublishes));
    result["devicePreparing"] = VtValue(engineStats.devicePreparing);
    result["devicePreparations"] = VtValue(static_cast<int64_t>(counters.devicePreparations));
    result["devicePreparationsInterrupted"] = VtValue(
        static_cast<int64_t>(counters.devicePreparationsInterrupted));
    result["devicePreparationSeconds"] = VtValue(engineStats.devicePreparationSeconds);
    result["deferredEnvironmentCaptures"] = VtValue(
        static_cast<int64_t>(_impl->deferredEnvironmentCaptures));
    result["gpuPreviewPasses"] = VtValue(static_cast<int64_t>(counters.gpuPreviewSamples));
    result["gpuPreviewHandovers"] = VtValue(static_cast<int64_t>(counters.gpuPreviewHandovers));
    result["gpuPreviewHandoverSample"] = VtValue(static_cast<int64_t>(counters.gpuPreviewHandoverSample));
    // GPU texture streaming (prism:materials:textureStreaming in docs/hydra_settings.md).
    if (auto const renderDevice = SessionAccess::device(_impl->session)) {
        const prism::device::TextureStreamingStats streaming = renderDevice->TextureStreaming();
        constexpr double mib = 1.0 / 1048576.0;
        result["prismTextureStreaming"] = VtValue(streaming.active);
        result["prismTextureResidentMiB"] = VtValue(double(streaming.residentBytes) * mib);
        result["prismTextureBudgetMiB"] = VtValue(double(streaming.budgetBytes) * mib);
        result["prismTextureMemoryMiB"] = VtValue(double(streaming.imageBytes) * mib);
        result["prismDeviceMemoryMiB"] = VtValue(double(streaming.deviceBytes) * mib);
        result["prismTexturesStreamed"] = VtValue(static_cast<int>(streaming.images));
        result["prismTexturesRequested"] = VtValue(static_cast<int>(streaming.requested));
        result["prismTexturesPending"] = VtValue(static_cast<int>(streaming.pending));
        result["prismTexturesBelowRequested"] = VtValue(static_cast<int>(streaming.belowRequested));
        result["textureStreamingUploads"] = VtValue(static_cast<int64_t>(streaming.uploads));
        result["textureStreamingUploadedMiB"] = VtValue(double(streaming.uploadedBytes) * mib);
        result["textureStreamingFeedbackRounds"] = VtValue(static_cast<int64_t>(streaming.feedbackRounds));
        // Bottom-level acceleration structures kept and built over the GPU
        // device's scene builds (zero on the CPU device).
        const prism::device::AccelerationStats acceleration = renderDevice->Acceleration();
        result["prismStructuresKept"] = VtValue(static_cast<int64_t>(acceleration.structuresKept));
        result["prismStructuresBuilt"] = VtValue(static_cast<int64_t>(acceleration.structuresBuilt));
        // The top level and the scene buffers over the same builds: an edit
        // of lights only keeps the top level and uploads only lighting.
        result["prismTopLevelBuilt"] = VtValue(static_cast<int64_t>(acceleration.topLevelBuilt));
        result["prismTopLevelKept"] = VtValue(static_cast<int64_t>(acceleration.topLevelKept));
        result["prismScenePreparations"] = VtValue(static_cast<int64_t>(acceleration.scenePreparations));
        result["prismGeometryUploads"] = VtValue(static_cast<int64_t>(acceleration.geometryUploads));
        result["prismSceneBufferUploads"] = VtValue(static_cast<int64_t>(acceleration.bufferUploads));
        result["prismLightingBufferUploads"] = VtValue(static_cast<int64_t>(acceleration.lightingUploads));
        result["prismEnvironmentTableUploads"] = VtValue(static_cast<int64_t>(acceleration.environmentTableUploads));
        result["prismSceneBuffersKept"] = VtValue(static_cast<int64_t>(acceleration.buffersKept));
    }
    // The device's material plan (src/material/program/planner.h): zero until a GPU device plans.
    {
        const prism::material::PlanCounts plan = SessionAccess::materialPlan(_impl->session);
        result["prismMaterialPlanned"] = VtValue(plan.planned);
        result["prismMaterialPlanLayout"] = VtValue(
            std::string(plan.planned ? prism::material::LayoutName(plan.layout) : ""));
        result["prismMaterialPlanMaterials"] = VtValue(static_cast<int64_t>(plan.materials));
        result["prismMaterialPlanPrograms"] = VtValue(static_cast<int64_t>(plan.programs));
        result["prismMaterialPlanSets"] = VtValue(static_cast<int64_t>(plan.sets));
        result["prismMaterialPlanSpeculationMisses"] = VtValue(static_cast<int64_t>(plan.speculationMisses));
    }
    result["textureStreamingRestarts"] = VtValue(static_cast<int64_t>(counters.textureStreamingRestarts));
    result["firstPassPrimaryScratchBytes"] = VtValue(static_cast<int64_t>(engineStats.firstPassPrimaryScratchBytes));
    result["colorTracedPixels"] = VtValue(static_cast<int64_t>(counters.colorTracedPixels));
    result["geometricOnlyPixels"] = VtValue(static_cast<int64_t>(counters.geometricOnlyPixels));
    result["passScratchBytes"] = VtValue(static_cast<int64_t>(engineStats.passScratchBytes));
    result["colorPassScratchBytes"] = VtValue(static_cast<int64_t>(engineStats.colorPassScratchBytes));
    result["colorRngStorageBytes"] = VtValue(static_cast<int64_t>(engineStats.colorRngStorageBytes));
    result["lastPassTraceMilliseconds"] = VtValue(engineStats.lastPassTraceMilliseconds);
    result["lastPassCommitMilliseconds"] = VtValue(engineStats.lastPassCommitMilliseconds);
    result["lastPassPublicationMilliseconds"] = VtValue(engineStats.lastPassPublicationMilliseconds);
    result["lastPassPayloadMilliseconds"] = VtValue(engineStats.lastPassPayloadMilliseconds);
    result["lastPassWaitMilliseconds"] = VtValue(engineStats.lastPassWaitMilliseconds);
    result["lastPassAovWorkerMilliseconds"] = VtValue(engineStats.lastPassAovWorkerMilliseconds);
    result["lastPassRayWorkerMilliseconds"] = VtValue(engineStats.lastPassRayWorkerMilliseconds);
    result["meshCount"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->meshCount : 0));
    result["tangentCheckedMeshes"] = VtValue(
        _impl->snapshot ? _impl->snapshot->tangentCheckedMeshes : int64_t{0});
    result["tangentFreeMeshes"] = VtValue(
        _impl->snapshot ? _impl->snapshot->tangentFreeMeshes : int64_t{0});
    result["vertexCount"] = VtValue(
        _impl->snapshot ? _impl->snapshot->vertexCount : int64_t{0});
    result["triangleCount"] = VtValue(
        _impl->snapshot ? _impl->snapshot->triangleCount : int64_t{0});
    result["primCount"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->livePrimCount : 0));
    result["primPathSlotCount"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->primPathSlotCount : 0));
    result["snapshotBuilds"] = VtValue(static_cast<int64_t>(
        _impl->snapshotBuilds));
    result["topLevelSceneBuilds"] = VtValue(static_cast<int64_t>(
        _impl->prototypePool->topLevelSceneBuilds.load()));
    result["topLevelSceneCommits"] = VtValue(static_cast<int64_t>(
        _impl->prototypePool->topLevelSceneCommits.load()));
    result["lastCanonicalRecordsVisited"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->lastCanonicalRecordsVisited : 0));
    result["lastPickingRecordsVisited"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->lastPickingRecordsVisited : 0));
    result["lastCountRecordsVisited"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->lastCountRecordsVisited : 0));
    result["lastInputMetadataPrototypesVisited"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->lastInputMetadataPrototypesVisited : 0));
    result["lastDependencyPlacementsVisited"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->lastDependencyPlacementsVisited : 0));
    result["lastCanonicalMilliseconds"] = VtValue(
        _impl->snapshot ? _impl->snapshot->lastCanonicalMilliseconds : 0.0);
    result["lastPickingMilliseconds"] = VtValue(
        _impl->snapshot ? _impl->snapshot->lastPickingMilliseconds : 0.0);
    result["lastCountsMilliseconds"] = VtValue(
        _impl->snapshot ? _impl->snapshot->lastCountsMilliseconds : 0.0);
    result["lastDependencyMilliseconds"] = VtValue(
        _impl->snapshot ? _impl->snapshot->lastDependencyMilliseconds : 0.0);
    result["lastInputMetadataMilliseconds"] = VtValue(
        _impl->snapshot ? _impl->snapshot->lastInputMetadataMilliseconds : 0.0);
    result["lastInputComparisonMilliseconds"] = VtValue(
        _impl->snapshot ? _impl->snapshot->lastInputComparisonMilliseconds : 0.0);
    result["lastPlacementReconcileMilliseconds"] = VtValue(
        _impl->snapshot ? _impl->snapshot->lastPlacementReconcileMilliseconds : 0.0);
    result["lastPlacementTransformsUpdated"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->lastPlacementTransformsUpdated : 0));
    result["lastPrototypePlacementsRepointed"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->lastPrototypePlacementsRepointed : 0));
    result["lastPrototypePathsUpdated"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->lastPrototypePathsUpdated : 0));
    result["placementTopologyFallbacks"] = VtValue(static_cast<int64_t>(_impl->placementTopologyFallbacks));
    result["structuralLeafUpdates"] = VtValue(static_cast<int64_t>(_impl->structuralLeafUpdates));
    result["structuralPlacementDetachCalls"] = VtValue(static_cast<int64_t>(
        _impl->prototypePool->structuralPlacementDetachCalls.load()));
    result["structuralFallbacks"] = VtValue(static_cast<int64_t>(_impl->structuralFallbacks));
    result["lastStructuralPathsUpdated"] = VtValue(static_cast<int64_t>(_impl->snapshot ? _impl->snapshot->lastStructuralPathsUpdated : 0));
    result["lastStructuralPlacementsAttached"] = VtValue(static_cast<int64_t>(_impl->snapshot ? _impl->snapshot->lastStructuralPlacementsAttached : 0));
    result["lastStructuralPlacementsDetached"] = VtValue(static_cast<int64_t>(_impl->snapshot ? _impl->snapshot->lastStructuralPlacementsDetached : 0));
    result["prototypeUpdateFallbacks"] = VtValue(static_cast<int64_t>(_impl->prototypeUpdateFallbacks));
    result["enabledPlacementCount"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->enabledPlacementCount : 0));
    {
        std::lock_guard poolLock(_impl->prototypePool->mutex);
        auto const usage = _HiddenGeometryUsage(*_impl->prototypePool);
        const uint64_t budget = _impl->prototypePool->hiddenGeometryBudgetBytes.load();
        result["hiddenGeometryBudgetBytes"] = VtValue(static_cast<int64_t>(budget));
        result["hiddenGeometryResidentBytes"] = VtValue(static_cast<int64_t>(usage.residentBytes));
        result["hiddenGeometryPinnedBytes"] = VtValue(static_cast<int64_t>(usage.pinnedBytes));
        result["hiddenGeometryBudgetOverageBytes"] = VtValue(static_cast<int64_t>(
            budget && usage.residentBytes > budget ? usage.residentBytes - budget : 0));
    }
    result["hiddenGeometryEvictions"] = VtValue(static_cast<int64_t>(
        _impl->prototypePool->hiddenGeometryEvictions.load()));
    result["hiddenGeometryRestorations"] = VtValue(static_cast<int64_t>(
        _impl->prototypePool->hiddenGeometryRestorations.load()));
    result["evictedPrototypeCount"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->evictedPrototypes.size() : 0));
    result["snapshotBuildSeconds"] = VtValue(_impl->snapshotBuildSeconds);
    result["firstPublishSeconds"] = VtValue(_impl->firstPublishSeconds);
    result["spareSnapshotSeconds"] = VtValue(_impl->spareSnapshotSeconds);
    // wait_for does not consume the result; Prepare still installs it.
    result["spareSnapshotReady"] = VtValue(
        _impl->buildIsSpare && _impl->buildFuture.valid() &&
        _impl->buildFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready);
    result["spareSnapshotsInstalled"] = VtValue(static_cast<int64_t>(
        _impl->spareSnapshotsInstalled));
    result["spareSnapshotsDiscarded"] = VtValue(static_cast<int64_t>(
        _impl->spareSnapshotsDiscarded));
    result["sparePrototypeConversions"] = VtValue(static_cast<int64_t>(
        _impl->sparePrototypeConversions));
    result["sparePrototypeConversionCacheHits"] = VtValue(static_cast<int64_t>(
        _impl->sparePrototypeConversionCacheHits));
    const auto textureStats = _impl->textureService->stats();
    result["processTextureSourceBytesHashed"] = VtValue(static_cast<int64_t>(textureStats.sourceBytesHashed));
    result["processTextureHashCalls"] = VtValue(static_cast<int64_t>(textureStats.resourceHashCalls));
    result["processTextureSourceWaitSeconds"] = VtValue(textureStats.sourceWaitNanoseconds / 1.0e9);
    result["processTextureContentWaitSeconds"] = VtValue(textureStats.contentWaitNanoseconds / 1.0e9);
    result["processTextureColdPreparations"] = VtValue(static_cast<int64_t>(textureStats.coldPreparations));
    result["processTextureDiskHits"] = VtValue(static_cast<int64_t>(textureStats.diskCacheHits));
    result["processTextureMemoryHits"] = VtValue(static_cast<int64_t>(textureStats.memoryCacheHits));
    result["processTextureInspectSeconds"] = VtValue(textureStats.inspectNanoseconds / 1.0e9);
    result["processTextureDecodeSeconds"] = VtValue(textureStats.decodeNanoseconds / 1.0e9);
    result["processTexturePixelSeconds"] = VtValue(textureStats.pixelNanoseconds / 1.0e9);
    result["processTextureMipSeconds"] = VtValue(textureStats.mipNanoseconds / 1.0e9);
    result["processTexturePublishSeconds"] = VtValue(textureStats.publishNanoseconds / 1.0e9);
    result["processTextureTrimSeconds"] = VtValue(textureStats.trimNanoseconds / 1.0e9);
    result["processTextureLockWaitSeconds"] = VtValue(textureStats.lockWaitNanoseconds / 1.0e9);
    result["processTextureAheadRequests"] = VtValue(static_cast<int64_t>(textureStats.aheadRequests));
    result["processTextureAheadPreparations"] = VtValue(static_cast<int64_t>(textureStats.aheadPreparations));
    result["processTextureAheadMemoryHits"] = VtValue(static_cast<int64_t>(textureStats.aheadMemoryHits));
    const auto resourceStats = prism::materialx::GetResolvedMaterialResourceStats();
    result["processMaterialResourceReadCalls"] = VtValue(static_cast<int64_t>(resourceStats.sourceReadCalls));
    result["processMaterialResourceHashCalls"] = VtValue(static_cast<int64_t>(resourceStats.sourceHashCalls));
    result["processMaterialResourceBytesRead"] = VtValue(static_cast<int64_t>(resourceStats.sourceBytesRead));
    result["processMaterialResourceWaitSeconds"] = VtValue(resourceStats.waitNanoseconds / 1.0e9);
    result["processPreparationAdmissionWaitSeconds"] = VtValue(
        prism::PreparationAdmission::Shared().admissionWaitNanoseconds() / 1.0e9);

    result["preparationPending"] = VtValue(
        _impl->sceneDirty || _impl->captureActive ||
        _impl->buildFuture.valid());
    // Textures served from memory whose stamps Prepare checks, the last
    // check's duration and the reloads it caused.
    result["memoryTextures"] = VtValue(static_cast<int64_t>(_impl->memoryTextures.size()));
    result["memoryTextureCheckSeconds"] = VtValue(
        _impl->memoryTextureCheckNanoseconds.load(std::memory_order_relaxed) / 1.0e9);
    result["memoryTextureReloads"] = VtValue(
        static_cast<int64_t>(_impl->memoryTextureReloads.load(std::memory_order_relaxed)));
    // Preparation is pending but only a host Execute can advance it (the
    // capture, unless prism:device:backgroundPreparation is full).
    {
        using Mode = RenderSettings::BackgroundPreparation;
        const bool pending = _impl->sceneDirty || _impl->captureActive || _impl->buildFuture.valid();
        const Mode mode = _impl->settings.backgroundPreparation;
        const bool workerCan = mode == Mode::Full ? pending :
            mode == Mode::Publish && (_impl->buildFuture.valid() ||
                (_impl->captureActive && _impl->captureQueue.empty()));
        result["preparationWaitsForExecute"] = VtValue(pending && (!workerCan || _impl->hostStopped));
    }
    // Preparation steps the background worker took, and render starts it made.
    result["backgroundPreparationSteps"] = VtValue(static_cast<int64_t>(_impl->backgroundSteps));
    result["backgroundRenderStarts"] = VtValue(static_cast<int64_t>(_impl->backgroundStarts));
    // Process-wide: conversion jobs teardowns left to finish on their own.
    result["detachedBuildJobs"] = VtValue(static_cast<int64_t>(gDetachedBuilds.load()));
    result["detachedBuildJobsRunning"] = VtValue(static_cast<int64_t>(gDetachedBuildsRunning.load()));
    // The materials compiled for material AOVs, and (process-wide) the jobs that compile some now.
    result["materialAovCompiles"] = VtValue(_impl->shaderAovs.Compiles());
    result["materialAovJobsRunning"] = VtValue(ShaderAovCompiler::JobsRunning());
    result["preparationGeneration"] = VtValue(static_cast<int64_t>(
        _impl->requestedGeneration));
    result["displayedGeneration"] = VtValue(static_cast<int64_t>(
        _impl->activeGeneration));
    const bool displayedScenePredatesEdits = _impl->DisplayedScenePredatesEditsLocked();
    const uint64_t displayedCameraRevision = _impl->lastPublishedFrame
        ? _impl->lastPublishedFrame->cameraRevision : 0;
    result["displayedScenePredatesEdits"] = VtValue(displayedScenePredatesEdits);
    result["requestedCameraRevision"] = VtValue(static_cast<int64_t>(
        _impl->cameraRevision));
    result["displayedCameraRevision"] = VtValue(static_cast<int64_t>(
        displayedCameraRevision));
    // The image on show is of the current scene and camera: the checks
    // above, and no failed run has emptied the buffers since.
    result["displayedFrameCurrent"] = VtValue(
        !_impl->lastRunWithoutImage &&
        !displayedScenePredatesEdits && displayedCameraRevision != 0 &&
        displayedCameraRevision == _impl->cameraRevision);
    result["buildingGeneration"] = VtValue(static_cast<int64_t>(
        _impl->buildingGeneration));
    result["capturedPrims"] = VtValue(static_cast<int64_t>(
        _impl->capturedPrims));
    result["captureQueueRemaining"] = VtValue(static_cast<int64_t>(
        _impl->captureQueue.size()));
    result["retainedPrimRecordCount"] = VtValue(static_cast<int64_t>(
        _impl->staticPrims.size()));
    result["captureMilliseconds"] = VtValue(_impl->captureMilliseconds);
    result["captureBudgetMilliseconds"] = VtValue(
        _impl->captureBudgetMilliseconds);
    result["discardedSnapshotBuilds"] = VtValue(static_cast<int64_t>(
        _impl->discardedBuilds));
    result["reusedSnapshotBuilds"] = VtValue(static_cast<int64_t>(
        _impl->reusedSnapshotBuilds));
    result["renderSeconds"] = VtValue(_impl->renderSeconds);
    result["previewPublishes"] = VtValue(static_cast<int64_t>(
        engineStats.previewPublishes));
    result["refinementDelays"] = VtValue(static_cast<int64_t>(
        engineStats.refinementDelays));
    result["previewMilliseconds"] = VtValue(engineStats.previewMilliseconds);
    result["previewCostMilliseconds"] = VtValue(engineStats.previewCostMilliseconds);
    result["previewRayWorkMilliseconds"] = VtValue(
        engineStats.previewRayWorkMilliseconds);
    result["previewPublicationMilliseconds"] = VtValue(
        engineStats.previewPublicationMilliseconds);
    result["previewPublishedBytes"] = VtValue(static_cast<int64_t>(
        engineStats.previewPublishedBytes));
    result["previewTracedPixels"] = VtValue(static_cast<int64_t>(
        engineStats.previewTracedPixels));
    result["previewBoundAovCount"] = VtValue(static_cast<int64_t>(
        engineStats.previewBoundAovCount));
    result["prepareMilliseconds"] = VtValue(_impl->prepareMilliseconds);
    result["stopRenderMilliseconds"] = VtValue(
        _impl->stopRenderMilliseconds);
    // Waits of Execute for the preview of a new camera, those that reached
    // the limit, and the duration of the last one.
    result["previewWaits"] = VtValue(static_cast<int64_t>(_impl->previewWaits));
    result["previewWaitTimeouts"] = VtValue(static_cast<int64_t>(_impl->previewWaitTimeouts));
    result["previewWaitMilliseconds"] = VtValue(_impl->previewWaitMilliseconds);
    result["previewWidth"] = VtValue(static_cast<int64_t>(engineStats.previewWidth));
    result["previewHeight"] = VtValue(static_cast<int64_t>(engineStats.previewHeight));
    // prism:preview:mode direct: the last preview was direct light only, and
    // denoised (prism:preview:denoise) in previewDenoiseMilliseconds; direct
    // previews over prism:preview:targetMs, and passes held back after one.
    result["previewDirect"] = VtValue(engineStats.previewDirect);
    result["previewMode"] = VtValue(int64_t(engineStats.previewMode));
    result["previewDenoised"] = VtValue(engineStats.previewDenoised);
    result["previewDenoiseMilliseconds"] = VtValue(engineStats.previewDenoiseMilliseconds);
    result["previewOverTarget"] = VtValue(static_cast<int64_t>(engineStats.previewOverTarget));
    result["previewHeldPasses"] = VtValue(static_cast<int64_t>(engineStats.previewHeldPasses));
    result["instanceCount"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->instanceCount : 0));
    result["prototypeCount"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->geometries.size() : 0));
    result["prototypePathCount"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->prototypes.size() : 0));
    int64_t pickingTopologyPrimCount = 0;
    if (_impl->snapshot && _impl->snapshot->picking)
        pickingTopologyPrimCount = static_cast<int64_t>(std::count_if(
            _impl->snapshot->picking->instanceTopologies.begin(),
            _impl->snapshot->picking->instanceTopologies.end(),
            [](auto const &levels) { return !levels.empty(); }));
    result["pickingInstanceTopologyPrimCount"] = VtValue(
        pickingTopologyPrimCount);
    result["pickingInstanceTopologyFailures"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->pickingTopologyFailures : 0));
    result["sphereBatchCount"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->sphereBatches.size() : 0));
    int64_t sphereBatchEntries = 0;
    if (_impl->snapshot)
        for (auto const &batch : _impl->snapshot->sphereBatches)
            sphereBatchEntries += static_cast<int64_t>(batch.paths.size());
    result["sphereBatchEntryCount"] = VtValue(sphereBatchEntries);
    result["sphereBatchRebuilds"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->sphereBatchRebuilds : 0));
    result["sphereBatchEntriesUpdated"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->sphereBatchEntriesUpdated : 0));
    result["sphereBatchMaterialBytes"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->sphereBatchMaterialBytes : 0));
    result["sphereBatchConservativeFallbacks"] = VtValue(
        static_cast<int64_t>(_impl->sphereBatchFallbacks));
    result["materialPrototypesVisited"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->materialPrototypesVisited : 0));
    result["materialBindingsUpdated"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->materialBindingsUpdated : 0));
    result["lastPlacementRecordsVisited"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->lastPlacementRecordsVisited : 0));
    result["lastInstanceArrayElementsScanned"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->lastInstanceArrayElementsScanned : 0));
    result["lastPlacementTopologyAttached"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->lastPlacementTopologyAttached : 0));
    result["lastPlacementTopologyDetached"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->lastPlacementTopologyDetached : 0));
    result["lastVisibilityPlacementsUpdated"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ?
            _impl->snapshot->lastVisibilityPlacementsUpdated : 0));
    result["prototypeBuildCount"] = VtValue(static_cast<int64_t>(
        _impl->prototypeBuilds));
    result["prototypeConversions"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->prototypeConversions : 0));
    result["prototypeConversionCacheHits"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->prototypeConversionCacheHits : 0));
    // Edited meshes that took the other bank's conversion (PrototypePool::editConversions).
    result["editMeshConversionReuses"] = VtValue(static_cast<int64_t>(
        _impl->prototypePool ? _impl->prototypePool->editConversionReuses.load() : 0));
    result["speculativeMeshRetries"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->speculativeMeshRetries : 0));
    result["meshConversionSeconds"] = VtValue(
        _impl->snapshot ? _impl->snapshot->meshConversionSeconds : 0.0);
    result["embreeGeometryCommitSeconds"] = VtValue(
        _impl->snapshot ? _impl->snapshot->embreeGeometryCommitSeconds : 0.0);
    result["embreeSceneCommitSeconds"] = VtValue(
        _impl->snapshot ? _impl->snapshot->embreeSceneCommitSeconds : 0.0);
    result["sceneTraversalSeconds"] = VtValue(
        _impl->snapshot ? _impl->snapshot->sceneTraversalSeconds : 0.0);
    result["estimatedGeometryBytes"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->estimatedGeometryBytes : 0));
    result["activeSnapshotGeometryBytes"] = VtValue(static_cast<int64_t>(
        _impl->snapshot ? _impl->snapshot->estimatedGeometryBytes : 0));
    result["inactiveSnapshotGeometryBytes"] = VtValue(static_cast<int64_t>(
        _impl->inactiveSnapshot
            ? _impl->inactiveSnapshot->estimatedGeometryBytes : 0));
    result["activeEnvironmentImportanceTableBytes"] = VtValue(
        static_cast<int64_t>(_EnvironmentImportanceBytes(
            _impl->snapshot.get())));
    result["inactiveEnvironmentImportanceTableBytes"] = VtValue(
        static_cast<int64_t>(_EnvironmentImportanceBytes(
            _impl->inactiveSnapshot.get())));
    result["retainedSnapshotCount"] = VtValue(static_cast<int64_t>(
        (_impl->snapshot ? 1 : 0) + (_impl->inactiveSnapshot ? 1 : 0)));
    result["embreeLiveBytes"] = VtValue(static_cast<int64_t>(
        std::max<int64_t>(0, _impl->embreeMemory->live.load(
            std::memory_order_relaxed))));
    result["embreePeakBytes"] = VtValue(static_cast<int64_t>(
        std::max<int64_t>(0, _impl->embreeMemory->peak.load(
            std::memory_order_relaxed))));
    result["placementInvalidations"] = VtValue(static_cast<int64_t>(_impl->placementInvalidations));
    result["lastPlacementDirtyPathCount"] = VtValue(static_cast<int64_t>(_impl->lastPlacementDirtyPathCount));
    result["lastPrototypeDirtyPathCount"] = VtValue(static_cast<int64_t>(_impl->lastPrototypeDirtyPathCount));
    result["lastMaterialDirtyPathCount"] = VtValue(static_cast<int64_t>(_impl->lastMaterialDirtyPathCount));
    result["prototypeInvalidations"] = VtValue(static_cast<int64_t>(_impl->prototypeInvalidations));
    result["materialInvalidations"] = VtValue(static_cast<int64_t>(_impl->materialInvalidations));
    result["environmentInvalidations"] = VtValue(static_cast<int64_t>(_impl->environmentInvalidations));
    {
        VtDictionary counts;
        std::lock_guard resolutionLock(_impl->prototypePool->resolutionMutex);
        for (auto const &[path, count] : _impl->prototypePool->materialResolutions)
            counts[path.GetString()] = VtValue(static_cast<int64_t>(count));
        result["materialResolutionCounts"] = VtValue(counts);
    }
    result["environmentDistributionBuilds"] = VtValue(static_cast<int64_t>(
        _impl->prototypePool->environmentCache.BuildCount()));
    result["environmentDistributionCacheHits"] = VtValue(static_cast<int64_t>(
        _impl->prototypePool->environmentCache.HitCount()));
    result["sharedEnvironmentImportanceBytes"] = VtValue(static_cast<int64_t>(
        _impl->prototypePool->environmentCache.LiveImportanceBytes()));
    result["conservativeRebuilds"] = VtValue(static_cast<int64_t>(_impl->conservativeRebuilds));
    result["pinnedSnapshotFallbacks"] = VtValue(static_cast<int64_t>(_impl->pinnedSnapshotFallbacks));
    result["heldBankWaits"] = VtValue(static_cast<int64_t>(_impl->heldBankWaits));
    result["visibilityRecoveryRebuilds"] = VtValue(static_cast<int64_t>(
        _impl->visibilityRecoveryRebuilds));
    result["lastRebuildReason"] = VtValue(_impl->lastRebuildReason);
    // Why the current scene could not be prepared; empty while it can be.
    result["snapshotError"] = VtValue(
        _impl->failedGeneration == _impl->requestedGeneration
            ? _impl->generationFailure : std::string());
    // Why the render of the requested scene generation and camera failed;
    // empty while it has not, and once the host asks for another camera or
    // edits the scene.
    result["renderError"] = VtValue(
        _impl->renderFailureGeneration == _impl->requestedGeneration &&
        _impl->renderFailureCameraRevision == _impl->cameraRevision
            ? _impl->renderFailure : std::string());
    uint64_t writeNs = 0, publishNs = 0, mapNs = 0, presentationCopyBytes = 0;
    std::unordered_set<PrismRenderBuffer *> measuredBuffers;
    for (auto const &binding : _impl->bindings) {
        if (auto *buffer = dynamic_cast<PrismRenderBuffer *>(binding.renderBuffer)) {
            if (!measuredBuffers.insert(buffer).second) continue;
            writeNs += buffer->GetWriteNanoseconds();
            publishNs += buffer->GetPublishNanoseconds();
            mapNs += buffer->GetMapWaitNanoseconds();
            presentationCopyBytes += buffer->GetPresentationCopyBytes();
        }
    }
    result["bufferWriteProfilingEnabled"] = VtValue(
        SessionAccess::counters(_impl->session).profileBufferWrites);
    result["presentationCopyBytes"] = VtValue(static_cast<int64_t>(presentationCopyBytes));
    result["bufferWriteMilliseconds"] = VtValue(writeNs / 1.0e6);
    result["bufferPublicationMilliseconds"] = VtValue(publishNs / 1.0e6);
    result["bufferMapWaitMilliseconds"] = VtValue(mapNs / 1.0e6);
    if (_impl->materialService) {
        const auto stats = _impl->materialService->GetStats();
        result["materialRequests"] = VtValue(static_cast<int64_t>(stats.requests));
        result["materialConversionCalls"] = VtValue(static_cast<int64_t>(_impl->materialWorkTotals.conversionCalls));
        result["materialGenerationCalls"] = VtValue(static_cast<int64_t>(_impl->materialWorkTotals.generationCalls));
        result["materialTemplateCacheHits"] = VtValue(static_cast<int64_t>(_impl->materialWorkTotals.templateCacheHits));
        result["materialPathCacheHits"] = VtValue(static_cast<int64_t>(stats.pathCacheHits));
        result["materialContentCacheHits"] = VtValue(static_cast<int64_t>(stats.contentCacheHits));
        result["materialEarlyCacheHits"] = VtValue(static_cast<int64_t>(stats.earlyCacheHits));
        result["materialCompilations"] = VtValue(static_cast<int64_t>(stats.compilations));
        result["materialsForEditing"] =
            VtValue(static_cast<int64_t>(_impl->materialService->PromotedMaterials().size()));
        result["materialRefolds"] = VtValue(static_cast<int64_t>(_impl->materialRefolds));
        result["materialFoldedCompilations"] = VtValue(static_cast<int64_t>(stats.foldedCompilations));
        result["materialNativeJits"] = VtValue(static_cast<int64_t>(stats.nativeJits));
        result["materialSdkTranslationCalls"] = VtValue(static_cast<int64_t>(_impl->materialWorkTotals.sdkTranslationCalls));
        result["materialProgramCacheHits"] = VtValue(static_cast<int64_t>(_impl->materialWorkTotals.programCacheHits));
        result["materialBindingCreations"] = VtValue(static_cast<int64_t>(_impl->materialWorkTotals.bindingCreations));
        result["materialFallbackTranslations"] = VtValue(static_cast<int64_t>(_impl->materialWorkTotals.fallbackTranslations));
        result["materialProgramWaitSeconds"] = VtValue(_impl->materialWorkTotals.programWaitSeconds);
        result["materialFailures"] = VtValue(static_cast<int64_t>(stats.failures));
        result["sdkTextureFallbacks"] = VtValue(static_cast<int64_t>(
            stats.sdkTextureFallbacks));
        result["customTextureTargets"] = VtValue(static_cast<int64_t>(
            stats.customTextureTargets));
        result["materialConversionSeconds"] = VtValue(stats.conversionSeconds);
        result["materialCompilationSeconds"] = VtValue(stats.compilationSeconds);
        result["materialXGenerationSeconds"] = VtValue(stats.generationSeconds);
        result["materialXPersistentGenerationCacheHits"] =
            VtValue(static_cast<int64_t>(stats.persistentGenerationCacheHits));
        result["materialClassCompilationSeconds"] = VtValue(
            stats.classCompilationSeconds);
        result["materialNativeJitSeconds"] = VtValue(stats.nativeJitSeconds);
        result["materialResourceReadBytesCumulative"] = VtValue(static_cast<int64_t>(_impl->materialWorkTotals.textureBytes));
        result["materialResourceBytes"] = VtValue(static_cast<int64_t>(stats.textureBytes));
        result["materialCacheAccountedBytes"] = VtValue(static_cast<int64_t>(
            stats.cacheAccountedBytes));
        result["materialUnusedCacheBytes"] = VtValue(static_cast<int64_t>(
            stats.unusedCacheBytes));
        result["materialCacheEvictions"] = VtValue(static_cast<int64_t>(
            stats.cacheEvictions));
        result["materialPreparationPeakReservedBytes"] = VtValue(
            static_cast<int64_t>(stats.preparationPeakReservedBytes));
        result["materialResourceReadSeconds"] = VtValue(stats.resourceReadSeconds);
        result["materialBatchWallSeconds"] = VtValue(stats.batchWallSeconds);
        result["materialWorkerCpuSeconds"] = VtValue(stats.workerCpuSeconds);
        result["materialPrewarmSeconds"] = VtValue(stats.prewarmSeconds);
        result["materialPrewarmWaitSeconds"] = VtValue(stats.prewarmWaitSeconds);
    }
    return result;
}

} // namespace prism::hydra
