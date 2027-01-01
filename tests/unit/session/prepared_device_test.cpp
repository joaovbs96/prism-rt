// Renderer::prepareDevice, what createSession takes of it, and a session's
// preparation in its status. No GPU device is opened: Vulkan is disabled, so
// its creation ends in the fallback.
#include <prism/renderer.h>
#include <prism/session.h>

#include "renderer/renderer_context.h"
#include "scene/varying_emitter_signal.h"
#include "session/prepared_device.h"

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

namespace {
int failures = 0;
void check(bool condition, std::string const& message)
{
    if (condition) return;
    ++failures;
    std::cerr << "FAIL: " << message << '\n';
}

prism::SessionOptions Options(prism::DevicePreference device, bool allowFallback)
{
    prism::SessionOptions options;
    options.device = device;
    options.allowFallback = allowFallback;
    options.width = options.height = 8;
    options.settings.samples = 1;
    return options;
}

void SetEnvironment(const char* name, const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    if (*value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

// The status says so while the device prepares the scene, then no longer.
void TestPreparingStatus(prism::Renderer const& renderer, prism::Scene const& scene, prism::CameraId camera)
{
    prism::SessionOptions options = Options(prism::DevicePreference::Cpu, true);
    options.camera = camera;
    prism::Session session = renderer.createSession(scene, options);
    check(!session.status().preparing, "an idle session is not preparing");
    SetEnvironment("PRISM_TEST_GPU_PREPARATION_DELAY_MS", "500");
    session.start();
    bool preparing = false, sampled = false;
    for (prism::SessionStatus status = session.status(); status.state == prism::SessionState::Running;
         status = session.status()) {
        preparing |= status.preparing;
        sampled |= status.preparing && status.samples > 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    SetEnvironment("PRISM_TEST_GPU_PREPARATION_DELAY_MS", "");
    const prism::SessionStatus status = session.wait(60.0);
    check(preparing && !sampled, "the device's preparation shows in the status");
    check(status.state == prism::SessionState::Converged && !status.preparing, "a converged session is not preparing");
    check(status.elapsedSeconds < 0.5, "the preparation is not render time");
}
} // namespace

int main()
{
    using prism::DevicePreference;
    prism::RendererOptions options = prism::RendererOptions::FromEnvironment();
    options.devices.disableVulkan = true;

    {
        auto context = std::make_shared<prism::RendererContext>(options);
        prism::detail::PreparedDevice prepared;
        check(!prepared.take(DevicePreference::Vulkan), "nothing is prepared at first");
        prepared.prepare(context, DevicePreference::Cpu, {});
        check(!prepared.take(DevicePreference::Cpu), "the CPU device is not prepared");
        prepared.prepare(context, DevicePreference::Vulkan, {});
        prepared.prepare(context, DevicePreference::Vulkan, {});
        check(!prepared.take(DevicePreference::Auto), "another preference takes nothing");
        const auto taken = prepared.take(DevicePreference::Vulkan);
        check(taken && taken->device && !taken->note.empty(), "the prepared device comes with its note");
        check(!prepared.take(DevicePreference::Vulkan), "a prepared device is taken once");
        prepared.prepare(context, DevicePreference::Vulkan, {});
        prepared.prepare(context, DevicePreference::Cpu, {});
        check(!prepared.take(DevicePreference::Vulkan), "another preference replaces the prepared device");
        prepared.prepare(context, DevicePreference::Vulkan, {}); // never taken
        prism::RenderSettings limited;
        limited.textureSizeLimit = 512;
        prepared.prepare(context, DevicePreference::Cpu, limited);
        const auto noted = context->varyingEmitters()->Current().settings;
        check(noted && noted->textureSizeLimit == 512, "the device learns the texture size limit before the scene loads");
    }

    prism::Renderer renderer(options);
    prism::Scene scene = renderer.createScene();
    const prism::CameraId camera = scene.addCamera({});
    scene.commit();
    // Fallbacks and errors are those of a session without a prepared device.
    const std::string note = renderer.createSession(scene, Options(DevicePreference::Vulkan, true)).deviceNote();
    prism::Renderer(renderer).prepareDevice(DevicePreference::Vulkan); // copies share it
    prism::SessionOptions wanted = Options(DevicePreference::Vulkan, true);
    wanted.camera = camera;
    prism::Session session = renderer.createSession(scene, wanted);
    check(session.device().kind == prism::DeviceKind::Cpu, "the fallback is the CPU device");
    check(!note.empty() && session.deviceNote() == note, "the fallback keeps its note");
    check(session.render().aov(prism::Aov::Color).width() == 8, "the session renders");
    renderer.prepareDevice(DevicePreference::Vulkan);
    bool unsupported = false;
    try {
        (void)renderer.createSession(scene, Options(DevicePreference::Vulkan, false));
    } catch (prism::Error const& error) {
        unsupported = error.code() == prism::ErrorCode::Unsupported;
    }
    check(unsupported, "a missing device is Unsupported without a fallback");
    TestPreparingStatus(renderer, scene, camera);
    renderer.prepareDevice(DevicePreference::Vulkan); // dropped with the renderer
    prism::finishDeviceTeardowns();
    if (failures == 0) std::cout << "prepared device: ok\n";
    return failures == 0 ? 0 : 1;
}
