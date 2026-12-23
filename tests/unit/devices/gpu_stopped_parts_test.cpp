// Work that is stopped between its parts on a GPU (device/gpu/dispatch_parts.h):
// an image, a texture settling, a pass and a preview end early, and what the
// device renders after them is bit-identical to an undisturbed render. A
// path-traced preview that has begun is shown although a stop is set.
//   prism_gpu_stopped_parts_test <vulkan|metal> <scene.usd> [streamed]
#include "camera/camera_projection.h"
#include "device/device.h"
#include "session/refinement_tiles.h"
#include "../scene_api_test_util.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace prism::device;

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (condition) return;
    std::cerr << "FAILED: " << message << '\n';
    ++failures;
}

// The GPU time that dispatches aim at; the smallest parts are of 1,024 paths.
void SetTarget(const char* milliseconds)
{
#ifdef _WIN32
    _putenv_s("PRISM_GPU_BATCH_TARGET_MS", milliseconds);
#else
    setenv("PRISM_GPU_BATCH_TARGET_MS", milliseconds, 1);
#endif
}

double SecondsSince(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

using Values = std::vector<float>;

bool Same(Values const& a, Values const& b)
{
    return !a.empty() && a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

constexpr unsigned kSize = 512; // 256 of the smallest parts

struct Renders {
    RenderDevice& device;
    SceneManager& scene;
    prism::CameraRayParameters camera;

    Values Image(std::atomic<bool> const* cancel = nullptr)
    {
        ImageRequest request;
        request.camera = camera;
        request.width = request.height = kSize;
        request.samples = 2;
        request.cancel = cancel;
        return device.RenderImage(scene, request);
    }

    // The colours of `samples` passes; a stopped one ends once `stopAfter`
    // questions were asked, and `finished` counts its tiles.
    Values Passes(int samples, int stopAfter = 0, size_t* finished = nullptr)
    {
        std::vector<PixelTile> tiles;
        for (auto const& tile : prism::session::MakeRefinementTiles(kSize, kSize))
            tiles.push_back({tile.x, tile.y, tile.width, tile.height, tile.index});
        std::vector<unsigned int> states(size_t(kSize) * kSize);
        std::vector<Color3> colors(states.size());
        std::vector<float> coverage(states.size());
        PassRequest request;
        request.camera = camera;
        request.width = request.height = kSize;
        request.tiles = tiles;
        request.rngStates = states.data();
        request.colors = colors.data();
        request.coverage = coverage.data();
        if (finished) request.tileFinished = [finished](size_t) { ++*finished; };
        if (stopAfter) request.abandoned = [stopAfter, asked = 0]() mutable { return ++asked > stopAfter; };
        Values values;
        for (request.sample = 0; request.sample < samples; ++request.sample) {
            device.RenderPass(scene, request);
            for (Color3 const& color : colors) values.insert(values.end(), {color[0], color[1], color[2]});
        }
        return values;
    }

    // Loads the textures that the passes ask for; ends after `stopAfter` questions.
    void Settle(int stopAfter = 0)
    {
        PassRequest request;
        request.camera = camera;
        request.width = request.height = kSize;
        if (stopAfter) request.abandoned = [stopAfter, asked = 0]() mutable { return ++asked > stopAfter; };
        device.SettleTextures(scene, request);
    }

    // The colours of a preview of `size` x `size`, none if it was stopped.
    Values Preview(unsigned size, std::function<bool()> stop = {})
    {
        Values values(size_t(size) * size * 3);
        PreviewRequest request;
        request.camera = camera;
        request.width = request.height = std::max(size, kSize);
        request.previewWidth = request.previewHeight = size;
        request.stopRequested = std::move(stop);
        request.writePixel = [&](unsigned x, unsigned y, Color3 const& color, float, RayHit const*) {
            for (int c = 0; c < 3; ++c) values[(size_t(y) * size + x) * 3 + size_t(c)] = color[c];
        };
        if (!device.RenderPreview(scene, request)) values.clear();
        return values;
    }
};

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) return 2;
    const bool metal = std::string(argv[1]) == "metal", streamed = argc > 3;
    try {
        prism::Renderer renderer(prism::test::TestRendererOptions());
        prism::Scene scene = renderer.createScene();
        SceneManager& manager = prism::test::LoadUsd(scene, argv[2]);
        const prism::CameraDesc camera =
            prism::usd::LoadCamera(pxr::UsdStage::Open(argv[2]), pxr::SdfPath("/World/Camera"));
        prism::camera::Framing framing;
        framing.width = framing.height = framing.dataWidth = framing.dataHeight = int(kSize);
        std::string note;
        const std::unique_ptr<RenderDevice> device = CreateDevice(
            metal ? DevicePreference::Metal : DevicePreference::Vulkan, renderer.context()->deviceOptions(), &note);
        if (device->Info().kind != (metal ? DeviceKind::Metal : DeviceKind::Vulkan))
            throw std::runtime_error("no such device: " + note);
        device->RequireDevice();
        device->SceneChanged(manager);
        device->Prepare(manager);
        Renders renders{*device, manager, prism::camera::RayParameters(camera, framing)};

        SetTarget("0.001");
        renders.Image(); // compiles and loads what the timed one needs
        const auto begin = std::chrono::steady_clock::now();
        const Values image = renders.Image();
        const double seconds = SecondsSince(begin);
        renders.Settle();
        const Values passes = renders.Passes(2);
        renders.Settle();
        const Values preview = renders.Preview(kSize);
        check(device->TextureStreaming().active == streamed, "the scene's textures stream");
        check(!image.empty() && !preview.empty(), "undisturbed renders are complete");

        // The first of two samples is stopped.
        std::atomic<bool> cancel{false};
        const auto start = std::chrono::steady_clock::now();
        std::thread host([&] {
            std::this_thread::sleep_for(std::chrono::duration<double>(0.2 * seconds));
            cancel = true;
        });
        const Values stopped = renders.Image(&cancel);
        const double stoppedSeconds = SecondsSince(start);
        host.join();
        check(stopped.empty() && stoppedSeconds < 0.5 * seconds,
              "an image of " + std::to_string(seconds) + " s stops between parts, after " +
                  std::to_string(stoppedSeconds) + " s");
        check(Same(renders.Image(), image), "the image after a stopped one");

        renders.Settle(streamed ? 20 : 0);
        size_t finished = 0;
        renders.Passes(1, 20, &finished);
        check(finished > 0 && finished < 256, "a stopped pass ends after " + std::to_string(finished) + " of 256 tiles");
        renders.Settle();
        check(Same(renders.Passes(2), passes), "the passes after a stopped one");

        // A stop that comes once the preview has begun, and one before it.
        const auto once = [asked = 0]() mutable { return ++asked > 1; };
        check(renders.Preview(2048, once).empty(), "a long preview stops between parts");
        check(renders.Preview(kSize, [] { return true; }).empty(), "a preview that a stop precedes");
        renders.Settle();
        check(Same(renders.Preview(kSize), preview), "the preview after a stopped one");
        SetTarget("");
        const auto shown = std::chrono::steady_clock::now();
        const Values begun = renders.Preview(kSize, once);
        check(Same(begun, preview) || SecondsSince(shown) > 0.1, "a preview that has begun is shown");
        check(Same(renders.Image(), image) && device->CpuFallbackReason().empty(), "the image after them all");
    } catch (std::exception const& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    if (failures == 0) std::cout << "stopped parts: all checks passed\n";
    return failures ? 1 : 0;
}
