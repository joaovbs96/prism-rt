// Renderer::prepareDevice and what createSession takes of it. No GPU device
// is opened: Vulkan is disabled, so its creation ends in the fallback.
#include <prism/renderer.h>
#include <prism/session.h>

#include "renderer/renderer_context.h"
#include "session/prepared_device.h"

#include <iostream>
#include <memory>
#include <string>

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
    renderer.prepareDevice(DevicePreference::Vulkan); // dropped with the renderer
    prism::finishDeviceTeardowns();
    if (failures == 0) std::cout << "prepared device: ok\n";
    return failures == 0 ? 0 : 1;
}
