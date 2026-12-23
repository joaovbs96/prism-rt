// A scene with more lights than the GPU devices take (LightLimitError in
// src/device/gpu/dispatch_parts.h): a session on the GPU fails and says why,
// one on the automatic device renders on the CPU.
//   prism_gpu_light_limit_test <vulkan|metal>
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>

#include "device/gpu/dispatch_parts.h"
#include "../../hydra/cerr_capture.h"

#include <exception>
#include <iostream>
#include <string>

namespace {

int failures = 0;

void check(bool condition, std::string const& what)
{
    if (condition) return;
    std::cout << "FAILED: " << what << '\n';
    ++failures;
}

} // namespace

int main(int argc, char** argv)
{
    const bool metal = argc > 1 && std::string(argv[1]) == "metal";
    const std::string reason = "too many lights for the GPU";
    try {
        const prism::Renderer renderer;
        prism::Scene scene = renderer.createScene();
        prism::LightDesc light;
        light.radius = 0.01f;
        prism::SessionOptions options;
        for (uint64_t i = 0; i <= prism::device::gpu::MaxAnalyticLights(options.settings.maxDepth); ++i) scene.addLight(light);
        options.camera = scene.addCamera(prism::CameraDesc());
        scene.commit();
        options.width = options.height = 2;
        options.settings.samples = 1;
        options.device = metal ? prism::DevicePreference::Metal : prism::DevicePreference::Vulkan;
        std::string error;
        try {
            renderer.createSession(scene, options).render();
        } catch (std::exception const& e) {
            error = e.what();
        }
        check(error.find("requested and cannot render the scene (" + reason + ")") != std::string::npos,
              "a session on the GPU: \"" + error + "\"");
        options.device = prism::DevicePreference::Auto;
        prism_test::ScopedCerrCapture capture;
        renderer.createSession(scene, options).render();
        const std::string log = capture.End();
        check(log.find("(" + reason + "); rendering it with the CPU device") != std::string::npos,
              "the automatic device: \"" + log + "\"");
    } catch (std::exception const& e) {
        check(false, e.what());
    }
    if (failures == 0) std::cout << "light limit: all checks passed\n";
    return failures == 0 ? 0 : 1;
}
