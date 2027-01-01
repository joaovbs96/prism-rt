// A preview's textures are filtered over what one of its pixels stands for, not
// over a pixel of the full image: a dome of black and white columns, several of
// them to a pixel of the preview, is grey in it. On the CPU device.
//   prism_preview_footprint_test <image file to write>
#include <prism/renderer.h>
#include <prism/scene.h>

#include "device/device.h"
#include "renderer/renderer_context.h"
#include "scene/scene_internal.h"
#include "scene/scene_manager.h"

#include <algorithm>
#include <exception>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>

int main(int argc, char** argv)
{
    using namespace prism::device;
    if (argc != 2) return 2;
    try {
        constexpr int kColumns = 512, kRows = 256;
        std::string pixels;
        for (int i = 0; i < kColumns * kRows; ++i) pixels.append(3, i % 2 ? char(255) : char(0));
        std::ofstream(argv[1], std::ios::binary) << "P6\n" << kColumns << ' ' << kRows << "\n255\n" << pixels;

        prism::Renderer renderer;
        prism::Scene scene = renderer.createScene();
        prism::EnvironmentDesc environment;
        environment.texture = argv[1];
        scene.addEnvironment(environment);
        scene.commit();
        SceneManager& manager = prism::detail::SceneAccess::committed(scene);
        auto device = CreateDevice(DevicePreference::Cpu, renderer.context()->deviceOptions());
        device->SceneChanged(manager);

        // The default camera sees 90 degrees: 128 columns.
        PreviewRequest request;
        request.width = request.height = 4096;
        request.previewWidth = request.previewHeight = 16;
        float darkest = 1e30f, brightest = -1e30f;
        std::mutex mutex;
        request.writePixel = [&](unsigned, unsigned, Color3 const& color, float, RayHit const*) {
            std::lock_guard lock(mutex);
            darkest = std::min(darkest, color[1]);
            brightest = std::max(brightest, color[1]);
        };
        const bool complete = device->RenderPreview(manager, request);
        std::cout << "preview values from " << darkest << " to " << brightest << '\n';
        if (complete && darkest > 0.3f && brightest < 0.7f) return 0;
        std::cerr << "FAILED: the columns of the dome show in the preview\n";
    } catch (std::exception const& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
    }
    return 1;
}
