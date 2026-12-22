#pragma once

// The public session's implementation (Session::Impl), its progressive
// films, and the helpers its sources share. Internal to src/session.

#include <prism/renderer.h>
#include <prism/session.h>

#include "bake/surface_points.h"
#include "camera/camera_projection.h"
#include "camera/camera_ray_diagnostics.h"
#include "device/denoiser.h"
#include "device/device.h"
#include "device/device_teardown.h"
#include "output/aov.h"
#include "core/load_profile.h"
#include "material/builtin_materials.h"
#include "material/material_output_values.h"
#include "motion/motion_render.h"
#include "renderer/render_defaults.h"
#include "renderer/renderer_context.h"
#include "scene/scene_manager.h"
#include "scene/scene_internal.h"
#include "texture/texture_service.h"
#include "progressive_engine.h"
#include "session_internal.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <exception>
#include <future>
#include <limits>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace prism {
namespace session_detail {

[[noreturn]] void Throw(ErrorCode code, std::string const& message);
void Check(bool ok, std::string const& message);
output::AovKind KindOf(Aov aov);
bool LightAov(Aov aov);
detail::SceneRenderSettings SceneSettings(RenderSettings const& settings);
void Validate(RenderSettings const& s);

// What both render paths derive from the options: validated, with the
// camera's rays for the data window.
struct ViewSetup {
    Window window;
    CameraDesc camera;
    CameraRayParameters rays;
    bool traced = false, lightAovs = false, denoise = false;
    // The camera's exposure (UsdGeomCamera's exposure attributes) and the
    // settings' stops; applied after the sample clamp, as the delegate does.
    float exposureScale = 1.0f;
};

// `batch`: for render() (a UV layout renders only there).
ViewSetup Setup(SessionOptions const& options, Scene const& scene, bool batch = true);

// Material AOVs (src/material/material_output_values.h): each requested name's plane, and
// per material of the committed revision the declared output each plane
// reads (-1: none). Values come from MaterialOutputs, whatever produces them.
// Built with the scene's render lock held.
class MaterialAovPlanes {
public:
    using Slots = std::pair<MaterialOutputs const*, std::vector<int>>;
    // The last material a row saw and its slots (rows mostly stay on one).
    struct Cursor {
        Material const* material = nullptr;
        Slots const* slots = nullptr;
    };

    MaterialAovPlanes(std::vector<std::string> const& names, Scene const& scene, unsigned width, unsigned height)
    {
        if (names.empty()) return;
        for (std::string const& name : names) m_planes.push_back({name});
        // Names the scene declares for every material count as declared,
        // also where no material has their source (their AOV is 0).
        std::vector<bool> named(m_planes.size(), false);
        for (MaterialOutputDesc const& output : scene.options().materialOutputs)
            for (size_t i = 0; i < m_planes.size(); ++i) named[i] = named[i] || output.name == m_planes[i].name;
        m_table = detail::SceneAccess::committedMaterialOutputs(scene);
        for (auto const& [material, owned] : m_table) {
            MaterialOutputs const* outputs = owned.get();
            if (!outputs || m_slots.count(material)) continue;
            auto const& infos = outputs->infos();
            std::vector<int> slots(m_planes.size(), -1);
            bool any = false;
            for (size_t i = 0; i < m_planes.size(); ++i) {
                Plane& plane = m_planes[i];
                for (size_t k = 0; k < infos.size(); ++k) {
                    if (infos[k].name != plane.name) continue;
                    slots[i] = int(k);
                    any = true;
                    named[i] = true;
                    if (!infos[k].channels) break;  // unresolved: NaN in any shape
                    if (plane.channels && plane.channels != infos[k].channels)
                        Throw(ErrorCode::InvalidArgument, "materials declare the output '" + plane.name +
                                                              "' with different channel counts");
                    if (plane.channels && plane.type != infos[k].type) plane.typeAgreed = false;
                    plane.channels = infos[k].channels;
                    if (plane.typeAgreed) plane.type = infos[k].type;
                    break;
                }
            }
            if (any) m_slots.emplace(material, std::make_pair(outputs, std::move(slots)));
        }
        for (size_t i = 0; i < m_planes.size(); ++i) {
            Plane& plane = m_planes[i];
            Check(named[i], "no material of the scene declares the output '" + plane.name + "'");
            if (!plane.channels) plane.channels = 1;
            if (!plane.typeAgreed) plane.type.clear();
            plane.image = Image(width, height, plane.channels);
            std::fill_n(plane.image.floats(), plane.image.valueCount(), material_outputs::kMissValue);
        }
    }

