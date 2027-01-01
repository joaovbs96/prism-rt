#pragma once

// Render-loop logic shared by the GPU devices (Metal, Vulkan): request
// handling, tiling into dispatches, RNG and output transfer, and the CPU
// geometric outputs. A device implements scene preparation, host-visible
// per-render buffers and kernel dispatch on its graphics API.

#include "device/device.h"
#include "buffer_limits.h"
#include "dispatch_parts.h"
#include "gpu_scene.h"
#include "texture_plan.h"

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace prism::motion {
struct Layer;
}

namespace prism::device::gpu {

// Bytes of a render buffer (GpuRenderDevice::DownloadRenderBuffer).
class ScenePlan;

struct ByteRange {
    size_t offset = 0, bytes = 0;
};

class PRISM_INTERNAL_API GpuRenderDevice : public RenderDevice {
public:
    std::vector<float> RenderImage(SceneManager& scene, ImageRequest const& request) override;
    void RenderPass(SceneManager& scene, PassRequest const& request) override;
    bool RenderPreview(SceneManager& scene, PreviewRequest const& request) override;
    bool TakeAccumulationRestart() override { return m_restartAccumulation.exchange(false); }
    // Picking uses the CPU scene, which is exact and needs no GPU round trip.
    RTCRayHit Intersect(SceneManager& scene, prism::PathRay const& ray) override;
    void Prepare(SceneManager& scene) override;
    void PrepareView(SceneManager& scene, prism::CameraRayParameters const& camera, unsigned width,
                     unsigned height) override;
    bool ViewPrepared(SceneManager& scene, prism::CameraRayParameters const& camera, unsigned width,
                      unsigned height) override;
    bool SettleTextures(SceneManager& scene, PassRequest const& request) override;

protected:
    // The view whose textures the device holds or is to load. PrepareScene serves
    // it: for a new scene, and for a prepared one while `pending`, it chooses the
    // levels (ChooseTextureLevels), loads what is missing and says so (Loaded). A
    // device's RenderImage sets the request's view before it prepares the scene.
    struct TextureView {
        std::optional<PlanCamera> camera; // none: no view was prepared yet
        bool pending = false;
        bool planned = false;             // the levels depend on the camera
        uint64_t state = 0;               // SceneManager::state they were chosen for
        SceneManager const* scene = nullptr; // the view's (its state may be 0: unnamed)
        std::shared_ptr<ScenePlan> plan;  // what the views of one scene share (ChooseTextureLevels)

        // The device holds the levels chosen for the scene at `sceneState`.
        void Loaded(uint64_t sceneState, bool fromCamera)
        {
            pending = false;
            planned = fromCamera;
            state = sceneState;
        }
    };
    TextureView m_textureView; // m_renderMutex held
    void SetView(SceneManager const& scene, prism::CameraRayParameters const& camera, unsigned width, unsigned height);

    // Texture streaming (Vulkan; the defaults stream nothing, as on Metal).
    // BeginWork precedes the dispatches of each pass, image or preview
    // (`mode` kMode*, `sample` its first sample index).
    virtual void BeginWork(uint32_t mode, int sample) { (void)mode; (void)sample; }
    virtual bool StreamsTextures() const { return false; }
    // Waits until the feedback recorded so far is processed and what it asks
    // for is resident; true when residency changed.
    virtual bool SettleResidency() { return false; }
    // Feedback from every pixel (settling) or the usual subset.
    virtual void FullFeedback(bool full) { (void)full; }
    // The dispatch after the next one continues it: it keeps its texture
    // levels, and the feedback of both is processed together.
    virtual void KeepFeedback() {}
    // The accumulation's next pass keeps residency unchanged from there on,
    // if it has sample index `sample` (its first sample, or the sample a CPU
    // preview handed over at); a pass of another index starts a new one.
    virtual void HoldResidency(int sample) { (void)sample; }

    // The GPU takes no more work (lost, or a submission that timed out): the
    // scene renders on the CPU, or the device that was asked for throws.
    virtual bool Unusable() const { return false; }

