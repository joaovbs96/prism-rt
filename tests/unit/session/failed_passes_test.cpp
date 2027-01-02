// A failed GPU pass is never a sample: the shared pass code of the GPU devices
// (GpuRenderDevice) on a device without a GPU, in a progressive session. Every
// device call of a pass fails once, with the GPU still in use and lost, with
// and without a stop during the failure. Also the CPU preview's handover to it,
// and the textures of a camera at rest, loaded before its first pass.
//   prism_failed_passes_test
#include "device/gpu/gpu_device.h"
#include "renderer/renderer_context.h"
#include "scene/scene_internal.h"
#include "scene/scene_manager.h"
#include "session/progressive_engine.h"
#include "session/progressive_target.h"
#include "session/session_internal.h"

#include <prism/renderer.h>
#include <prism/session.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <thread>
#include <utility>

namespace {

using namespace prism::device;

constexpr ViewTextures kInteractive = ViewTextures::Interactive;

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

// Every GPU sample is 1 and every sample of the CPU device it falls back to 2.
class FakeGpu : public gpu::GpuRenderDevice {
public:
    using GpuRenderDevice::SetView;
    int failAt = 0;        // the call that fails (1 the first of the render; 0: none)
    int calls = 0;
    bool losesGpu = false; // that failure loses the GPU
    int prepareFailsAt = 0, prepares = 0;
    bool plansTextures = false; // the textures depend on the view
    bool texturesFit = false;   // ... unless all fit whole, and it is no final image's
    SceneManager const* fitting = nullptr; // ... or those of this scene do
    int loads = 0, passesAtLoad = 0;
    std::vector<float> loadedAt; // the camera's x of each load
    std::function<void()> atFailure, atPrepare, atInfo, atLoad;
    int stoppedLoads = 0;
    int ownPrepares = 0; // as the devices' Prepare, which does more than the shared one
    void Prepare(SceneManager& scene) override
    {
        GpuRenderDevice::Prepare(scene);
        ++ownPrepares;
    }
    bool stopAsked() const { return m_textureView.StopRequested(); } // while it loads

    FakeGpu()
    {
        m_data.causticPass = true;  // a pass with every kind of call
        m_data.causticAliasCount = 1;
    }
    DeviceInfo Info() const override
    {
        if (atInfo) atInfo();
        return {DeviceKind::Vulkan, "fake"};
    }
    void RenderPass(SceneManager& scene, PassRequest const& request) override
    {
        m_restartAccumulation.store(false);
        if (m_onCpu) {
            const size_t pixels = size_t(request.width) * request.height;
            std::fill_n(request.colors, pixels, Color3(2.0f));
            std::fill_n(request.coverage, pixels, 1.0f);
            return;
        }
        GpuRenderDevice::RenderPass(scene, request);
        if (m_lost) m_restartAccumulation.store(true);
    }

protected:
    bool Unusable() const override { return m_lost; }
    bool PrepareScene(SceneManager& scene, std::string* error) override
    {
        if (atPrepare) atPrepare();
        if (plansTextures && (m_textureView.pending || m_textureView.state != scene.state || bound != &scene)) {
            ++loads;
            passesAtLoad = calls / 8;
            loadedAt.push_back(m_textureView.camera ? m_textureView.camera->positions[0].x() : -1.0f);
            if (atLoad) atLoad();
            if (m_textureView.StopRequested()) {
                ++stoppedLoads;
                m_textureView.Stopped(scene);
            } else {
                auto const& camera = m_textureView.camera;
                m_textureView.Loaded(scene, camera && (!texturesFit || camera->textures == ViewTextures::Final) &&
                                                fitting != &scene);
            }
        }
        bound = &scene;
        if (++prepares != prepareFailsAt) return true;
        *error = "fake preparation failure";
        m_onCpu = true;
        return false;
    }
    gpu::GpuSceneData const& Data() const override { return m_data; }
    uint32_t MdlTextureCount() const override { return 0; }
    void* RenderBuffer(int slot, size_t bytes) override
    {
        auto& view = m_views[slot];
        if (view.size() < bytes) view.resize(bytes);
        return view.data();
    }
    // The random states live on the device: the view is a copy.
    bool DownloadRenderBuffer(int slot, std::vector<gpu::ByteRange> const& ranges, std::string* error) override
    {
        if (!Call(error)) return false;
        for (auto const& range : ranges)
            std::memcpy(m_views[slot].data() + range.offset, Memory(slot).data() + range.offset, range.bytes);
        return true;
    }
    bool UploadRenderBuffer(int slot, std::vector<gpu::ByteRange> const& ranges, std::string* error) override
    {
        if (!Call(error)) return false;
        for (auto const& range : ranges)
            std::memcpy(Memory(slot).data() + range.offset, m_views[slot].data() + range.offset, range.bytes);
        return true;
    }
    bool PrepareLightAovs(std::string*) override { return true; }
    bool Dispatch(GpuFrame const&, uint32_t, double*, std::string* error) override { return Call(error); }
    bool BeginChunks(size_t, std::string* error) override { return Call(error); }
    // The random state of a pixel counts its samples; a pass that traces
    // another sample than its state says gives 100.
    bool SubmitChunk(GpuFrame const& frame, uint32_t const* list, uint32_t count, size_t,
                     std::string* error) override
    {
        if (!Call(error)) return false;
        auto* states = reinterpret_cast<uint32_t*>(Memory(kSlotRng).data());
        auto* output = reinterpret_cast<float*>(m_views[kSlotOutput].data());
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t& state = states[list[i]];
            if (frame.settings.z & kFrameSeedRng) state = 0;
            std::fill_n(output + 4 * list[i], 4, state == frame.counts.z ? 1.0f : 100.0f);
            ++state;
        }
        return true;
    }
    bool WaitChunk(double*, std::string* error) override { return Call(error); }
    const char* LogPrefix() const override { return "fake: "; }

private:
    std::vector<uint8_t>& Memory(int slot)
    {
        auto& memory = m_memory[slot];
        if (memory.size() < m_views[slot].size()) memory.resize(m_views[slot].size());
        return memory;
    }
    bool Call(std::string* error)
    {
        if (++calls != failAt) return true;
        *error = "fake failure";
        m_onCpu = m_lost = losesGpu;
        if (atFailure) atFailure();
        return false;
    }