    bool empty() const { return m_planes.empty(); }

    // The values of every plane at a pixel's primary hit (thread-safe across
    // pixels).
    void evaluate(SceneManager& manager, RayHit const& hit, size_t pixel, Cursor& cursor)
    {
        if (m_slots.empty() || hit.geomid == int(RTC_INVALID_GEOMETRY_ID)) return;
        evaluate(manager.getMaterial(hit), hit, pixel, cursor);
    }

    // The same with the material at the hit given (surface points).
    void evaluate(Material const* material, RayHit const& hit, size_t pixel, Cursor& cursor)
    {
        if (m_slots.empty() || !material) return;
        if (material != cursor.material) {
            auto found = m_slots.find(material);
            cursor.slots = found == m_slots.end() ? nullptr : &found->second;
            cursor.material = material;
        }
        if (!cursor.slots) return;
        MaterialOutputs const& outputs = *cursor.slots->first;
        for (size_t i = 0; i < m_planes.size(); ++i) {
            const int k = cursor.slots->second[i];
            if (k < 0) continue;
            Plane& plane = m_planes[i];
            float* values = plane.image.floats() + pixel * size_t(plane.channels);
            MaterialOutputInfo const& info = outputs.infos()[size_t(k)];
            if (!info.valid || info.channels != plane.channels) {
                std::fill_n(values, plane.channels, material_outputs::kFailedValue);
            } else if (!outputs.evaluate(size_t(k), hit, values)) {
                m_failures.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }

    // Moves the planes into `images` and `types`; returns how many values
    // failed to evaluate.
    size_t take(std::map<std::string, Image>& images, std::map<std::string, std::string>& types)
    {
        for (Plane& plane : m_planes) {
            types[plane.name] = plane.type;
            images[plane.name] = std::move(plane.image);
        }
        return m_failures.load();
    }

private:
    struct Plane {
        std::string name, type;
        unsigned channels = 0;
        bool typeAgreed = true;
        Image image;
    };
    std::vector<Plane> m_planes;
    std::unordered_map<Material const*, Slots> m_slots;
    detail::SceneAccess::MaterialOutputTable m_table;  // keeps the outputs alive
    std::atomic<size_t> m_failures{0};
};

void WarnMaterialAovFailures(RendererContext& context, size_t failures);
ProgressiveOptions const& ValidProgressive(ProgressiveOptions const& p);

} // namespace session_detail

// The progressive render's state (start()); see progressiveLoop.
struct ProgressiveState {
    // A film per output of the accumulation (the engine's outputs): the
    // running sums and the current means, top row first.
    struct Film {
        Aov aov = Aov::Color;
        output::AovKind kind = output::AovKind::Color;
        unsigned components = 0;  // stored (the colour keeps its coverage)
        std::vector<float> sums, working;
        std::vector<uint32_t> counts;
        std::vector<int32_t> ints;
    };
    std::vector<Film> films;
    unsigned width = 0, height = 0;
    // The view of the current accumulation (pick).
    CameraRayParameters rays;
    Matrix4d worldToView, projection;
    detail::CommittedRevision revision;
    bool culling = false;
    bool hasView = false;
    // Published images (under the session's filmMutex); the colour shows
    // the denoised colour once one exists (denoisedColor).
    std::map<Aov, Image> published;
    // The material AOVs of the current accumulation (evaluated once, before
    // its first pass) and their types (under filmMutex).
    std::map<std::string, Image> materialAovs;
    std::map<std::string, std::string> materialAovTypes;
    bool colorDenoised = false;
    session::Frame frame;
};

struct Session::Impl {
    Impl(std::shared_ptr<RendererContext> context, Scene scene, SessionOptions options)
        : context(std::move(context)), scene(std::move(scene)), current(std::move(options))
    {
    }
    ~Impl();

