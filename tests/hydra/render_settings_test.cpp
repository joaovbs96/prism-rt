// UsdRender settings, products and vars (docs/hydra.md, "Render settings and
// products"):
//   --unit FIXTURES SCRATCH   the shared resolver and image writer
//   --hydra FIXTURES          the delegate reads the active settings prim's
//                             prism:* settings and materialBindingPurposes,
//                             and follows a new active prim (as usdview's
//                             render settings menu sets it)
//   --mode-toggle FIXTURES    switching prism:paths:mnee, causticPass or
//                             prism:sampling:pixelFilter reaches the render
//                             device
//   --check-products DIR      the two-product fixture's EXR channels
//   --check-crop FULL CROP    a data window crop matches its region of the
//                             full frame
//   --output-attributes SCRATCH   OpenImageIO attributes, dither and the parser
//   --check-attributes DIR    the product_attributes fixture's files carry its
//                             product attributes (both front ends)
//   --check-attributes-cli DIR   the same, with --output-oiio-attrib over them
#include "color/color_management.h"
#include "io/image_writer.h"
#include "usd/render_products.h"

#include <OpenImageIO/imagebuf.h>
#include <OpenImageIO/imageio.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdRender/tokens.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE
using namespace prism::output;

namespace {

int failures = 0;

void Check(bool condition, std::string const &message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

bool Contains(std::vector<std::string> const &messages, std::string const &text)
{
    for (auto const &message : messages)
        if (message.find(text) != std::string::npos) return true;
    return false;
}

void Unit(std::filesystem::path const &fixtures, std::filesystem::path const &scratch)
{
    // Data windows: a pixel is in when its centre is.
    int x, y, w, h;
    DataWindowPixels(GfRange2f(GfVec2f(0, 0), GfVec2f(1, 1)), 96, 64, &x, &y, &w, &h);
    Check(x == 0 && y == 0 && w == 96 && h == 64, "full data window");
    DataWindowPixels(GfRange2f(GfVec2f(0.25f, 0.2f), GfVec2f(0.75f, 0.9f)), 96, 64, &x, &y, &w, &h);
    Check(x == 24 && y == 6 && w == 48 && h == 45, "cropped data window (y up in NDC, down in pixels)");
    DataWindowPixels(GfRange2f(GfVec2f(-0.1f, -0.1f), GfVec2f(1.1f, 1.1f)), 100, 50, &x, &y, &w, &h);
    Check(x == -10 && y == -5 && w == 120 && h == 60, "overscan data window");
    DataWindowPixels(GfRange2f(GfVec2f(0.5f, 0.5f), GfVec2f(0.5f, 0.5f)), 10, 10, &x, &y, &w, &h);
    Check(w == 0 && h == 0, "empty data window");
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    DataWindowPixels(GfRange2f(GfVec2f(nan, -inf), GfVec2f(inf, nan)), 96, 64, &x, &y, &w, &h);
    Check(x == 0 && y == 0 && w == 96 && h == 64, "non-finite data window edges are the image's edges");
    DataWindowPixels(GfRange2f(GfVec2f(-1e30f, 0), GfVec2f(1e30f, 1)), 96, 64, &x, &y, &w, &h);
    Check(x == -9600 && w == 19200 && h == 64, "data window edges far outside the image are bounded");
    Check(ConformPolicy(UsdRenderTokens->expandAperture) == CameraUtilFit &&
          ConformPolicy(UsdRenderTokens->cropAperture) == CameraUtilCrop &&
          ConformPolicy(UsdRenderTokens->adjustApertureWidth) == CameraUtilMatchVertically &&
          ConformPolicy(UsdRenderTokens->adjustApertureHeight) == CameraUtilMatchHorizontally &&
          ConformPolicy(UsdRenderTokens->adjustPixelAspectRatio) == CameraUtilDontConform,
          "aspect ratio conform policies");
    // RenderVar sources.
    Check(RenderVarAov("color", TfToken("raw")) == AovKind::Color &&
          RenderVarAov("Ci", TfToken()) == AovKind::Color &&
          RenderVarAov("C.*", TfToken("lpe")) == AovKind::Color &&
          RenderVarAov("normal", TfToken("raw")) == AovKind::Normal &&
          RenderVarAov("primvars:st", TfToken("raw")) == AovKind::St &&
          RenderVarAov("st", TfToken("primvar")) == AovKind::St &&
          RenderVarAov("primId", TfToken("raw")) == AovKind::PrimId &&
          RenderVarAov("C<RD>.*L", TfToken("lpe")) == AovKind::Unknown &&
          RenderVarAov("albedo", TfToken("raw")) == AovKind::Albedo &&
          RenderVarAov("diffuse", TfToken()) == AovKind::Diffuse &&
          RenderVarAov("specular", TfToken("raw")) == AovKind::Specular &&
          RenderVarAov("emission", TfToken("raw")) == AovKind::Emission &&
          RenderVarAov("Pworld", TfToken("raw")) == AovKind::Pworld &&
          RenderVarAov("P", TfToken("raw")) == AovKind::Pworld &&
          RenderVarAov("transmission", TfToken("raw")) == AovKind::Unknown,
          "render var sources");

    // The two-product fixture.
    auto stage = UsdStage::Open((fixtures / "render_products.usda").string());
    Check(bool(stage), "open render_products.usda");
    if (!stage) return;
    std::vector<std::string> warnings;
    auto job = ResolveRenderJob(stage, "", "out", &warnings);
    Check(job.has_value(), "render settings found through renderSettingsPrimPath");
    if (!job) return;
    Check(job->settings == SdfPath("/Render/Settings"), "settings path");
    Check(job->products.size() == 3, "three products");
    Check(Contains(warnings, "/Render/Vars/Diffuse") && Contains(warnings, "not supported"),
          "unsupported var warned about");
    Check(job->namespacedSettings.count("prism:sampling:samples") == 1, "prism:* settings kept");
    Check(job->base.width == 64 && job->base.height == 64 &&
          job->base.camera == SdfPath("/World/Camera"), "settings resolution and camera");
    if (job->products.size() == 3) {
        auto const &beauty = job->products[0];
        Check(beauty.output == (std::filesystem::path("out") / "render_products_beauty.exr").string(),
              "product name under the output directory");
        Check(beauty.vars.size() == 3 && beauty.vars[0].kind == AovKind::Color &&
              beauty.vars[0].components == 4 && beauty.vars[1].kind == AovKind::CameraDepth &&
              beauty.vars[2].kind == AovKind::Normal && beauty.vars[2].name == "Normal",
              "beauty vars");
        Check(beauty.SameView(job->products[1]), "the PNG product shares the beauty view");
        auto const &side = job->products[2];
        Check(side.camera == SdfPath("/World/Side") && side.width == 48 && side.height == 32 &&
              !side.SameView(beauty), "side product camera and resolution");
        Check(side.vars.size() == 3 && side.vars[0].kind == AovKind::Color &&
              side.vars[0].components == 3 && side.vars[2].kind == AovKind::St,
              "side vars (lpe beauty, primvar st)");
    }
    Check(job->materialBindingPurposes.size() == 2 && job->materialBindingPurposes[0] == TfToken("full"),
          "default material binding purposes");
    bool threw = false;
    try { ResolveRenderJob(stage, "/World", "", &warnings); } catch (std::exception const &) { threw = true; }
    Check(threw, "a prim that is not RenderSettings is an error");

    auto crop = UsdStage::Open((fixtures / "render_settings_crop.usda").string());
    auto cropJob = crop ? ResolveRenderJob(crop, "", "", nullptr) : std::nullopt;
    Check(cropJob && cropJob->products.size() == 3, "crop fixture products");
    if (cropJob && cropJob->products.size() == 3) {
        auto const &window = cropJob->products[1];
        Check(window.dataX == 24 && window.dataY == 6 && window.dataWidth == 48 &&
              window.dataHeight == 45 && !window.FullDataWindow(), "crop product data window");
        Check(cropJob->products[2].pixelAspectRatio == 2.0f, "pixel aspect ratio");
    }
    auto parity = UsdStage::Open((fixtures / "parity.usda").string());
    Check(parity && !ResolveRenderJob(parity, "", "", nullptr), "no render settings: no job");

    // Channel names.
    Check(LayerChannels("color", AovKind::Color, 4, true) == std::vector<std::string>{"R", "G", "B", "A"} &&
          LayerChannels("Normal", AovKind::Normal, 3, false) ==
              std::vector<std::string>{"Normal.X", "Normal.Y", "Normal.Z"} &&
          LayerChannels("Depth", AovKind::CameraDepth, 1, false) == std::vector<std::string>{"Depth.Z"} &&
          LayerChannels("st", AovKind::St, 2, false) == std::vector<std::string>{"st.U", "st.V"} &&
          LayerChannels("id", AovKind::PrimId, 1, false) == std::vector<std::string>{"id.id"} &&
          LayerChannels("beauty2", AovKind::Color, 3, false) ==
              std::vector<std::string>{"beauty2.R", "beauty2.G", "beauty2.B"} &&
          LayerChannels("Diffuse", AovKind::Diffuse, 3, false) ==
              std::vector<std::string>{"Diffuse.R", "Diffuse.G", "Diffuse.B"} &&
          LayerChannels("P", AovKind::Pworld, 3, false) == std::vector<std::string>{"P.X", "P.Y", "P.Z"},
          "layer channel names");

    // The writer: every layer in EXR, with its data window; colour only in
    // 8-bit, through the view.
    auto color = prism::color::ColorManagement::Create({});
    Image image;
    image.width = 3; image.height = 2;
    image.x = 5; image.y = 7; image.fullWidth = 10; image.fullHeight = 12;
    ImageLayer beautyLayer{"color", {"R", "G", "B", "A"}, std::vector<float>(24, 0.25f), true};
    ImageLayer normalLayer{"Normal", {"Normal.X", "Normal.Y", "Normal.Z"}, std::vector<float>(18), false};
    for (size_t p = 0; p < 6; ++p) normalLayer.pixels[p * 3 + 2] = float(p);
    image.layers = {beautyLayer, normalLayer};
    std::filesystem::create_directories(scratch);
    const auto exr = (scratch / "writer.exr").string();
    WriteImage(exr, image, *color);
    OIIO::ImageBuf readBack(exr);
    Check(readBack.read(0, 0, true, OIIO::TypeDesc::FLOAT), "read the written EXR");
    auto const &spec = readBack.spec();
    Check(spec.nchannels == 7 && spec.channelindex("A") >= 0 && spec.channelindex("Normal.Z") >= 0,
          "EXR channels");
    Check(spec.x == 5 && spec.y == 7 && spec.width == 3 && spec.height == 2 &&
          spec.full_width == 10 && spec.full_height == 12, "EXR data and display windows");
    Check(spec.find_attribute("chromaticities") != nullptr &&
          !spec.get_string_attribute("oiio:ColorSpace").empty(),
          "EXR colour space tags (" + std::string(spec.get_string_attribute("oiio:ColorSpace")) + ")");
    std::vector<float> pixel(size_t(spec.nchannels));
    readBack.getpixel(5 + 2, 7 + 1, pixel.data());
    Check(pixel[spec.channelindex("Normal.Z")] == 5.0f && pixel[spec.channelindex("R")] == 0.25f,
          "EXR values");
    warnings.clear();
    const auto png = (scratch / "writer.png").string();
    WriteImage(png, image, *color, &warnings);
    Check(Contains(warnings, "Normal"), "8-bit output warns about the AOVs it drops");
    OIIO::ImageBuf readPng(png);
    Check(readPng.read(0, 0, true, OIIO::TypeDesc::FLOAT) && readPng.spec().nchannels == 4,
          "8-bit output keeps colour and alpha");
    // Premultiplied 0.25 at alpha 0.25 is colour 1: the view applies to it,
    // the file holds unassociated alpha, and reading associates it again.
    std::vector<float> viewed{1.0f, 1.0f, 1.0f, 0.25f};
    color->ApplyView(viewed.data(), 1, 4);
    readPng.getpixel(0, 0, pixel.data());
    Check(std::abs(pixel[0] - 0.25f * viewed[0]) < 2.0f / 255 && std::abs(pixel[3] - 0.25f) < 1.0f / 255,
          std::string("8-bit colour goes through the view once, alpha stays linear (") +
          std::to_string(pixel[0]) + " for " + std::to_string(0.25f * viewed[0]) + ")");

    // Product images take the vars from the rendered AOVs.
    RenderProductRequest product;
    product.width = product.dataWidth = 2;
    product.height = product.dataHeight = 1;
    product.vars = {{SdfPath("/V/C"), "C", "color", TfToken(), TfToken("color4f"), AovKind::Color, 4},
                    {SdfPath("/V/D"), "D", "depth", TfToken(), TfToken("float"), AovKind::Depth, 1}};
    warnings.clear();
    auto built = BuildProductImage(product, {{AovKind::Color, 3, {1, 2, 3, 4, 5, 6}}}, &warnings);
    Check(built.layers.size() == 1 && built.layers[0].pixels[3] == 1.0f &&
          built.layers[0].channels[0] == "R", "RGB render gets opaque alpha");
    Check(Contains(warnings, "/V/D"), "missing AOV warned about");
}

void Render(UsdImagingGLEngine &engine, UsdStageRefPtr const &stage)
{
    UsdImagingGLRenderParams params;
    params.enableSceneMaterials = true;
    params.enableSceneLights = true;
    params.showRender = true;
    params.showProxy = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
    do {
        engine.Render(stage->GetPseudoRoot(), params);
        if (std::chrono::steady_clock::now() > deadline) throw std::runtime_error("Render timed out");
        if (!engine.IsConverged()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (!engine.IsConverged());
}

GfVec4f CenterColor(UsdImagingGLEngine &engine)
{
    auto *buffer = engine.GetAovRenderBuffer(HdAovTokens->color);
    if (!buffer || buffer->GetFormat() != HdFormatFloat32Vec4) throw std::runtime_error("No colour AOV");
    buffer->Resolve();
    auto const *data = static_cast<GfVec4f const *>(buffer->Map());
    const GfVec4f value = data[size_t(buffer->GetHeight() / 2) * buffer->GetWidth() + buffer->GetWidth() / 2];
    buffer->Unmap();
    return value;
}

std::string Stat(UsdImagingGLEngine &engine, char const *name)
{
    const auto stats = engine.GetRenderStats();
    const auto found = stats.find(name);
    return found != stats.end() && found->second.IsHolding<std::string>()
        ? found->second.UncheckedGet<std::string>() : std::string("<missing>");
}

void Hydra(std::filesystem::path const &fixtures)
{
    auto stage = UsdStage::Open((fixtures / "render_settings_binding.usda").string());
    if (!stage) throw std::runtime_error("Cannot open render_settings_binding.usda");
    UsdImagingGLEngine::Parameters parameters;
    parameters.gpuEnabled = false;
    parameters.rendererPluginId = TfToken("HdPrismRendererPlugin");
    UsdImagingGLEngine engine(parameters);
    if (engine.GetCurrentRendererId() != parameters.rendererPluginId)
        throw std::runtime_error("PrismRT plugin not loaded");
    engine.SetCameraPath(SdfPath("/World/Camera"));
    engine.SetRenderViewport(GfVec4d(0, 0, 32, 32));
    engine.SetRendererAovs({HdAovTokens->color});
    engine.SetEnablePresentation(false);
    // The stage's renderSettingsPrimPath: preview bindings first, 4 spp.
    Render(engine, stage);
    Check(Stat(engine, "activeRenderSettings") == "/Render/Preview",
          "the delegate reads the stage's active render settings prim (" +
          Stat(engine, "activeRenderSettings") + ")");
    const VtValue samples = engine.GetRendererSetting(TfToken("prism:sampling:samples"));
    Check(samples.IsHolding<int>() && samples.UncheckedGet<int>() == 4,
          "authored prism:sampling:samples applies");
    const GfVec4f preview = CenterColor(engine);
    Check(preview[1] > 2 * preview[0], "preview binding (green) with materialBindingPurposes [preview, \"\"]");
    // Another active prim (usdview's render settings menu): allPurpose only.
    engine.SetActiveRenderSettingsPrimPath(SdfPath("/Render/AllPurpose"));
    Render(engine, stage);
    Check(Stat(engine, "activeRenderSettings") == "/Render/AllPurpose", "a new active prim is followed");
    const VtValue samples2 = engine.GetRendererSetting(TfToken("prism:sampling:samples"));
    Check(samples2.IsHolding<int>() && samples2.UncheckedGet<int>() == 6, "its prism:* settings apply");
    const GfVec4f all = CenterColor(engine);
    Check(all[0] > 2 * all[1], "allPurpose binding (red) with materialBindingPurposes [\"\"]");
    // An edit of the active prim's purposes rebuilds the bindings.
    stage->GetPrimAtPath(SdfPath("/Render/AllPurpose"))
        .GetAttribute(TfToken("materialBindingPurposes"))
        .Set(VtArray<TfToken>{TfToken("preview"), TfToken()});
    Render(engine, stage);
    const GfVec4f edited = CenterColor(engine);
    Check(edited[1] > 2 * edited[0], "edited materialBindingPurposes rebuild the bindings");
}

std::vector<GfVec4f> Pixels(UsdImagingGLEngine &engine)
{
    auto *buffer = engine.GetAovRenderBuffer(HdAovTokens->color);
    if (!buffer || buffer->GetFormat() != HdFormatFloat32Vec4) throw std::runtime_error("No colour AOV");
    buffer->Resolve();
    auto const *data = static_cast<GfVec4f const *>(buffer->Map());
    std::vector<GfVec4f> pixels(data, data + size_t(buffer->GetWidth()) * buffer->GetHeight());
    buffer->Unmap();
    return pixels;
}

double MeanDifference(std::vector<GfVec4f> const &a, std::vector<GfVec4f> const &b)
{
    if (a.size() != b.size() || a.empty()) throw std::runtime_error("image sizes differ");
    double sum = 0.0;
    for (size_t i = 0; i < a.size(); ++i)
        for (int c = 0; c < 3; ++c) sum += std::abs(double(a[i][c]) - double(b[i][c]));
    return sum / double(3 * a.size());
}

// Renders `scene` with `key` set to `value` on a fresh engine, or, with
// `from`, set to `from` first and switched to `value` after a converged render.
std::vector<GfVec4f> RenderMode(std::filesystem::path const &scene, char const *key, char const *value,
                                char const *from = nullptr, std::vector<GfVec4f> *before = nullptr)
{
    auto stage = UsdStage::Open(scene.string());
    if (!stage) throw std::runtime_error("Cannot open " + scene.string());
    UsdImagingGLEngine::Parameters parameters;
    parameters.gpuEnabled = false;
    parameters.rendererPluginId = TfToken("HdPrismRendererPlugin");
    UsdImagingGLEngine engine(parameters);
    if (engine.GetCurrentRendererId() != parameters.rendererPluginId)
        throw std::runtime_error("PrismRT plugin not loaded");
    engine.SetCameraPath(SdfPath("/World/Camera"));
    engine.SetRenderViewport(GfVec4d(0, 0, 32, 32));
    engine.SetRendererAovs({HdAovTokens->color});
    engine.SetEnablePresentation(false);
    engine.SetRendererSetting(TfToken("prism:sampling:samples"), VtValue(16));
    engine.SetRendererSetting(TfToken("prism:sampling:seed"), VtValue(1));
    engine.SetRendererSetting(TfToken("prism:sampling:adaptiveThreshold"), VtValue(0.0f));
    engine.SetRendererSetting(TfToken("prism:sampling:indirectClamp"), VtValue(0.0f));
    // The viewport's denoiser takes guide AOVs, which frames with the caustic
    // pass do not render: final frames only.
    engine.SetRendererSetting(TfToken("prism:denoise:enabled"), VtValue(false));
    engine.SetRendererSetting(TfToken(key), VtValue(std::string(from ? from : value)));
    Render(engine, stage);
    if (from) {
        if (before) *before = Pixels(engine);
        engine.SetRendererSetting(TfToken(key), VtValue(std::string(value)));
        Render(engine, stage);
    }
    return Pixels(engine);
}

// A settings-only switch of the manifold NEE, the caustic pass or the pixel
// filter reaches the render device: the delegate applies it to the scene in place (no new scene
// generation), and the device keeps decisions built from these modes until
// it is told that the scene changed. The switched render must then match a
// fresh render in that mode, not repeat the render before the switch (with
// the same seed, an unchanged device repeats it bit for bit).
void ModeToggle(std::filesystem::path const &fixtures)
{
    struct Case {
        char const *scene, *key, *from, *to;
    };
    for (Case const &c : {Case{"caustic_mirror.usda", "prism:paths:causticPass", "off", "on"},
                          Case{"caustic_mirror.usda", "prism:paths:causticPass", "on", "off"},
                          Case{"mnee_caustic.usda", "prism:paths:mnee", "off", "on"},
                          Case{"mnee_caustic.usda", "prism:paths:mnee", "on", "off"},
                          Case{"caustic_mirror.usda", "prism:sampling:pixelFilter", "box", "blackmanHarris"},
                          Case{"caustic_mirror.usda", "prism:sampling:pixelFilter", "blackmanHarris", "box"}}) {
        const std::string name = std::string(c.scene) + " " + c.key + " " + c.from + " -> " + c.to;
        std::vector<GfVec4f> before;
        const auto switched = RenderMode(fixtures / c.scene, c.key, c.to, c.from, &before);
        const auto fresh = RenderMode(fixtures / c.scene, c.key, c.to);
        const double modes = MeanDifference(before, fresh);
        const double toSwitched = MeanDifference(switched, fresh);
        std::cout << name << ": |before - fresh| " << modes << ", |switched - fresh| " << toSwitched << '\n';
        Check(modes > 0.0, name + ": the two modes render differently");
        Check(toSwitched < 0.25 * modes, name + ": the switched render follows the new mode");
    }
}

std::vector<float> Channels(OIIO::ImageBuf const &image, std::vector<std::string> const &names, int x, int y)
{
    std::vector<float> pixel(size_t(image.spec().nchannels)), result;
    image.getpixel(x, y, pixel.data());
    for (auto const &name : names) {
        const int index = image.spec().channelindex(name);
        if (index < 0) throw std::runtime_error("Missing channel " + name);
        result.push_back(pixel[size_t(index)]);
    }
    return result;
}

void CheckProducts(std::filesystem::path const &directory)
{
    OIIO::ImageBuf beauty((directory / "render_products_beauty.exr").string());
    Check(beauty.read(0, 0, true, OIIO::TypeDesc::FLOAT), "read the beauty product");
    auto const &spec = beauty.spec();
    Check(spec.width == 64 && spec.height == 64, "beauty product resolution");
    for (auto const *name : {"R", "G", "B", "A", "Depth.Z", "Normal.X", "Normal.Y", "Normal.Z"})
        Check(spec.channelindex(name) >= 0, std::string("beauty channel ") + name);
    Check(spec.nchannels == 8, "beauty has no channel for the unsupported var");
    // The panel fills the centre: normal +Z at camera depth 4; colour sane.
    const auto centre = Channels(beauty, {"R", "G", "B", "A", "Depth.Z", "Normal.X", "Normal.Y", "Normal.Z"}, 32, 32);
    Check(std::abs(centre[4] - 4.0f) < 1e-3f, "centre camera depth 4");
    Check(std::abs(centre[7] - 1.0f) < 1e-4f && std::abs(centre[5]) < 1e-4f, "centre normal +Z");
    Check(centre[3] == 1.0f, "opaque alpha");
    bool finite = true, positive = false;
    for (int y = 0; y < spec.height; ++y)
        for (int x = 0; x < spec.width; ++x) {
            auto rgb = Channels(beauty, {"R", "G", "B"}, x, y);
            for (float v : rgb) { finite &= std::isfinite(v) && v >= 0; positive |= v > 0; }
        }
    Check(finite && positive, "beauty colour finite, non-negative and lit");
    OIIO::ImageBuf preview((directory / "render_products_beauty.png").string());
    Check(preview.read(0, 0, true, OIIO::TypeDesc::FLOAT) && preview.spec().width == 64 &&
          preview.nativespec().format == OIIO::TypeDesc::UINT8, "8-bit product of the same view");
    OIIO::ImageBuf side((directory / "render_products_side.exr").string());
    Check(side.read(0, 0, true, OIIO::TypeDesc::FLOAT), "read the side product");
    auto const &sideSpec = side.spec();
    Check(sideSpec.width == 48 && sideSpec.height == 32, "side product resolution");
    for (auto const *name : {"R", "G", "B", "Neye.X", "Neye.Y", "Neye.Z", "St.U", "St.V"})
        Check(sideSpec.channelindex(name) >= 0, std::string("side channel ") + name);
    Check(sideSpec.channelindex("A") < 0, "color3f beauty has no alpha");
    const auto eye = Channels(side, {"Neye.X", "Neye.Y", "Neye.Z"}, 24, 16);
    const float length = std::sqrt(eye[0] * eye[0] + eye[1] * eye[1] + eye[2] * eye[2]);
    Check(std::abs(length - 1.0f) < 1e-3f && eye[2] > 0.5f, "side eye normal faces the camera");
}

void CheckCrop(std::string const &fullPath, std::string const &cropPath)
{
    OIIO::ImageBuf full(fullPath), crop(cropPath);
    Check(full.read(0, 0, true, OIIO::TypeDesc::FLOAT) && crop.read(0, 0, true, OIIO::TypeDesc::FLOAT),
          "read the full and cropped products");
    auto const &f = full.spec();
    auto const &c = crop.spec();
    Check(c.x == 24 && c.y == 6 && c.width == 48 && c.height == 45 &&
          c.full_width == f.width && c.full_height == f.height, "crop data window in the EXR");
    // Geometry: exactly the full frame's pixels. Colour: the same region
    // (other samples, since pixel seeds are local to the data window).
    bool normals = true;
    double error = 0, energy = 0, sumFull = 0, sumCrop = 0;
    for (int y = 0; y < c.height; ++y)
        for (int x = 0; x < c.width; ++x) {
            const auto a = Channels(full, {"Normal.X", "Normal.Y", "Normal.Z", "R", "G", "B"}, c.x + x, c.y + y);
            const auto b = Channels(crop, {"Normal.X", "Normal.Y", "Normal.Z", "R", "G", "B"}, c.x + x, c.y + y);
            for (int i = 0; i < 3; ++i) normals &= a[i] == b[i];
            for (int i = 3; i < 6; ++i) {
                error += double(a[i] - b[i]) * (a[i] - b[i]);
                energy += double(a[i]) * a[i];
                sumFull += a[i];
                sumCrop += b[i];
            }
        }
    Check(normals, "crop normals equal the full frame's region");
    const double nrmse = std::sqrt(error / std::max(energy, 1e-20));
    const double mean = std::abs(sumCrop - sumFull) / std::max(sumFull, 1e-20);
    std::cout << "Crop against the full frame: NRMSE " << nrmse << ", mean " << mean << '\n';
    Check(nrmse < 0.1 && mean < 0.02, "crop colour matches the full frame's region");
}

std::vector<char> FileBytes(std::filesystem::path const &path)
{
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// The number of runs of equal red values in the first row of an 8-bit file.
int RunCount(std::string const &path)
{
    OIIO::ImageBuf image(path);
    std::vector<unsigned char> row(size_t(image.spec().width) * image.spec().nchannels);
    if (!image.read(0, 0, true, OIIO::TypeDesc::UINT8) ||
        !image.get_pixels(OIIO::ROI(0, image.spec().width, 0, 1, 0, 1, 0, image.spec().nchannels),
                          OIIO::TypeDesc::UINT8, row.data()))
        return -1;
    int runs = 0, previous = -1;
    for (int x = 0; x < image.spec().width; ++x) {
        const int value = row[size_t(x) * image.spec().nchannels];
        runs += value != previous;
        previous = value;
    }
    return runs;
}

void OutputAttributes(std::filesystem::path const &scratch)
{
    std::filesystem::create_directories(scratch);
    // name=value: split at the first '='; int, else float, else string.
    auto parsed = [](std::string const &text) { return ParseOiioAttribute(text); };
    Check(parsed("png:compressionLevel=6").name == "png:compressionLevel" &&
          std::get<int>(parsed("png:compressionLevel=6").value) == 6, "parse int");
    Check(std::get<int>(parsed("a=-3").value) == -3 && std::get<int>(parsed("a=+4").value) == 4, "parse signed int");
    Check(std::get<float>(parsed("a=1.5").value) == 1.5f && std::get<float>(parsed("a=1e2").value) == 100.0f &&
          std::get<float>(parsed("a=.5").value) == 0.5f, "parse float");
    Check(std::get<std::string>(parsed("compression=jpeg:98").value) == "jpeg:98" &&
          std::get<std::string>(parsed("jpeg:subsampling=4:4:4").value) == "4:4:4" &&
          std::get<std::string>(parsed("compression=dwaa:45").value) == "dwaa:45", "parse string");
    Check(std::get<std::string>(parsed("a=b=c").value) == "b=c" && parsed("a=b=c").name == "a", "split at the first '='");
    Check(std::get<std::string>(parsed("a=").value).empty(), "empty value is an empty string");
    for (auto const *text : {"a=12abc", "a=nan", "a=inf", "a=0x10", "a=1.5.2", "a=-", "a= 1", "a=1e999",
                             "a=0x1p3", "a=-0x1.8p1", "a=+ 1", "a=1.5 ", "a=-inf", "a=-nan", "a=1e", "a=+"})
        Check(std::holds_alternative<std::string>(parsed(text).value), std::string("a string: ") + text);
    bool threw = false;
    for (auto const *text : {"=1", "novalue", "", "="}) {
        try { parsed(text); } catch (std::runtime_error const &error) {
            threw = std::string(error.what()).find(text) != std::string::npos;
        }
        Check(threw, std::string("an error naming the text: '") + text + "'");
        threw = false;
    }
    std::vector<OiioAttribute> base{{"a", 1}, {"b", 2}};
    MergeOiioAttributes(base, {{"b", std::string("x")}, {"c", 3.0f}});
    Check(base.size() == 3 && std::get<std::string>(base[1].value) == "x" && base[2].name == "c",
          "merge by name: the override wins, others join");

    auto color = prism::color::ColorManagement::Create({});
    // A smooth ramp across about three 8-bit display levels.
    Image ramp;
    ramp.width = 512; ramp.height = 16;
    ImageLayer beauty{"color", {"R", "G", "B"}, std::vector<float>(size_t(512) * 16 * 3), true};
    for (int y = 0; y < ramp.height; ++y)
        for (int x = 0; x < ramp.width; ++x)
            for (int c = 0; c < 3; ++c)
                beauty.pixels[(size_t(y) * ramp.width + x) * 3 + c] = 0.20f + 0.004f * float(x) / ramp.width;
    ramp.layers = {beauty};
    const auto dithered = (scratch / "dithered.png").string(), dithered2 = (scratch / "dithered2.png").string();
    const auto plain = (scratch / "plain.png").string();
    std::vector<std::string> warnings;
    WriteImage(dithered, ramp, *color, &warnings);
    WriteImage(dithered2, ramp, *color, &warnings);
    Image off = ramp;
    off.oiioAttributes = {{"oiio:dither", 0}};
    WriteImage(plain, off, *color, &warnings);
    // The mean run of one value across the 512 pixels: a few pixels dithered,
    // long bands without.
    const int ditheredRuns = RunCount(dithered), plainRuns = RunCount(plain);
    std::cout << "Runs in a row of 512: dithered " << ditheredRuns << ", not dithered " << plainRuns << '\n';
    Check(ditheredRuns >= 512 / 12, "a dithered 8-bit gradient has short runs of one value");
    Check(plainRuns > 0 && plainRuns <= 512 / 100, "the same gradient with oiio:dither=0 has long runs");
    Check(FileBytes(dithered) == FileBytes(dithered2), "the dither is deterministic: the same file twice");
    Check(FileBytes(dithered) != FileBytes(plain), "the default dithers");
    Check(warnings.empty(), "no warnings for dither");

    // oiio:BitsPerSample=16 writes a 16-bit file with the same display values.
    {
        Image wide;
        wide.width = 256; wide.height = 4;
        ImageLayer wideColor{"color", {"R", "G", "B"}, std::vector<float>(size_t(256) * 4 * 3), true};
        for (size_t i = 0; i < wideColor.pixels.size(); ++i)
            wideColor.pixels[i] = float((i / 3) % 256) / 255.0f * 1.5f;
        wide.layers = {wideColor};
        wide.oiioAttributes = {{"oiio:dither", 0}};
        const auto png8 = (scratch / "bits8.png").string();
        WriteImage(png8, wide, *color, &warnings);
        OIIO::ImageBuf reference(png8);
        Check(reference.read(0, 0, true, OIIO::TypeDesc::FLOAT), "read the 8-bit PNG");
        for (auto const *name : {"bits16.png", "bits16.tif"}) {
            Image sixteen = wide;
            sixteen.oiioAttributes = {{"oiio:BitsPerSample", 16}};
            const auto path = (scratch / name).string();
            WriteImage(path, sixteen, *color, &warnings);
            auto input = OIIO::ImageInput::open(path);
            Check(input && input->spec().format == OIIO::TypeDesc::UINT16, std::string(name) + " is 16-bit");
            OIIO::ImageBuf back(path);
            Check(back.read(0, 0, true, OIIO::TypeDesc::FLOAT), std::string("read ") + name);
            float worst = 0.0f;
            int distinct = 0;
            float last = -1.0f;
            for (int x = 0; x < wide.width; ++x) {
                float a = 0.0f, b = 0.0f;
                for (int c = 0; c < 3; ++c) {
                    a = reference.getchannel(x, 1, 0, c);
                    b = back.getchannel(x, 1, 0, c);
                    worst = std::max(worst, std::abs(a - b) * 255.0f);
                }
                if (b != last) { ++distinct; last = b; }
            }
            Check(worst <= 1.0f, std::string(name) + " matches the 8-bit file within one code value");
            Check(distinct > 20, std::string(name) + " holds intermediate values");
        }
        Check(warnings.empty(), "no warnings for 16-bit output");

        // A float TIFF is scene-linear, like the EXR: no view.
        Image linear = wide;
        linear.oiioAttributes.clear();
        const auto tif32 = (scratch / "float.tif").string(), exr32 = (scratch / "float.exr").string();
        WriteImage(tif32, linear, *color, &warnings);
        WriteImage(exr32, linear, *color, &warnings);
        OIIO::ImageBuf tifBack(tif32), exrBack(exr32);
        Check(tifBack.read(0, 0, true, OIIO::TypeDesc::FLOAT) && exrBack.read(0, 0, true, OIIO::TypeDesc::FLOAT),
              "read the float TIFF and EXR");
        float tifWorst = 0.0f;
        for (int x = 0; x < wide.width; ++x)
            for (int c = 0; c < 3; ++c)
                tifWorst = std::max(tifWorst, std::abs(tifBack.getchannel(x, 1, 0, c) - exrBack.getchannel(x, 1, 0, c)));
        Check(tifBack.spec().format == OIIO::TypeDesc::FLOAT && tifWorst < 1e-6f,
              "a float TIFF holds the same linear values as the EXR");
    }

    // Data never gets the dither: an EXR keeps its values with the attribute
    // set, and an 8-bit file has no data layer to write.
    Image data;
    data.width = 4; data.height = 1;
    ImageLayer normal{"Normal", {"Normal.X", "Normal.Y", "Normal.Z"}, std::vector<float>(12), false};
    for (size_t i = 0; i < normal.pixels.size(); ++i) normal.pixels[i] = 0.1234567f * float(i);
    data.layers = {normal};
    data.oiioAttributes = {{"oiio:dither", 1}, {"compression", std::string("zip")}};
    const auto dataExr = (scratch / "data.exr").string();
    WriteImage(dataExr, data, *color, &warnings);
    OIIO::ImageBuf dataBack(dataExr);
    std::vector<float> values(12);
    Check(dataBack.read(0, 0, true, OIIO::TypeDesc::FLOAT) &&
          dataBack.get_pixels(OIIO::ROI(0, 4, 0, 1, 0, 1, 0, 3), OIIO::TypeDesc::FLOAT, values.data()) &&
          values == normal.pixels, "data layers are written as they are");
    threw = false;
    try { WriteImage((scratch / "data.png").string(), data, *color, &warnings); } catch (std::runtime_error const &) { threw = true; }
    Check(threw, "a data layer alone is not written to an 8-bit file");
    Image both = ramp;
    both.layers.push_back(normal);
    both.layers.back().pixels.resize(size_t(512) * 16 * 3);
    both.oiioAttributes = {{"oiio:dither", 1}};
    WriteImage((scratch / "both.png").string(), both, *color, &warnings);
    Check(RunCount((scratch / "both.png").string()) >= 512 / 12, "the colour layer of a mixed image is dithered");

    // Attributes PrismRT owns are ignored, once.
    Image owned = ramp;
    owned.oiioAttributes = {{"oiio:ColorSpace", std::string("bogus")}, {"chromaticities", 1}};
    warnings.clear();
    const auto ownedExr = (scratch / "owned.exr").string();
    WriteImage(ownedExr, owned, *color, &warnings);
    WriteImage(ownedExr, owned, *color, &warnings);
    Check(Contains(warnings, "oiio:ColorSpace") && Contains(warnings, "chromaticities") && warnings.size() == 2,
          "owned attributes warn once");
    OIIO::ImageBuf ownedBack(ownedExr);
    Check(ownedBack.spec().get_string_attribute("oiio:ColorSpace") != "bogus" &&
          ownedBack.spec().get_string_attribute("oiio:ColorSpace") != "", "owned attributes win");

    // JPEG settings read back.
    Image jpeg = ramp;
    jpeg.oiioAttributes = {{"compression", std::string("jpeg:98")}, {"jpeg:subsampling", std::string("4:4:4")}};
    const auto jpg = (scratch / "q98.jpg").string();
    WriteImage(jpg, jpeg, *color, &warnings);
    Image jpeg420 = ramp;
    jpeg420.oiioAttributes = {{"compression", std::string("jpeg:30")}, {"jpeg:subsampling", std::string("4:2:0")}};
    const auto jpg420 = (scratch / "q30.jpg").string();
    WriteImage(jpg420, jpeg420, *color, &warnings);
    auto subsampling = [](std::string const &path) {
        auto input = OIIO::ImageInput::open(path);
        return input ? std::string(input->spec().get_string_attribute("jpeg:subsampling")) : std::string("?");
    };
    Check(subsampling(jpg) == "4:4:4" && subsampling(jpg420) == "4:2:0",
          "JPEG subsampling reads back (" + subsampling(jpg) + ", " + subsampling(jpg420) + ")");
    Check(std::filesystem::file_size(jpg) > std::filesystem::file_size(jpg420),
          "JPEG quality takes effect (" + std::to_string(std::filesystem::file_size(jpg)) + " and " +
          std::to_string(std::filesystem::file_size(jpg420)) + " bytes)");
    auto quality = [](std::string const &path) {
        auto input = OIIO::ImageInput::open(path);
        return input ? input->spec().get_int_attribute("oiio:Quality", -1) : -2;
    };
    if (quality(jpg) >= 0) Check(quality(jpg) == 98 && quality(jpg420) == 30, "JPEG quality reads back");

    // Multi-part EXR with a compression.
    Image parts;
    parts.width = 4; parts.height = 2; parts.multiPart = true;
    parts.layers = {ImageLayer{"color", {"R", "G", "B"}, std::vector<float>(24, 0.5f), true},
                    ImageLayer{"Normal", {"Normal.X", "Normal.Y", "Normal.Z"}, std::vector<float>(24, 1.0f), false}};
    parts.oiioAttributes = {{"compression", std::string("piz")}};
    const auto partsExr = (scratch / "parts.exr").string();
    WriteImage(partsExr, parts, *color, &warnings);
    auto input = OIIO::ImageInput::open(partsExr);
    Check(input && input->spec().get_string_attribute("compression") == "piz", "EXR compression reads back");
    int subimages = 0;
    while (input && input->seek_subimage(subimages, 0)) ++subimages;
    Check(subimages == 2, "multi-part EXR has a part per layer");
}

// The files of the product_attributes fixture, from either front end (and the
// CLI with --output-oiio-attrib jpeg:subsampling=4:2:0 over the product).
void CheckAttributes(std::filesystem::path const &directory, bool flagOverProduct)
{
    for (auto const *side : {"cli", "hydra"}) {
        if (flagOverProduct && std::string(side) == "hydra") continue;
        const auto dir = directory / side;
        auto jpeg = OIIO::ImageInput::open((dir / "product_attributes.jpg").string());
        Check(jpeg != nullptr, std::string(side) + ": the JPEG product");
        if (jpeg)
            Check(jpeg->spec().get_string_attribute("jpeg:subsampling") == (flagOverProduct ? "4:2:0" : "4:4:4"),
                  std::string(side) + ": JPEG subsampling " + std::string(jpeg->spec().get_string_attribute("jpeg:subsampling")));
        auto parts = OIIO::ImageInput::open((dir / "product_attributes_parts.exr").string());
        Check(parts && parts->spec().get_string_attribute("compression") == "piz",
              std::string(side) + ": EXR compression from the product");
        int count = 0;
        while (parts && parts->seek_subimage(count, 0)) ++count;
        Check(count == 2, std::string(side) + ": prism:output:exrMultiPart writes a part per var");
        OIIO::ImageBuf png((dir / "product_attributes.png").string());
        Check(png.read(0, 0, true, OIIO::TypeDesc::FLOAT) && png.nativespec().format == OIIO::TypeDesc::UINT8,
              std::string(side) + ": the PNG product");
    }
}

void ProductAttributes(std::filesystem::path const &fixtures)
{
    auto stage = UsdStage::Open((fixtures / "product_attributes.usda").string());
    std::vector<std::string> warnings;
    auto job = stage ? ResolveRenderJob(stage, "", "", &warnings) : std::nullopt;
    Check(job && job->products.size() == 3 && warnings.empty(), "product_attributes fixture products");
    if (!job || job->products.size() != 3) return;
    auto const &png = job->products[0].oiioAttributes;
    Check(png.size() == 2 && png[0].name == "oiio:dither" && std::get<int>(png[0].value) == 0 &&
          png[1].name == "png:compressionLevel" && std::get<int>(png[1].value) == 9, "PNG product attributes");
    auto const &jpeg = job->products[1].oiioAttributes;
    Check(jpeg.size() == 2 && std::get<std::string>(jpeg[0].value) == "jpeg:98", "JPEG product attributes");
    Check(job->products[2].multiPart && !job->products[0].multiPart, "prism:output:exrMultiPart");
}

} // namespace

int main(int argc, char **argv)
{
    try {
        const std::string mode = argc > 1 ? argv[1] : "";
        if (mode == "--unit" && argc == 4) Unit(argv[2], argv[3]);
        else if (mode == "--hydra" && argc == 3) Hydra(argv[2]);
        else if (mode == "--mode-toggle" && argc == 3) ModeToggle(argv[2]);
        else if (mode == "--check-products" && argc == 3) CheckProducts(argv[2]);
        else if (mode == "--check-crop" && argc == 4) CheckCrop(argv[2], argv[3]);
        else if (mode == "--output-attributes" && argc == 3) OutputAttributes(argv[2]);
        else if (mode == "--product-attributes" && argc == 3) ProductAttributes(argv[2]);
        else if (mode == "--check-attributes" && argc == 3) CheckAttributes(argv[2], false);
        else if (mode == "--check-attributes-cli" && argc == 3) CheckAttributes(argv[2], true);
        else {
            std::cerr << "usage: prism_render_settings_test --unit FIXTURES SCRATCH | --hydra FIXTURES |"
                         " --mode-toggle FIXTURES | --check-products DIR | --check-crop FULL.exr CROP.exr |"
                         " --output-attributes SCRATCH | --product-attributes FIXTURES |"
                         " --check-attributes DIR | --check-attributes-cli DIR\n";
            return 2;
        }
    } catch (std::exception const &error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    if (failures) return 1;
    std::cout << "Render settings checks passed\n";
    return 0;
}