    // Makes the device's copy of the scene current; data() is valid after.
    virtual bool PrepareScene(SceneManager& scene, std::string* error) = 0;
    // Motion blur (docs/motion_blur.md):
    // places the prepared scene at `time` (time codes from the frame time)
    // of `layer`'s shutter for the next dispatches, or with `layer` null at
    // its static instant (motion blur off: the scene as prepared). Called
    // with no dispatch in flight. Devices without motion blur keep the
    // static instant.
    virtual bool SetInstant(SceneManager& scene, std::shared_ptr<const prism::motion::Layer> const& layer,
                            double time, std::string* error)
    {
        (void)scene;
        (void)layer;
        (void)time;
        (void)error;
        return true;
    }
    virtual GpuSceneData const& Data() const = 0;
    virtual uint32_t MdlTextureCount() const = 0;
    // The host's view of kSlotRng / Output / Accumulation / Pixels, with a
    // buffer of at least `bytes` bound for the next dispatch.
    // Throws std::runtime_error when the buffer cannot be created.
    // A device may keep kSlotRng and kSlotAccumulation (which the kernel
    // reads and writes every sample) in device memory (Vulkan): the view is
    // then a host copy that the calls below synchronise. Elsewhere (Metal's
    // shared storage) the view is the buffer and they do nothing.
    virtual void* RenderBuffer(int slot, size_t bytes) = 0;
    // After the dispatches so far: the view of `slot` holds the device's
    // bytes in `ranges` (DownloadRenderBuffer), the device holds the view's
    // (UploadRenderBuffer), or the device's are zero (ClearRenderBuffer;
    // offsets and sizes multiples of 4). False, with the reason, when the
    // copy fails (a lost device).
    virtual bool DownloadRenderBuffer(int slot, std::vector<ByteRange> const& ranges, std::string* error)
    {
        // Nothing to copy: the view is the buffer.
        (void)slot;
        (void)ranges;
        (void)error;
        return true;
    }
    virtual bool UploadRenderBuffer(int slot, std::vector<ByteRange> const& ranges, std::string* error)
    {
        (void)slot;
        (void)ranges;
        (void)error;
        return true;
    }
    virtual bool ClearRenderBuffer(int slot, size_t bytes, std::string* error);
    // The largest single render buffer the device can bind and allocate, in
    // bytes; 0 when it has no limit to report.
    virtual uint64_t MaxBufferBytes() const { return 0; }
    // Builds (once per material set) the kernel variant that also writes the
    // light AOVs (PRISM_LIGHT_AOVS); Dispatch runs it for frames with
    // kFrameLightAovs. After PrepareScene.
    virtual bool PrepareLightAovs(std::string* error) = 0;
    // The device takes kFrameGuidesOnly frames: when only the denoising
    // guides are needed, the light AOV variant stores two entries per slot
    // (albedo, normal) instead of four, and DenoiseAccumulation reads that
    // layout (m_accumulationGuidesOnly). Metal does not yet (its denoiser
    // reads the four-entry layout).
    virtual bool GuidesOnlyAovs() const { return false; }
    // The GPU cost profile (Vulkan, PRISM_GPU_COST_PROFILE): RenderImage
    // clears its per-pixel sums before the image's samples and writes them
    // out after. Devices without it (Metal) do nothing.
    virtual void BeginCostProfile(uint32_t pixels) { (void)pixels; }
    virtual void EndCostProfile(unsigned width, unsigned height)
    {
        (void)width;
        (void)height;
    }
    // A preview that stays on the device (PreviewRequest::card): Begin takes its memory (on Vulkan
    // also device memory for the traced colour), Finish makes request.card->picture and waits for
    // it, End binds the render buffer of RenderBuffer again. False with the reason.
    virtual bool BeginCardPreview(PreviewRequest const& request, std::string* error)
    {
        (void)request;
        *error = "the device has no previews of its own";
        return false;
    }
    virtual bool FinishCardPreview(PreviewRequest const& request, std::string* error)
    {
        (void)request;
        (void)error;
        return false;
    }
    virtual void EndCardPreview() {}
    // Whether the running render call was asked to stop; stays true until the call ends.
    bool StopsDispatch()
    {
        if (!m_dispatchStopped && m_stopRequested) m_dispatchStopped = m_stopRequested();
        return m_dispatchStopped;
    }
    // Runs the kernel over `threads` threads and waits for completion. A device
    // that cuts it into several submissions (for volumes) may end it
    // between them, returning false, when StopsDispatch().
    virtual bool Dispatch(GpuFrame const& frame, uint32_t threads, double* gpuSeconds,
                          std::string* error) = 0;
    // Image dispatches without listed pixels may run persistent threads
    // (work.w bit 31; kernel.hlsl renderThreads).
    virtual bool PersistentThreads() const { return false; }
    // Image dispatches may trace several samples of each pixel (work.w; the
    // same sums): where the device supports and finds it faster (Vulkan: the
    // compute kernel). PRISM_GPU_SAMPLE_BATCH=<n> caps the batch (1: one
    // sample per dispatch).
    virtual bool SampleBatches() const { return false; }
    // RenderPass's chunks: SubmitChunk runs the kernel over the `count`
    // pixels of `list` (entry `offset` of the pass's list) and may return
    // before it finishes; WaitChunk waits for the oldest chunk not yet waited
    // for. Up to ChunksInFlight() chunks are submitted ahead, so the device
    // traces one while the host reads the previous one back (chunks write
    // disjoint pixels). BeginChunks precedes a pass's first SubmitChunk, with
    // the most entries its list can have. The defaults run each chunk at
    // submission, one at a time (Metal). What the chunks write to kSlotRng
    // and kSlotAccumulation reaches the view through DownloadRenderBuffer.
    virtual int ChunksInFlight() const { return 1; }
    virtual bool BeginChunks(size_t entries, std::string* error)
    {
        (void)entries;
        (void)error;
        return true;
    }
    virtual bool SubmitChunk(GpuFrame const& frame, uint32_t const* list, uint32_t count, size_t offset,
                             std::string* error);
    virtual bool WaitChunk(double* gpuSeconds, std::string* error);
    virtual const char* LogPrefix() const = 0;
    // Denoises a whole-image render where its accumulation lives
    // (kSlotAccumulation: the colour sums, then the light AOV sums, in the
    // guides-only layout when m_accumulationGuidesOnly; `samples`
    // per pixel) into *request.denoised, and names the denoiser in
    // *request.denoiser. False when the device has no denoiser of its own:
    // RenderImage then denoises the host images (DenoiseRenderedImage).
    virtual bool DenoiseAccumulation(ImageRequest const& request, std::vector<int> const& samples)
    {
        (void)request;
        (void)samples;
        return false;
    }