    std::shared_ptr<RendererContext> context;
    Scene scene;
    // A hosted session (detail::SessionAccess::createHosted) renders its
    // front end's scene revisions and has no scene of its own.
    bool hosted = false;
    // The options (under optionsMutex); renders copy them when they start.
    SessionOptions current;
    mutable std::mutex optionsMutex;
    // The device: fixed for a session from createSession; a hosted session's
    // changes with its front end's preference (under deviceMutex, set by its
    // render thread).
    std::shared_ptr<device::RenderDevice> device;
    DeviceInfo info;
    std::string note;
    mutable std::mutex deviceMutex;
    device::DevicePreference devicePreference = device::DevicePreference::Auto;
    // A hosted session's device creation (render thread only): it can take
    // seconds, so the render thread waits on it while polling for a stop and
    // an interrupted creation keeps running for the next call.
    struct CreatedDevice {
        std::shared_ptr<device::RenderDevice> device;
        std::string note;
    };
    std::future<CreatedDevice> deviceCreation;
    // SessionAccess::cancelJobs ran: a device the creation job still delivers
    // is cancelled too before it is dropped.
    std::atomic<bool> jobsCancelled{false};
    device::DevicePreference deviceCreationPreference = device::DevicePreference::Auto;
    // Ends the device creation for a session going away. A creation still
    // running (driver calls such as vkCreateDevice that cannot be stopped:
    // brief, seconds on a busy GPU) ends on a teardown thread, which then
    // cancels and drops its device; the caller does not wait for it.
    void releaseDeviceCreation(bool cancel);
    // The scene, revision and render settings generation the device last saw.
    // Batch renders and progressive runs share it, so a scene is prepared once.
    SceneManager const* preparedScene = nullptr;
    uint64_t preparedRevision = 0;
    uint64_t preparedSettings = ~uint64_t(0);
    std::mutex renderMutex;  // the batch render, and the progressive thread's runs
    std::atomic<bool> cancelRequested{false};

    // ── Progressive rendering (start()): one thread per session, which
    // renders while it is active. The fields below are under `control`.
    std::unique_ptr<session::ProgressiveEngine> engine;
    std::thread thread;
    mutable std::mutex control;
    mutable std::condition_variable controlChanged;
    SessionState state = SessionState::Idle;
    bool active = false;             // started, not cancelled or failed
    bool quit = false;
    bool pauseRequested = false;
    bool restartRequested = false;   // a new accumulation at the next run
    bool cancelProgressive = false;
    int batchRenders = 0;           // render() and prepare() calls running
    ProgressCallback progressCallback;
    std::exception_ptr error;
    std::string errorText;
    uint64_t accumulations = 0;
    uint64_t runningRevision = 0;
    int targetSamples = 0;
    double timeLimitSeconds = 0.0;
    // Set to end the engine's current run at its next check.
    std::atomic<bool> stopRun{false};
    mutable std::mutex filmMutex;
    ProgressiveState film;  // films: the render thread; published, view: filmMutex

    SessionOptions options() const
    {
        std::lock_guard lock(optionsMutex);
        return current;
    }
    SceneManager& sceneForDevice(SessionOptions const& options);
    RenderResult render(ProgressCallback const& progress);
    // Changed options restart a progressive render's accumulation.
    void restartProgressive();
    void progressiveLoop();
    session::ProgressiveEngine::Outcome runProgressive(SessionOptions const& options, bool restart,
                                                      ProgressCallback const& callback);
    SessionStatus statusLocked() const;
    // The current device's material plan counts (zero without a device).
    material::PlanCounts materialPlan() const;
    detail::HostedDevice acquireDevice(device::DevicePreference preference, std::function<bool()> const& stopRequested);
    void checkNotHosted() const
    {
        if (hosted) session_detail::Throw(ErrorCode::InvalidArgument, "a hosted session renders through its front end");
    }
};

} // namespace prism
