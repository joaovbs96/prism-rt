// A small Hydra host without a window: loads a USD stage, renders it with
// PrismRT until the picture is finished and writes it.
//
//   hydra_host <scene.usd> <camera prim path> [output.png] [samples]

#include <pxr/base/gf/vec2i.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hio/image.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

constexpr int kWidth = 640, kHeight = 360;

// A text among the renderer's statistics, empty when it is not there.
std::string TextStatistic(UsdImagingGLEngine const& engine, char const* name)
{
    const VtDictionary statistics = engine.GetRenderStats();
    const auto found = statistics.find(name);
    return found != statistics.end() && found->second.IsHolding<std::string>()
        ? found->second.UncheckedGet<std::string>() : std::string();
}

// A failed render also ends as converged, with an empty picture. The
// statistics have the reason.
void ThrowOnFailure(UsdImagingGLEngine const& engine)
{
    for (char const* name : {"snapshotError", "renderError"})
        if (const std::string why = TextStatistic(engine, name); !why.empty()) throw std::runtime_error(why);
}

// Calls Render until the picture is finished. Each call returns quickly:
// PrismRT prepares the scene and renders on its own threads. A viewer calls
// Render once for each of its frames and shows the color buffer after it.
void RenderUntilConverged(UsdImagingGLEngine& engine, UsdStageRefPtr const& stage)
{
    UsdImagingGLRenderParams parameters;
    parameters.frame = stage->GetStartTimeCode();
    parameters.showProxy = false;  // the geometry for final pictures, not its stand-ins
    parameters.showRender = true;
    for (;;) {
        engine.Render(stage->GetPseudoRoot(), parameters);
        if (engine.IsConverged()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ThrowOnFailure(engine);
}

// The color buffer holds four floats per pixel: linear values, multiplied by
// alpha, the bottom row first. A PNG file wants display values, here with the
// plain sRGB curve, and the top row first.
void WritePicture(HdRenderBuffer* buffer, std::string const& path)
{
    if (!buffer) throw std::runtime_error("the renderer has no color buffer");
    buffer->Resolve();
    if (buffer->GetFormat() != HdFormatFloat32Vec4) throw std::runtime_error("the color buffer has another format");
    const size_t width = buffer->GetWidth(), height = buffer->GetHeight();
    const auto* pixels = static_cast<float const*>(buffer->Map());
    if (!pixels) throw std::runtime_error("the color buffer cannot be read");

    std::vector<unsigned char> bytes(width * height * 3);
    for (size_t y = 0; y < height; ++y)
        for (size_t x = 0; x < width; ++x)
            for (size_t c = 0; c < 3; ++c) {
                const float v = std::clamp(pixels[((height - 1 - y) * width + x) * 4 + c], 0.0f, 1.0f);
                const float srgb = v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
                bytes[(y * width + x) * 3 + c] = static_cast<unsigned char>(srgb * 255.0f + 0.5f);
            }
    buffer->Unmap();

    HioImage::StorageSpec storage;
    storage.width = int(width);
    storage.height = int(height);
    storage.depth = 1;
    storage.format = HioFormatUNorm8Vec3srgb;
    storage.flipped = false;  // the top row first
    storage.data = bytes.data();
    const HioImageSharedPtr image = HioImage::OpenForWriting(path);
    if (!image || !image->Write(storage)) throw std::runtime_error("cannot write " + path);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) {
        std::cerr << "usage: hydra_host <scene.usd> <camera prim path> [output.png] [samples]\n";
        return 2;
    }
    const std::string output = argc > 3 ? argv[3] : "hydra_host.png";

    try {
        const int samples = argc > 4 ? std::stoi(argv[4]) : 64;
        const UsdStageRefPtr stage = UsdStage::Open(argv[1]);
        if (!stage) throw std::runtime_error(std::string("cannot open ") + argv[1]);
        const SdfPath camera(argv[2]);
        if (!UsdGeomCamera::Get(stage, camera)) throw std::runtime_error(std::string("no camera at ") + argv[2]);

        // The engine finds the renderer by its plugin id. It needs no OpenGL
        // context here, because nothing is drawn in a window.
        UsdImagingGLEngine::Parameters parameters;
        parameters.rendererPluginId = TfToken("HdPrismRendererPlugin");
        parameters.gpuEnabled = false;
        UsdImagingGLEngine engine(parameters);
        if (engine.GetCurrentRendererId() != parameters.rendererPluginId)
            throw std::runtime_error("PrismRT was not found: is PXR_PLUGINPATH_NAME set?");

        // What to render, and how large.
        engine.SetEnablePresentation(false);  // only the buffers, nothing for a viewport
        engine.SetRendererAov(HdAovTokens->color);
        engine.SetCameraPath(camera);
        engine.SetRenderBufferSize(GfVec2i(kWidth, kHeight));
        engine.SetFraming(CameraUtilFraming(GfRect2i(GfVec2i(0, 0), kWidth, kHeight)));
        engine.SetRendererSetting(TfToken("prism:sampling:samples"), VtValue(samples));

        RenderUntilConverged(engine, stage);
        std::cout << "device: " << TextStatistic(engine, "prismDevice") << '\n';
        WritePicture(engine.GetAovRenderBuffer(HdAovTokens->color), output);
        std::cout << "wrote " << output << '\n';
    } catch (std::exception const& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