    std::mutex m_renderMutex; // one render at a time
    // RenderImage's accumulation holds the guides only (GuidesOnlyAovs).
    bool m_accumulationGuidesOnly = false;
    // The default SubmitChunk's GPU time, for WaitChunk.
    double m_chunkSeconds = 0.0;
    // The last RenderPass lost the device, timed out or could not prepare the
    // scene or its shutter instant (TakeAccumulationRestart); the device's
    // RenderPass clears it.
    std::atomic<bool> m_restartAccumulation{false};
    // The running call's stop (StopRequest; null: none), and whether a dispatch ended at it.
    std::function<bool()> m_stopRequested;
    bool m_dispatchStopped = false;
    // Sets the stop for a render call; m_renderMutex held.
    struct StopRequest {
        GpuRenderDevice& device;
        StopRequest(GpuRenderDevice& d, std::function<bool()> requested) : device(d)
        {
            device.m_stopRequested = std::move(requested);
            device.m_dispatchStopped = false;
        }
        ~StopRequest() { device.m_stopRequested = nullptr; }
    };

    // Throws when a buffer of a width x height render exceeds the device's
    // limit (MaxBufferBytes, lowered by PRISM_GPU_MAX_BUFFER_BYTES), before
    // anything is allocated.
    void RequireImageBuffers(unsigned width, unsigned height, std::vector<BufferNeed> const& needs) const;

private:
    // Ends a pass that failed, which is no sample: a GPU still in use could
    // fail it for ever, so this throws. An unusable one logs it, and the
    // device's RenderPass asks for a restart. A stopped pass, whose output
    // the caller discards, is no error.
    void FailPass(PassRequest const& request, std::string const& message) const;