    gpu::GpuSceneData m_data;
    SceneManager const* bound = nullptr; // the scene prepared last
    std::map<int, std::vector<uint8_t>> m_views, m_memory;
    bool m_lost = false, m_onCpu = false;
};

constexpr int kSamples = 4;
// Of a pass: the random states and the caustic film up, the caustic kernel,
// its film down, the chunks' begin, submit and wait, the random states down.
constexpr int kCallsPerPass = 8;

prism::Session createSession(prism::Scene const& scene, std::unique_ptr<FakeGpu>& device, bool cpuPreview = false)
{
    prism::SessionOptions options;
    options.width = options.height = 8;
    options.cameraDesc = prism::CameraDesc();
    options.settings.samples = kSamples;
    options.settings.adaptiveThreshold = 0.0f;
    options.progressive.previewEnabled = false;
    options.progressive.gpuPreparationPreview = cpuPreview;
    auto context = prism::detail::SceneAccess::context(scene).shared_from_this();
    return prism::detail::SessionAccess::createWithDevice(context, scene, options,
                                                          [&](std::string*) { return std::move(device); });
}

// The image's value; -1 when it is not the same everywhere.
float value(prism::Session const& session)
{
    const prism::Image image = session.aov(prism::Aov::Color);
    if (image.empty()) return -1.0f;
    for (size_t i = 0; i < image.valueCount(); i += 4)
        for (size_t c = 0; c < 3; ++c)
            if (image.floats()[i + c] != image.floats()[0]) return -1.0f;
    return image.floats()[0];
}

std::string finish(prism::Session const& session)
{
    try {
        session.wait(60.0);
        return {};
    } catch (std::exception const& error) {
        return error.what();
    }
}

