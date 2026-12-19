// A USD scene renders the same after other scenes in one process as alone:
// the process-wide material caches (compiled materials, templates, converted
// documents) must not change which program a material of a later scene
// compiles into (folded values against runtime arguments round differently).
//   prism_material_order_test <output.bin> <scene>[|<materialx repairs>]...
// Each scene renders on the CPU, with its own renderer, in the order given;
// the last scene's colour is written raw to <output.bin> (width, height,
// channels, then the floats), for a bitwise comparison with another run
// (material_order.cmake).
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>
#include <prism/usd.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

prism::Image Render(std::string const& path, std::string const& repairs)
{
    prism::RendererOptions options = prism::RendererOptions::FromEnvironment();
    if (!repairs.empty()) options.materials.materialxRepairs = repairs;
    prism::Renderer renderer(options);
    prism::Scene scene = renderer.createScene();
    auto stage = pxr::UsdStage::Open(path);
    if (!stage) throw std::runtime_error("cannot open " + path);
    prism::usd::Load(scene, stage);
    scene.commit();
    prism::SessionOptions session;
    session.device = prism::DevicePreference::Cpu;
    session.allowFallback = false;
    session.width = 96;
    session.height = 32;
    session.cameraDesc = prism::usd::LoadCamera(stage, pxr::SdfPath("/World/Camera"));
    session.aovs = {prism::Aov::Color};
    session.settings.samples = 32;
    session.settings.adaptiveThreshold = 0.0f;
    prism::Session render = renderer.createSession(scene, session);
    const prism::RenderResult result = render.render();
    return result.aov(prism::Aov::Color);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) {
        std::cerr << "usage: prism_material_order_test <output.bin> <scene>[|<materialx repairs>]...\n";
        return 2;
    }
    try {
        prism::Image last;
        for (int i = 2; i < argc; ++i) {
            const std::string argument = argv[i];
            const size_t bar = argument.find('|');
            const std::string path = argument.substr(0, bar);
            const std::string repairs = bar == std::string::npos ? std::string() : argument.substr(bar + 1);
            const auto start = std::chrono::steady_clock::now();
            last = Render(path, repairs);
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            std::cout << "rendered " << path << (repairs.empty() ? "" : " (repairs " + repairs + ")") << " in "
                      << seconds << " s\n";
        }
        std::FILE* file = std::fopen(argv[1], "wb");
        if (!file) throw std::runtime_error(std::string("cannot write ") + argv[1]);
        const uint32_t header[3] = {last.width(), last.height(), last.channels()};
        bool written = std::fwrite(header, sizeof(header), 1, file) == 1;
        written = written && std::fwrite(last.data(), 4, last.valueCount(), file) == last.valueCount();
        written = std::fclose(file) == 0 && written;
        if (!written) throw std::runtime_error(std::string("cannot write ") + argv[1]);
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << "\n";
        return 1;
    }
    return 0;
}