    // The caustic pass (shaders/integrator/caustic.h) on a device whose
    // scene data runs it (GpuSceneData::causticPass): whether a frame uses
    // it (a perspective camera without motion blur, jittered pixel samples,
    // no light AOVs, environment MIS); its settings on `frame` for `paths`
    // light paths per round (the path tracer's weights); and one round:
    // `paths` light paths of sample index `sample` and seed `seed` into the
    // film after the `pixels` random states of kSlotRng. With `color`, the
    // film is cleared first and read back into it (three floats per pixel);
    // without, the device adds the film of the `paths` pixels listed in
    // kSlotPixels to their accumulated sums (kModeImage) and clears it, so
    // the film of the other pixels must be cleared (ClearCausticFilm)
    // whenever the list changes. `sizes`: the parts of its light paths.
    bool CausticFrame(prism::CameraRayParameters const& camera, bool pixelCenters, bool lightAovs) const;
    void CausticSettings(GpuFrame& frame, uint32_t paths) const;
    bool ClearCausticFilm(uint32_t pixels, std::string* error);
    bool TraceCausticRound(GpuFrame const& frame, uint32_t sample, uint32_t paths, uint32_t seed, uint32_t pixels,
                           PartSizes& sizes, std::vector<float>* color, double* gpuSeconds, std::string* error);

    GpuFrame BaseFrame(prism::CameraRayParameters const& camera, unsigned width,
                                   unsigned height) const;
    // A blurring render's pass of sample index `sample` (render seed `seed`)
    // at its instant: the camera and MDL animation time in `frame`, the scene
    // placed there (SetInstant); otherwise the scene at its static instant.
    bool ApplyMotion(SceneManager& scene, prism::CameraRayParameters const& camera, int sample, unsigned seed,
                     GpuFrame& frame, std::string* error);
    // Feedback passes of `frame` over every pixel, then SettleResidency, until
    // residency is stable (at most a few rounds), held for the pass of
    // `holdSample`; m_renderMutex held. An `abandoned` settle stops between
    // rounds and holds nothing; nor does one that fails (false, with the reason).
    bool SettleWithFrame(SceneManager const& scene, GpuFrame const& frame, uint32_t mode, uint32_t pixels,
                         std::string* error, int holdSample = 0, std::function<bool()> const& abandoned = {});
    // The parts of the next dispatches of kernel mode `mode` (dispatch_parts.h):
    // sized from what `frame`'s view cost in that mode before (KeepCost), or
    // for the worst when the view, the size or the scene is another.
    PartSizes NewParts(SceneManager const& scene, GpuFrame const& frame, uint32_t mode,
                       size_t block = PartSizes::kBlock);
    // Every pixel of the view was traced.
    void KeepCost(uint32_t mode, PartSizes const& sizes) { m_viewCosts[mode].seconds = sizes.SampleSeconds(); }
    // A part of `paths` paths took `seconds`.
    void PartTraced(PartSizes& sizes, size_t paths, double seconds);
    // Runs `frame` in parts over the `pixels` pixels of `list` (in
    // kSlotPixels), or a preview's without one, `replicas` threads each: the
    // image is that of one dispatch. `addReplicas` takes the pixels of each
    // replicated part. Ends between parts, returning false, when StopsDispatch().
    bool DispatchParts(GpuFrame frame, uint32_t const* list, size_t pixels, int replicas, PartSizes& sizes,
                       double* gpuSeconds, std::string* error,
                       std::function<void(uint32_t const* part, size_t size)> const& addReplicas = {});
    // Dispatches one part, of `paths` paths.
    bool DispatchPart(GpuFrame const& frame, size_t paths, PartSizes& sizes, double* gpuSeconds, std::string* error);

    // The view that each kernel mode traced last, and the seconds of one path
    // of its every pixel (0: not known).
    struct ViewCost {
        uint64_t state = 0, build = 0; // SceneManager::state, GpuSceneData::build
        GpuFrame view{};
        double seconds = 0.0;
    };
    std::array<ViewCost, 6> m_viewCosts{};
    // The most that a path cost in the parts of this device (PartSizes::ShownCost).
    double m_worstCost = 0.0;
};

bool GpuVerbose();

// Throws `message` for a render that failed with the device's `error`, as the
// prism::Error the error's text names: "device lost" (DeviceLost), "out of
// device memory" (OutOfMemory); else as std::runtime_error.
[[noreturn]] void ThrowRenderFailure(std::string const& message, std::string const& error);

} // namespace prism::device::gpu