void failedCall(prism::Scene const& scene, int sample, int call, bool losesGpu, bool stopped)
{
    const std::string what = "sample " + std::to_string(sample) + ", call " + std::to_string(call) +
                             (losesGpu ? ", GPU lost" : "") + (stopped ? ", stopped" : "") + ": ";
    auto device = std::make_unique<FakeGpu>();
    FakeGpu& fake = *device;
    fake.failAt = sample * kCallsPerPass + call;
    fake.losesGpu = losesGpu;
    prism::Session session = createSession(scene, device);
    if (stopped) fake.atFailure = [&] { session.pause(); };
    session.start();
    if (stopped) {
        for (int i = 0; i < 6000 && session.status().state == prism::SessionState::Running; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const prism::SessionStatus status = session.status();
        check(status.state == prism::SessionState::Paused, what + "the stop is no error");
        check(status.samples == uint64_t(losesGpu ? 0 : sample), what + "samples after the stop");
        session.resume();
    }
    const std::string error = finish(session);
    const prism::SessionStatus status = session.status();
    if (!losesGpu && !stopped) {
        check(error.find("fake failure") != std::string::npos, what + "an error (\"" + error + "\")");
        check(status.state == prism::SessionState::Failed && status.samples == uint64_t(sample),
              what + "the failed pass is no sample");
        return;
    }
    check(error.empty() && status.state == prism::SessionState::Converged && status.samples == kSamples,
          what + "converges (\"" + error + "\")");
    check(value(session) == (losesGpu ? 2.0f : 1.0f), what + "the image is one device's (" +
          std::to_string(value(session)) + ")");
}

void failedPreparation(prism::Scene const& scene)
{
    auto device = std::make_unique<FakeGpu>();
    device->prepareFailsAt = 4;  // the session's, then one per pass
    prism::Session session = createSession(scene, device);
    session.start();
    check(finish(session).empty() && value(session) == 2.0f, "a scene that fails in a pass renders on the CPU");
}

// A device that plans its textures from the camera loads them once per view at
// rest, before the view's first sample, and none for a view it is prepared for.
void viewTextures(prism::Scene& scene)
{
    auto device = std::make_unique<FakeGpu>();
    FakeGpu& fake = *device;
    fake.plansTextures = true;
    prism::Session session = createSession(scene, device);
    session.start();
    check(finish(session).empty() && value(session) == 1.0f, "a render with planned textures");
    check(fake.loads == 1 && fake.passesAtLoad == 0, "one load for the first view: " + std::to_string(fake.loads));

    session.restart();
    check(finish(session).empty() && fake.loads == 1, "the same view loads nothing: " + std::to_string(fake.loads));

    auto moveCamera = [&](double x) {
        prism::CameraDesc camera;
        prism::Matrix4d toWorld;
        toWorld[3][0] = x;
        camera.cameraToWorld = prism::Constant(toWorld);
        session.setCamera(camera);
    };
    const int before = fake.calls;
    moveCamera(1.0);
    check(finish(session).empty() && value(session) == 1.0f && fake.loads == 2 &&
              fake.passesAtLoad == before / kCallsPerPass,
          "another view loads once, before its first pass: " + std::to_string(fake.loads));

    // A stop does not wait for the load, and the load is not repeated.
    std::atomic<bool> loading{false}, release{false};
    fake.atLoad = [&] {
        loading = true;
        for (int i = 0; i < 6000 && !release; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    };
    moveCamera(2.0);
    for (int i = 0; i < 6000 && !loading; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    session.pause();
    for (int i = 0; i < 6000 && session.status().state == prism::SessionState::Running; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    check(!release && session.status().state == prism::SessionState::Paused, "a stop during the load");
    release = true;
    session.resume();
    check(finish(session).empty() && value(session) == 1.0f && fake.loads == 4 && fake.stoppedLoads == 1 &&
              fake.loadedAt.back() == 2.0f,
          "the stop ends the load, and the view renders after the rest of it: " + std::to_string(fake.loads));

    // Whether the device is ready for a view is not waited for while it loads.
    fake.atLoad = [&] {
        std::thread([&] {
            check(!fake.ViewPrepared(prism::detail::SceneAccess::committed(scene), {}, 8, 8, kInteractive), "a device in use");
        }).join();
    };
    moveCamera(3.0);
    check(finish(session).empty() && fake.loads == 5 && fake.stoppedLoads == 1, "a view asked for during a load");
    fake.atLoad = nullptr;
}

// A view whose textures cannot be loaded renders on the CPU, without an error.
void failedViewTextures(prism::Scene& scene)
{
    auto device = std::make_unique<FakeGpu>();
    FakeGpu& fake = *device;
    fake.plansTextures = true;
    prism::Session session = createSession(scene, device);
    session.start();
    check(finish(session).empty() && value(session) == 1.0f, "a render before a failed load");
    fake.atLoad = [&] { fake.prepareFailsAt = fake.prepares + 1; };
    prism::CameraDesc camera;
    prism::Matrix4d toWorld;
    toWorld[3][0] = 1.0;
    camera.cameraToWorld = prism::Constant(toWorld);
    session.setCamera(camera);
    check(finish(session).empty() && value(session) == 2.0f && fake.loads == 2,
          "a view whose textures fail to load renders on the CPU");
}

// A view belongs to its scene, also when neither has a state of its own.
void sceneOfView(prism::Scene& scene, prism::Scene& other)
{
    SceneManager& first = prism::detail::SceneAccess::committed(scene);
    SceneManager& second = prism::detail::SceneAccess::committed(other);
    const uint64_t states[2] = {std::exchange(first.state, 0), std::exchange(second.state, 0)};
    FakeGpu fake;
    fake.plansTextures = true;
    const prism::CameraRayParameters camera;
    fake.PrepareView(first, camera, 8, 8, kInteractive);
    check(fake.ViewPrepared(first, camera, 8, 8, kInteractive), "a prepared view");
    check(!fake.ViewPrepared(first, camera, 8, 8, ViewTextures::Repeatable), "... whose levels may depend on earlier views");
    check(!fake.ViewPrepared(second, camera, 8, 8, kInteractive), "the same view of another scene");
    FakeGpu whole;
    whole.plansTextures = whole.texturesFit = true;
    whole.PrepareView(first, camera, 8, 8, kInteractive);
    whole.SetView(second, camera, 8, 8, kInteractive);
    check(!whole.ViewPrepared(second, camera, 8, 8, kInteractive), "a scene set after one of whole textures, not loaded yet");
    first.state = states[0];
    second.state = states[1];
}

// Two sessions share a device, one with a scene whose textures all fit: what is
// ready for one is not for the other, and a pass or a preview renders with the levels
// of its own camera whatever the other session prepared last.
void sharedDevice(prism::Scene& scene, prism::Scene& other)
{
    SceneManager& planned = prism::detail::SceneAccess::committed(scene);
    SceneManager& whole = prism::detail::SceneAccess::committed(other);
    FakeGpu fake;
    fake.plansTextures = true;
    fake.fitting = &whole;
    auto at = [](double x) {
        prism::CameraRayParameters camera;
        camera.cameraToWorld[3][0] = x;
        return camera;
    };
    auto prepare = [&](SceneManager& manager, double x) { fake.PrepareView(manager, at(x), 8, 8, kInteractive); };
    auto pass = [&](SceneManager& manager, double x) {
        PassRequest request;
        request.camera = at(x);
        request.width = request.height = 8;
        std::vector<uint32_t> states(64);
        std::vector<Color3> colors(64);
        std::vector<float> coverage(64);
        request.rngStates = states.data();
        request.colors = colors.data();
        request.coverage = coverage.data();
        fake.GpuRenderDevice::RenderPass(manager, request);
    };
    prepare(planned, 1.0);
    prepare(whole, 2.0);
    check(fake.ViewPrepared(whole, at(3.0), 8, 8, kInteractive), "whole textures of the scene prepared last");
    check(!fake.ViewPrepared(planned, at(1.0), 8, 8, kInteractive), "a scene prepared before another session's");
    fake.loadedAt.clear();
    pass(planned, 1.0);
    check(fake.loadedAt == std::vector<float>{1.0f}, "a pass after another session's scene");
    pass(planned, 1.0);
    check(fake.loadedAt.size() == 1, "the next pass loads nothing");
    fake.PrepareView(planned, at(4.0), 8, 8, kInteractive); // the other session shows the same scene
    pass(planned, 1.0);
    check(fake.loadedAt == std::vector<float>{1.0f, 4.0f, 1.0f}, "a pass after another session's view of its scene");
    prepare(whole, 2.0);
    fake.loadedAt.clear();
    PreviewRequest preview;
    preview.camera = at(5.0);
    preview.width = preview.height = preview.previewWidth = preview.previewHeight = 8;
    preview.writePixel = [](unsigned, unsigned, Color3 const&, float, RayHit const*) {};
    fake.GpuRenderDevice::RenderPreview(planned, preview);
    check(fake.loadedAt == std::vector<float>{5.0f}, "a preview after another session's scene");
    preview.camera = at(6.0);
    fake.GpuRenderDevice::RenderPreview(planned, preview);
    check(fake.loadedAt.size() == 1, "a moving camera's previews read what is loaded");
}

// A load that a stop ended leaves textures of two views: previews use them, and
// whatever needs the view's loads the rest.
void stoppedView(prism::Scene& scene)
{
    SceneManager& manager = prism::detail::SceneAccess::committed(scene);
    FakeGpu fake;
    fake.plansTextures = true;
    const prism::CameraRayParameters camera;
    auto stopped = [&] { fake.PrepareView(manager, camera, 8, 8, kInteractive, [] { return true; }); };
    stopped();
    check(fake.stoppedLoads == 1 && !fake.ViewPrepared(manager, camera, 8, 8, kInteractive), "a stopped view is not prepared");
    check(!fake.stopAsked(), "a stop ends with its call");
    check(fake.ownPrepares == 1, "preparing a view takes the device's own steps");
    PreviewRequest preview;
    preview.camera = camera;
    preview.width = preview.height = preview.previewWidth = preview.previewHeight = 8;
    preview.writePixel = [](unsigned, unsigned, Color3 const&, float, RayHit const*) {};
    fake.GpuRenderDevice::RenderPreview(manager, preview);
    check(fake.loads == 1, "a preview loads nothing after a stop");
    fake.PrepareView(manager, camera, 8, 8, kInteractive);
    check(fake.loads == 2 && fake.ViewPrepared(manager, camera, 8, 8, kInteractive), "the same view loads the rest");
    fake.PrepareView(manager, camera, 8, 8, kInteractive);
    check(fake.loads == 2, "... once");
    prism::CameraRayParameters moved;
    moved.cameraToWorld[3][0] = 1.0;
    fake.PrepareView(manager, moved, 8, 8, kInteractive, [] { return true; });
    PassRequest request;
    request.camera = moved;
    request.width = request.height = 8;
    std::vector<uint32_t> states(64);
    std::vector<Color3> colors(64);
    std::vector<float> coverage(64);
    request.rngStates = states.data();
    request.colors = colors.data();
    request.coverage = coverage.data();
    fake.GpuRenderDevice::RenderPass(manager, request);
    check(fake.loads == 4 && fake.stoppedLoads == 2 && fake.ViewPrepared(manager, moved, 8, 8, kInteractive),
          "a pass loads the rest of its view: " + std::to_string(fake.loads));
}

// A new camera makes the device load nothing while all textures fit, nor choose again.
void fittingTextures(prism::Scene& scene)
{
    SceneManager& manager = prism::detail::SceneAccess::committed(scene);
    for (const bool fit : {true, false}) {
        FakeGpu fake;
        fake.plansTextures = true;
        fake.texturesFit = fit;
        prism::CameraRayParameters camera;
        for (double x : {0.0, 1.0, 2.0}) {
            camera.cameraToWorld[3][0] = x;
            fake.PrepareView(manager, camera, 8, 8, kInteractive);
            check(fake.ViewPrepared(manager, camera, 8, 8, kInteractive), "a prepared view of whole textures");
        }
        check(fake.loads == (fit ? 1 : 3), "loads for three cameras: " + std::to_string(fake.loads));
    }
    // Prepared without a camera, large textures may be halved: the first one counts.
    FakeGpu fake;
    fake.plansTextures = fake.texturesFit = true;
    fake.Prepare(manager);
    fake.PrepareView(manager, {}, 8, 8, kInteractive);
    check(fake.loads == 2, "the first camera chooses: " + std::to_string(fake.loads));

    // A final image may need less than whole textures: it chooses for itself, once.
    check(!fake.ViewPrepared(manager, {}, 8, 8, ViewTextures::Final), "whole textures do not prepare a final image");
    for (int i = 0; i < 2; ++i) fake.PrepareView(manager, {}, 8, 8, ViewTextures::Final);
    check(fake.loads == 3 && fake.ViewPrepared(manager, {}, 8, 8, ViewTextures::Final),
          "a final image chooses once: " + std::to_string(fake.loads));
    prism::CameraRayParameters moved;
    moved.cameraToWorld[3][0] = 1.0;
    fake.PrepareView(manager, moved, 8, 8, ViewTextures::Final);
    fake.PrepareView(manager, moved, 8, 8, kInteractive);
    check(fake.loads == 5, "a viewport after a final image loads the rest: " + std::to_string(fake.loads));
}

// prepare() loads what start() shows; a viewport whose textures fit reads them whole.
void preparedSession(prism::Scene& scene)
{
    auto device = std::make_unique<FakeGpu>();
    FakeGpu& fake = *device;
    fake.plansTextures = fake.texturesFit = true;
    prism::Session session = createSession(scene, device);
    session.prepare();
    session.start();
    check(finish(session).empty() && fake.loads == 1, "loads of prepare() and start(): " + std::to_string(fake.loads));
}

// A front end's outputs that nobody looks at.
struct NoTarget final : prism::session::ProgressiveTarget {
    using Frame = prism::session::Frame;
    bool StopRequested() const override { return false; }
    bool PauseRequested() const override { return false; }
    Frame CurrentFrame(bool, std::shared_ptr<RenderDevice> const&) override { return {}; }
    void FramePublished(Frame const&) override {}
    int RefinementDelay(std::chrono::steady_clock::time_point&) override { return 0; }
    void WarnUnsupported(size_t) override {}
    void BeginFrame(size_t, bool) override {}
    void WriteFloat(size_t, unsigned, unsigned, const float*, size_t, bool) override {}
    void WriteInt(size_t, unsigned, unsigned, const int*, size_t) override {}
    void KeepAccumulated(size_t, unsigned, unsigned) override {}
    void Publish(size_t, Frame const&) override {}
    void SetConverged(size_t, bool) override {}
    uint64_t PublishedBytes(size_t) const override { return 0; }
    void PublishPreviewFloat(size_t, unsigned, unsigned, std::vector<float> const&, size_t, Frame const&, bool) override {}
    void PublishPreviewInt(size_t, unsigned, unsigned, std::vector<int> const&, size_t, Frame const&) override {}
    void PublishDenoised(size_t, std::vector<float> const&, unsigned, unsigned, Frame const&) override {}
    void PresentDenoisedColor(std::vector<float> const&, unsigned, unsigned, Frame const&) override {}
    void ResolvePrimary(size_t, prism::output::AovKind, RayHit const&, float*, int*) const override {}
};

// The frames of a front end's offline render whose scene and camera both change load
// the textures of their own view, once each.
void offlineFrames(prism::Scene& scene)
{
    namespace session = prism::session;
    SceneManager& manager = prism::detail::SceneAccess::committed(scene);
    auto device = std::make_shared<FakeGpu>();
    device->plansTextures = true;
    NoTarget target;
    session::ProgressiveRun run;
    run.device = device;
    run.scene = std::shared_ptr<SceneManager>(&manager, [](SceneManager*) {});
    run.outputs = {{prism::output::AovKind::Color, true}};
    run.settings.samples = 1;
    run.settings.adaptiveThreshold = 0.0f;
    run.settings.previewEnabled = false;
    run.settings.gpuPreparationPreview = false;
    run.settings.textureStreamingPrepass = true;
    run.view.width = run.view.height = 8;
    run.view.textures = ViewTextures::Final;
    const uint64_t state = manager.state;
    session::ProgressiveEngine engine(prism::detail::SceneAccess::context(scene).shared_from_this());
    for (int frame = 1; frame <= 3; ++frame) {
        manager.state = state + frame;
        run.generation = frame;
        run.view.rays.cameraToWorld[3][0] = frame;
        engine.samples = 0;
        engine.NoteScene(*device, manager, run.generation);
        check(engine.Run(run, target) == session::ProgressiveEngine::Outcome::Finished, "an offline frame");
    }
    manager.state = state;
    std::string loads;
    for (float x : device->loadedAt) loads += " " + std::to_string(int(x));
    check(loads == " 1 2 3", "offline frames load once each, for their own view:" + loads);
}

// Textures that fit whole serve every view. An edit after which they no longer
// fit loads those of the view that rendered last, not of the first one.
void editedTextures(prism::Scene& scene)
{
    auto device = std::make_unique<FakeGpu>();
    FakeGpu& fake = *device;
    fake.plansTextures = fake.texturesFit = true;
    prism::Session session = createSession(scene, device);
    session.start();
    check(finish(session).empty() && fake.loads == 1, "a render with whole textures");
    prism::CameraDesc camera;
    prism::Matrix4d toWorld;
    toWorld[3][0] = 5.0;
    camera.cameraToWorld = prism::Constant(toWorld);
    session.setCamera(camera);
    check(finish(session).empty() && fake.loads == 1, "whole textures serve another view");

    fake.texturesFit = false;
    fake.loadedAt.clear();
    prism::EnvironmentDesc environment;
    environment.kind = prism::EnvironmentDesc::Kind::Constant;
    scene.addEnvironment(environment);
    scene.commit();
    session.restart();
    const std::string error = finish(session);
    check(error.empty() && fake.loadedAt == std::vector<float>{5.0f},
          "an edited scene loads once, for the last view: " + std::to_string(fake.loadedAt.size()) + " loads, x " +
          std::to_string(fake.loadedAt.empty() ? -1.0f : fake.loadedAt[0]));
}

void SetEnvironment(const char* name, const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

// Whoever waits for the handover's count reads the device next. Info() is
// asked for the device's name while the statistics still show the preview.
void previewHandover(prism::Scene const& scene)
{
    SetEnvironment("PRISM_GPU_PREPARATION_PREVIEW_DELAY_MS", "0");
    SetEnvironment("PRISM_TEST_GPU_PREVIEW_MAX_SAMPLES", "1");
    std::atomic<int> asked{0}, countedEarly{0};
    auto device = std::make_unique<FakeGpu>();
    FakeGpu& fake = *device;
    prism::Session session = createSession(scene, device, true);
    auto shownDevice = [&] { return prism::detail::SceneAccess::context(scene).progress().Read().device; };
    auto previewing = [&] { return shownDevice().find("preview") != std::string::npos; };
    auto handovers = [&] { return prism::detail::SessionAccess::counters(session).gpuPreviewHandovers; };
    fake.atPrepare = [&] {
        for (int i = 0; i < 6000 && !handovers() && !previewing(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
    };
    fake.atInfo = [&] {
        if (!previewing()) return;
        ++asked;
        if (handovers()) ++countedEarly;
    };
    session.start();
    const std::string error = finish(session);
    check(error.empty() && handovers() == 1 && shownDevice() == "vulkan: fake",
          "the preview hands over (\"" + error + "\", " + shownDevice() + ")");
    check(asked > 0 && countedEarly == 0, "the handover counts once the device shows (asked " +
          std::to_string(asked) + ", early " + std::to_string(countedEarly) + ")");
}

// A session that ends does not wait for the rest of a load, also when a preview
// covers it, so that no wait of the render has asked for the stop.
void endedSession(prism::Scene const& scene)
{
    SetEnvironment("PRISM_GPU_PREPARATION_PREVIEW_DELAY_MS", "0");
    std::atomic<bool> loading{false}, asked{false};
    auto device = std::make_unique<FakeGpu>();
    FakeGpu& fake = *device;
    fake.plansTextures = true;
    fake.atLoad = [&] {
        loading = true;
        for (int i = 0; i < 4000 && !asked; ++i) {
            asked = fake.stopAsked();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    };
    {
        prism::Session session = createSession(scene, device, true);
        session.start();
        for (int i = 0; i < 6000 && !loading; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        check(loading && !asked, "the session loads the textures");
    }
    check(asked, "the end of a session stops the load");
}

} // namespace

int main()
{
    try {
        prism::RendererOptions options;
        options.color.workingSpace = "lin_rec709";
        prism::Renderer renderer(options);
        prism::Scene scene = renderer.createScene();
        prism::EnvironmentDesc environment;
        environment.kind = prism::EnvironmentDesc::Kind::Constant;
        scene.addEnvironment(environment);
        scene.commit();

        auto device = std::make_unique<FakeGpu>();
        FakeGpu& fake = *device;
        prism::Session session = createSession(scene, device);
        session.start();
        check(finish(session).empty() && value(session) == 1.0f, "a render without a failure");
        check(fake.calls == kSamples * kCallsPerPass, "calls: " + std::to_string(fake.calls));

        for (int sample : {0, 2})
            for (int call = 1; call <= kCallsPerPass; ++call)
                for (bool losesGpu : {false, true})
                    for (bool stopped : {false, true}) failedCall(scene, sample, call, losesGpu, stopped);
        failedPreparation(scene);
        viewTextures(scene);
        failedViewTextures(scene);
        editedTextures(scene);
        fittingTextures(scene);
        preparedSession(scene);
        offlineFrames(scene);
        prism::Scene other = renderer.createScene();
        other.commit();
        sceneOfView(scene, other);
        stoppedView(scene);
        sharedDevice(scene, other);
        previewHandover(scene);
        endedSession(scene);
    } catch (std::exception const& error) {
        std::cerr << "FAILED: unexpected exception: " << error.what() << '\n';
        return 1;
    }
    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "failed pass tests passed\n";
    return 0;
}
