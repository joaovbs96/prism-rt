// Textures served from memory by memtex (an Ar resolver for "memtex:" URIs and
// a Hio image plugin for raw pixels, loaded at run time from USD's plugin
// path): PrismRT reads raw pixels through Hio, in the USD loader (SDK) and in
// the Hydra delegate, and picks up a republished texture.
//
//   render DIR              the same pixels published through memtex and
//                           written to files render alike: DIR/{sdk,hydra}_{memtex,file}.exr
//   formats DIR             the same for 16-bit RGB, half RGBA and 8-bit grey-alpha pixels
//   republish DIR TARGET    TARGET material|dome: a new renderer reads the new
//                           pixels, and no copy reaches the persistent cache; an
//                           open Hydra session reads them after
//                           HdResourceRegistry::ReloadResource, after a republish
//                           alone, and after authoring a versioned URI.
//   watch DIR               100 textures served from memory: the per-frame stamp
//                           check (its duration is printed) and one republish.
#include <memtex/texture.h>

#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>
#include <prism/usd.h>

#include <pxr/pxr.h>
#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/imaging/hd/engine.h>
#include <pxr/imaging/hd/pluginRenderDelegateUniqueHandle.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/rendererPluginRegistry.h>
#include <pxr/imaging/hd/resourceRegistry.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdx/renderTask.h>
#include <pxr/imaging/hdx/taskController.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImaging/sceneIndices.h>
#include <pxr/usdImaging/usdImaging/stageSceneIndex.h>
#include <OpenImageIO/imageio.h>
#include <Imath/half.h>

#include <algorithm>
#include <array>
#include <functional>
#include <sstream>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

PXR_NAMESPACE_USING_DIRECTIVE

namespace {
using Clock = std::chrono::steady_clock;
constexpr int kWidth = 64, kHeight = 32, kSpp = 8;

void Require(bool condition, std::string const &reason)
{ if (!condition) throw std::runtime_error(reason); }

void SetEnvironment(char const *name, std::string const &value)
{
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

// A texture of one colour, or of two halves (left, right), as 8-bit RGBA.
struct Rgba8 { unsigned char r, g, b; };
std::vector<unsigned char> Pixels(int width, int height, Rgba8 left, Rgba8 right)
{
    std::vector<unsigned char> pixels(size_t(width) * height * 4);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const Rgba8 c = x < width / 2 ? left : right;
            unsigned char *p = &pixels[(size_t(y) * width + x) * 4];
            p[0] = c.r, p[1] = c.g, p[2] = c.b, p[3] = 255;
        }
    return pixels;
}

// A lat-long sky in float RGB: brighter towards the top.
std::vector<float> Sky(int width, int height, std::array<float, 3> color)
{
    std::vector<float> pixels(size_t(width) * height * 3);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            for (int c = 0; c < 3; ++c)
                pixels[(size_t(y) * width + x) * 3 + c] = color[c] * (1.5f - float(y) / float(height));
    return pixels;
}

// Publishes raw pixels under `name` (memtex keeps the vector alive).
template <class T>
uint64_t Publish(std::string const &name, std::vector<T> pixels, int width, int height, int channels,
                 memtex::PixelType type, std::string const &colorSpace)
{
    auto owned = std::make_shared<std::vector<T>>(std::move(pixels));
    memtex::RawImage raw;
    raw.width = width;
    raw.height = height;
    raw.channels = channels;
    raw.type = type;
    raw.pixels = owned->data();
    memtex::TextureDesc desc;
    desc.source = raw;
    desc.colorSpace = colorSpace;
    desc.keepAlive = owned;
    std::string error;
    const uint64_t version = memtex::Registry::global().publish(name, std::move(desc), &error);
    Require(version != 0, "memtex publish failed: " + error);
    return version;
}

template <class T>
void WriteFile(std::filesystem::path const &path, std::vector<T> const &pixels, int width, int height,
               int channels, OIIO::TypeDesc type, char const *colorSpace)
{
    OIIO::ImageSpec spec(width, height, channels, type);
    if (channels == 4 || channels == 2) {
        spec.alpha_channel = channels - 1;
        spec.attribute("oiio:UnassociatedAlpha", 1);
    }
    if (colorSpace) spec.set_colorspace(colorSpace);
    auto out = OIIO::ImageOutput::create(path.string());
    Require(out && out->open(path.string(), spec) && out->write_image(type, pixels.data()) && out->close(),
            "Cannot write " + path.string());
}

void WriteExr(std::filesystem::path const &path, std::vector<float> const &rgba, int width, int height, int channels)
{
    WriteFile(path, rgba, width, height, channels, OIIO::TypeDesc::FLOAT, nullptr);
}

// A textured quad lit by a dome (textured when `sky` is not empty), seen by a camera.
std::string Stage(std::string const &albedo, std::string const &sky)
{
    std::string text = R"(#usda 1.0
(
    upAxis = "Y"
)
def Xform "World"
{
    def Camera "Camera"
    {
        float focalLength = 35
        float horizontalAperture = 41.4214
        float verticalAperture = 20.7107
        double3 xformOp:translate = (0, 0, 2.6)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
    def Mesh "Panel" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        point3f[] points = [(-1.6,-0.8,0), (1.6,-0.8,0), (1.6,0.8,0), (-1.6,0.8,0)]
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0,1,2,3]
        texCoord2f[] primvars:st = [(0,0), (1,0), (1,1), (0,1)] (interpolation = "vertex")
        rel material:binding = </World/Mat>
    }
    def Material "Mat"
    {
        token outputs:surface.connect = </World/Mat/Surface.outputs:surface>
        def Shader "Surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor.connect = </World/Mat/Texture.outputs:rgb>
            float inputs:roughness = 1
            int inputs:useSpecularWorkflow = 1
            color3f inputs:specularColor = (0,0,0)
            token outputs:surface
        }
        def Shader "Texture"
        {
            uniform token info:id = "UsdUVTexture"
            asset inputs:file = @)" + albedo + R"(@
            token inputs:sourceColorSpace = "auto"
            float2 inputs:st.connect = </World/Mat/St.outputs:result>
            float3 outputs:rgb
        }
        def Shader "St"
        {
            uniform token info:id = "UsdPrimvarReader_float2"
            string inputs:varname = "st"
            float2 outputs:result
        }
    }
    def DomeLight "Dome"
    {
        float inputs:intensity = 1
)";
    if (!sky.empty()) text += "        asset inputs:texture:file = @" + sky + "@\n";
    text += "    }\n}\n";
    return text;
}

std::filesystem::path WriteStage(std::filesystem::path const &path, std::string const &albedo,
                                 std::string const &sky)
{
    std::ofstream out(path);
    out << Stage(albedo, sky);
    out.close();
    Require(bool(out), "Cannot write " + path.string());
    return path;
}

// The colour image of the stage through the SDK (prism::usd::Load, a CPU
// session), RGBA.
std::vector<float> RenderSdk(std::filesystem::path const &stagePath)
{
    prism::RendererOptions rendererOptions = prism::RendererOptions::FromEnvironment();
    const prism::Renderer renderer(rendererOptions);
    prism::Scene scene = renderer.createScene();
    auto stage = UsdStage::Open(stagePath.string());
    Require(bool(stage), "Cannot open " + stagePath.string());
    prism::usd::Load(scene, stage);
    scene.commit();
    prism::SessionOptions options;
    options.device = prism::DevicePreference::Cpu;
    options.allowFallback = false;
    options.width = kWidth;
    options.height = kHeight;
    options.cameraDesc = prism::usd::LoadCamera(stage, SdfPath("/World/Camera"));
    options.aovs = {prism::Aov::Color};
    options.settings.samples = kSpp;
    options.settings.adaptiveThreshold = 0.0f;
    options.settings.seed = 0;
    prism::Session session = renderer.createSession(scene, options);
    const prism::RenderResult result = session.render();
    const prism::Image &image = result.aov(prism::Aov::Color);
    Require(image.width() == unsigned(kWidth) && image.height() == unsigned(kHeight),
            "The SDK image has the wrong size");
    std::vector<float> rgba(size_t(kWidth) * kHeight * 4, 1.0f);
    const float *pixels = image.floats();
    for (size_t i = 0; i < size_t(kWidth) * kHeight; ++i)
        for (unsigned c = 0; c < std::min(4u, image.channels()); ++c)
            rgba[i * 4 + c] = pixels[i * image.channels() + c];
    return rgba;
}

// hdPrism in a Hydra 1 host of this process (so that it sees this process's
// memtex registry): HdRenderIndex fed by the UsdImaging scene indices,
// HdxTaskController, HdEngine.
class Host {
public:
    explicit Host(UsdStageRefPtr const &stage) {
        _delegate = HdRendererPluginRegistry::GetInstance().CreateRenderDelegate(
            TfToken("HdPrismRendererPlugin"));
        Require(bool(_delegate), "HdPrismRendererPlugin did not load (PXR_PLUGINPATH_NAME?)");
        Set("prism:device:type", VtValue(std::string("cpu")));
        Set("prism:sampling:samples", VtValue(kSpp));
        Set("prism:sampling:seed", VtValue(0));
        Set("prism:sampling:adaptiveThreshold", VtValue(0.0f));
        // The SDK session's defaults (RenderSettings).
        Set("prism:sampling:sampleClamp", VtValue(0.0f));
        Set("prism:paths:maxDepth", VtValue(32));
        Set("prism:paths:rouletteDepth", VtValue(4));
        Set("prism:denoise:enabled", VtValue(false));
        // The colour AOV in the working space, as the SDK returns it.
        Set("prism:color:outputSpace", VtValue(std::string("working")));
        _index.reset(HdRenderIndex::New(_delegate.Get(), {}));
        Require(bool(_index), "HdRenderIndex::New failed");
        UsdImagingCreateSceneIndicesInfo info;
        auto scenes = UsdImagingCreateSceneIndices(info);
        _stageScene = scenes.stageSceneIndex;
        _index->InsertSceneIndex(scenes.finalSceneIndex, SdfPath::AbsoluteRootPath());
        _stageScene->SetStage(stage);
        _stageScene->SetTime(UsdTimeCode::Default());
        _controller = std::make_unique<HdxTaskController>(_index.get(), SdfPath("/HostTasks"), false);
        _controller->SetRenderOutputs({HdAovTokens->color});
        HdAovDescriptor color = _delegate->GetDefaultAovDescriptor(HdAovTokens->color);
        color.clearValue = VtValue(GfVec4f(0.0f));
        _controller->SetRenderOutputSettings(HdAovTokens->color, color);
        _controller->SetRenderTags({HdRenderTagTokens->geometry, HdRenderTagTokens->render});
        _controller->SetRenderBufferSize(GfVec2i(kWidth, kHeight));
        _controller->SetRenderViewport(GfVec4d(0, 0, kWidth, kHeight));
        _controller->SetCameraPath(SdfPath("/World/Camera"));
        _controller->SetEnablePresentation(false);
    }
    ~Host() {
        _delegate->Stop();
        _controller.reset();
        _index.reset();
        _stageScene.Reset();
        _delegate = HdPluginRenderDelegateUniqueHandle();
    }
    void Set(char const *key, VtValue const &value) { _delegate->SetRenderSetting(TfToken(key), value); }
    void Execute() {
        _stageScene->ApplyPendingUpdates();
        auto tasks = _controller->GetRenderingTasks();
        _engine.Execute(_index.get(), &tasks);
    }
    bool Converged() const {
        bool any = false, converged = true;
        for (auto const &task : _controller->GetRenderingTasks())
            if (auto render = std::dynamic_pointer_cast<HdxRenderTask>(task)) {
                any = true;
                converged = converged && render->IsConverged();
            }
        return any && converged;
    }
    void RenderToConvergence() {
        const auto deadline = Clock::now() + std::chrono::seconds(300);
        do {
            Execute();
            Require(Clock::now() < deadline, "The Hydra render did not converge in time");
            if (!Converged()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } while (!Converged());
    }
    std::vector<float> Color() const {
        HdRenderBuffer *buffer = _controller->GetRenderOutput(HdAovTokens->color);
        Require(buffer && buffer->GetFormat() == HdFormatFloat32Vec4, "No float RGBA colour AOV");
        auto const *pixels = static_cast<float const *>(buffer->Map());
        std::vector<float> result;
        // Hydra's raster origin is bottom-left; images (and the SDK's) are top-left.
        if (pixels) {
            result.resize(size_t(kWidth) * kHeight * 4);
            const size_t row = size_t(kWidth) * 4;
            for (int y = 0; y < kHeight; ++y)
                std::memcpy(result.data() + size_t(y) * row, pixels + size_t(kHeight - 1 - y) * row,
                            row * sizeof(float));
        }
        buffer->Unmap();
        Require(!result.empty(), "The colour AOV has no pixels");
        return result;
    }
    void ReloadTexture(std::string const &path)
    { _index->GetResourceRegistry()->ReloadResource(HdResourceTypeTokens->texture, path); }
    VtDictionary Stats() const { return _delegate->GetRenderStats(); }

private:
    HdPluginRenderDelegateUniqueHandle _delegate;
    std::unique_ptr<HdRenderIndex> _index;
    UsdImagingStageSceneIndexRefPtr _stageScene;
    std::unique_ptr<HdxTaskController> _controller;
    HdEngine _engine;
};

std::vector<float> RenderHydra(std::filesystem::path const &stagePath)
{
    auto stage = UsdStage::Open(stagePath.string());
    Require(bool(stage), "Cannot open " + stagePath.string());
    Host host(stage);
    host.RenderToConvergence();
    return host.Color();
}

// The mean colour of the pixels in columns [x0, x1) of an RGBA image.
std::array<double, 3> Mean(std::vector<float> const &rgba, int x0, int x1)
{
    std::array<double, 3> sum{};
    size_t n = 0;
    for (size_t i = 0; i < rgba.size(); i += 4) {
        const int x = int((i / 4) % size_t(kWidth));
        if (x < x0 || x >= x1) continue;
        for (int c = 0; c < 3; ++c) sum[c] += rgba[i + c];
        ++n;
    }
    for (auto &v : sum) v /= double(std::max<size_t>(n, 1));
    return sum;
}
std::array<double, 3> Left(std::vector<float> const &rgba) { return Mean(rgba, 4, kWidth / 2 - 4); }
std::array<double, 3> Right(std::vector<float> const &rgba) { return Mean(rgba, kWidth / 2 + 4, kWidth - 4); }
bool Dominant(std::array<double, 3> const &c, int channel)
{
    for (int other = 0; other < 3; ++other)
        if (other != channel && !(c[channel] > 2 * c[other])) return false;
    return c[channel] > 0.01;
}
int64_t Stat(VtDictionary const &stats, char const *name)
{
    auto it = stats.find(name);
    if (it == stats.end()) return -1;
    if (it->second.IsHolding<int64_t>()) return it->second.UncheckedGet<int64_t>();
    if (it->second.IsHolding<int>()) return it->second.UncheckedGet<int>();
    return -1;
}
double StatSeconds(VtDictionary const &stats, char const *name)
{
    auto it = stats.find(name);
    return it != stats.end() && it->second.IsHolding<double>() ? it->second.UncheckedGet<double>() : -1.0;
}
std::string Text(std::array<double, 3> const &c)
{ return "(" + std::to_string(c[0]) + ", " + std::to_string(c[1]) + ", " + std::to_string(c[2]) + ")"; }

// After renders of memtex textures only: the persistent cache holds none of
// their copies or prepared textures; this process's session folders do.
void CheckCacheBypass()
{
    const char *dir = std::getenv("PRISM_CACHE_DIR");
    if (!dir) return;
    namespace fs = std::filesystem;
#ifdef _WIN32
    const std::string mine = "session-" + std::to_string(_getpid()) + "-";
#else
    const std::string mine = "session-" + std::to_string(getpid()) + "-";
#endif
    size_t inSession = 0, persistent = 0;
    std::string example;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file()) continue;
        const std::string name = it->path().filename().string();
        const bool texture = name.ends_with(".png") || name.ends_with(".exr") || name.ends_with(".gpu");
        if (!texture) continue;
        bool session = false;
        for (auto const &part : it->path()) session = session || part.string().rfind(mine, 0) == 0;
        if (session) ++inSession;
        else if (example.empty()) ++persistent, example = it->path().string();
        else ++persistent;
    }
    std::cout << "cache: " << inSession << " session files, " << persistent << " persistent texture files\n";
    Require(inSession > 0, "no texture artifacts in this process's session folders");
    Require(persistent == 0, "a memtex texture reached the persistent cache: " + example);
}

constexpr Rgba8 kRed{220, 30, 20}, kBlue{20, 40, 220}, kGreen{20, 220, 30};
constexpr int kTexture = 16, kSkyWidth = 32, kSkyHeight = 16;

// The same pixels as a memtex texture and as files: the renders of the two
// must match bit for bit, in each front end.
void Render(std::filesystem::path const &dir)
{
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
    std::filesystem::create_directories(dir);
    const auto albedo = Pixels(kTexture, kTexture, kRed, kBlue);
    const auto sky = Sky(kSkyWidth, kSkyHeight, {0.9f, 0.8f, 0.6f});
    Publish("prism_test/render/albedo.png", albedo, kTexture, kTexture, 4, memtex::PixelType::UInt8, "srgb_texture");
    Publish("prism_test/render/sky.exr", sky, kSkyWidth, kSkyHeight, 3, memtex::PixelType::Float, "lin_rec709");
    WriteFile(dir / "albedo.png", albedo, kTexture, kTexture, 4, OIIO::TypeDesc::UINT8, "srgb_rec709_scene");
    WriteFile(dir / "sky.exr", sky, kSkyWidth, kSkyHeight, 3, OIIO::TypeDesc::FLOAT, nullptr);
    const auto memtexStage = WriteStage(dir / "memtex.usda", "memtex:/prism_test/render/albedo.png",
                                        "memtex:/prism_test/render/sky.exr");
    const auto fileStage = WriteStage(dir / "file.usda", "./albedo.png", "./sky.exr");
    for (auto const &[name, render] :
         {std::pair{std::string("sdk"), &RenderSdk}, std::pair{std::string("hydra"), &RenderHydra}}) {
        const auto fromMemory = render(memtexStage);
        const auto fromFiles = render(fileStage);
        WriteExr(dir / (name + "_memtex.exr"), fromMemory, kWidth, kHeight, 4);
        WriteExr(dir / (name + "_file.exr"), fromFiles, kWidth, kHeight, 4);
        std::cout << name << ": memtex " << Text(Left(fromMemory)) << " " << Text(Right(fromMemory))
                  << ", files " << Text(Left(fromFiles)) << " " << Text(Right(fromFiles)) << "\n";
        Require(Dominant(Left(fromMemory), 0) && Dominant(Right(fromMemory), 2),
                name + ": the memtex texture does not render red | blue");
        Require(fromMemory == fromFiles, name + ": the memtex render differs from the file render");
    }
}

// The material's texture (TARGET material) or the dome's (TARGET dome) is
// published again under the same name.
void Republish(std::filesystem::path const &dir, std::string const &target)
{
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
    std::filesystem::create_directories(dir);
    const bool dome = target == "dome";
    Require(dome || target == "material", "Unknown target " + target);
    const std::string base = "prism_test/republish_" + target + "/";
    const std::string albedo = base + "albedo.png", sky = base + "sky.exr";
    // Material: red, then green, then blue. Dome: a white panel under a red,
    // then green, then blue sky.
    auto publish = [&](int step) {
        const Rgba8 colors[] = {kRed, kGreen, kBlue};
        const std::array<float, 3> skies[] = {{1, 0.02f, 0.02f}, {0.02f, 1, 0.02f}, {0.02f, 0.02f, 1}};
        if (dome) {
            return Publish(sky, Sky(kSkyWidth, kSkyHeight, skies[step]), kSkyWidth, kSkyHeight, 3,
                           memtex::PixelType::Float, "lin_rec709");
        }
        return Publish(albedo, Pixels(kTexture, kTexture, colors[step], colors[step]), kTexture, kTexture, 4,
                       memtex::PixelType::UInt8, "srgb_texture");
    };
    if (dome) Publish(albedo, Pixels(kTexture, kTexture, {255, 255, 255}, {255, 255, 255}), kTexture, kTexture, 4,
                      memtex::PixelType::UInt8, "srgb_texture");
    else Publish(sky, Sky(kSkyWidth, kSkyHeight, {1, 1, 1}), kSkyWidth, kSkyHeight, 3, memtex::PixelType::Float,
                 "lin_rec709");
    publish(0);
    const auto stagePath = WriteStage(dir / "republish.usda", "memtex:/" + albedo, "memtex:/" + sky);
    auto check = [&](std::vector<float> const &image, int channel, std::string const &when) {
        std::cout << target << " " << when << ": " << Text(Left(image)) << " " << Text(Right(image)) << "\n";
        Require(Dominant(Left(image), channel) && Dominant(Right(image), channel),
                target + " " + when + ": expected channel " + std::to_string(channel) + " to dominate");
    };
    check(RenderSdk(stagePath), 0, "first render");
    publish(1);
    // A new renderer in the same process reads the new version.
    check(RenderSdk(stagePath), 1, "new renderer after a republish");
    CheckCacheBypass();

    // An open Hydra session: a host's ReloadResource of the unversioned URI,
    // and a republish alone (the delegate checks the resolver's modification
    // stamps of textures served from memory between frames).
    auto stage = UsdStage::Open(stagePath.string());
    Require(bool(stage), "Cannot open " + stagePath.string());
    Host host(stage);
    host.RenderToConvergence();
    check(host.Color(), 1, "open Hydra session");
    Require(Stat(host.Stats(), "memoryTextures") == 2, "the delegate does not watch the two memtex textures");
    auto renderUntil = [&](int channel) {
        const auto deadline = Clock::now() + std::chrono::seconds(120);
        std::vector<float> image;
        do {
            host.RenderToConvergence();
            image = host.Color();
            if (Dominant(Left(image), channel)) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        } while (Clock::now() < deadline);
        return image;
    };
    publish(2);
    host.ReloadTexture("memtex:/" + (dome ? sky : albedo));
    check(renderUntil(2), 2, "Hydra after ReloadResource");
    const int64_t reloads = Stat(host.Stats(), "memoryTextureReloads");
    publish(0);
    check(renderUntil(0), 0, "Hydra after a republish alone");
    Require(Stat(host.Stats(), "memoryTextureReloads") > reloads, "the republish was not seen by the stamp check");

    // Authoring the versioned URI is an ordinary USD edit: an older version
    // (held here so that it stays published) while the current one is blue.
    std::vector<float> image;
    const uint64_t version = publish(1);
    const memtex::TexturePtr held = memtex::Registry::global().find(dome ? sky : albedo, version);
    Require(bool(held), "memtex does not hold the green version");
    publish(2);
    check(renderUntil(2), 2, "Hydra after a second republish");
    const std::string pinned = memtex::MakeUri(dome ? sky : albedo, version);
    UsdAttribute attribute = dome ? stage->GetPrimAtPath(SdfPath("/World/Dome")).GetAttribute(TfToken("inputs:texture:file"))
                                  : stage->GetPrimAtPath(SdfPath("/World/Mat/Texture")).GetAttribute(TfToken("inputs:file"));
    Require(attribute && attribute.Set(SdfAssetPath(pinned)), "Cannot author " + pinned);
    image = renderUntil(1);
    check(image, 1, "Hydra after authoring " + pinned);
}

// 16-bit RGB, half RGBA and 8-bit grey-alpha pixels: memtex and file
// textures render alike in each front end.
void Formats(std::filesystem::path const &dir)
{
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
    std::filesystem::create_directories(dir);
    const int n = kTexture;
    std::vector<uint16_t> u16(size_t(n) * n * 3);
    std::vector<uint16_t> half(size_t(n) * n * 4);  // OIIO half bits
    std::vector<unsigned char> grey(size_t(n) * n * 2);
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            const size_t i = size_t(y) * n + x;
            const bool left = x < n / 2;
            u16[i * 3 + 0] = left ? 52000 : 3000;
            u16[i * 3 + 1] = uint16_t(1000 + 2000 * y);
            u16[i * 3 + 2] = left ? 4000 : 50000;
            const float h[4] = {left ? 0.8f : 0.05f, 0.1f + 0.02f * y, left ? 0.05f : 0.7f, 1.0f};
            for (int c = 0; c < 4; ++c) half[i * 4 + c] = Imath::half(h[c]).bits();
            grey[i * 2 + 0] = left ? 230 : 40;
            grey[i * 2 + 1] = 255;
        }
    struct Case {
        std::string name;
        std::function<void()> publish, write;
    };
    const std::vector<Case> cases = {
        {"u16_rgb", [&] { Publish("prism_test/formats/u16_rgb.png", u16, n, n, 3, memtex::PixelType::UInt16, ""); },
         [&] { WriteFile(dir / "u16_rgb.png", u16, n, n, 3, OIIO::TypeDesc::UINT16, "lin_rec709_scene"); }},
        {"half_rgba", [&] { Publish("prism_test/formats/half_rgba.exr", half, n, n, 4, memtex::PixelType::Half, ""); },
         [&] { WriteFile(dir / "half_rgba.exr", half, n, n, 4, OIIO::TypeDesc::HALF, nullptr); }},
        {"u8_grey_alpha", [&] { Publish("prism_test/formats/u8_grey_alpha.png", grey, n, n, 2, memtex::PixelType::UInt8, ""); },
         [&] { WriteFile(dir / "u8_grey_alpha.png", grey, n, n, 2, OIIO::TypeDesc::UINT8, "lin_rec709_scene"); }},
    };
    for (auto const &c : cases) {
        c.publish();
        c.write();
        const std::string extension = c.name == "half_rgba" ? ".exr" : ".png";
        const auto memtexStage = WriteStage(dir / (c.name + "_memtex.usda"),
                                            "memtex:/prism_test/formats/" + c.name + extension, "");
        const auto fileStage = WriteStage(dir / (c.name + "_file.usda"), "./" + c.name + extension, "");
        for (auto const &[front, render] :
             {std::pair{std::string("sdk"), &RenderSdk}, std::pair{std::string("hydra"), &RenderHydra}}) {
            const auto fromMemory = render(memtexStage);
            const auto fromFiles = render(fileStage);
            WriteExr(dir / (c.name + "_" + front + "_memtex.exr"), fromMemory, kWidth, kHeight, 4);
            WriteExr(dir / (c.name + "_" + front + "_file.exr"), fromFiles, kWidth, kHeight, 4);
            std::cout << c.name << " " << front << ": memtex " << Text(Left(fromMemory)) << " "
                      << Text(Right(fromMemory)) << "\n";
            Require(Left(fromMemory)[0] > 0.01, c.name + " " + front + ": the memtex texture renders black");
            Require(fromMemory == fromFiles, c.name + " " + front + ": the memtex render differs from the file render");
        }
    }
}

// 100 materials, each with a texture of its own served from memory: the
// delegate checks them between frames (reported: the check's duration), and
// a republish of one is picked up.
void Watch(std::filesystem::path const &dir)
{
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
    std::filesystem::create_directories(dir);
    constexpr int kCount = 100;
    std::ostringstream stage;
    stage << "#usda 1.0\n(\n    upAxis = \"Y\"\n)\ndef Xform \"World\"\n{\n"
          << "    def Camera \"Camera\"\n    {\n        float focalLength = 35\n"
          << "        float horizontalAperture = 41.4214\n        float verticalAperture = 20.7107\n"
          << "        double3 xformOp:translate = (0, 0, 2.6)\n"
          << "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
          << "    def DomeLight \"Dome\"\n    {\n        float inputs:intensity = 1\n    }\n";
    for (int i = 0; i < kCount; ++i) {
        const std::string name = "prism_test/watch/t" + std::to_string(i) + ".png";
        Publish(name, Pixels(kTexture, kTexture, kRed, kRed), kTexture, kTexture, 4, memtex::PixelType::UInt8,
                "srgb_texture");
        const double x0 = -1.6 + 3.2 * (i % 10) / 10.0, y0 = -0.8 + 1.6 * (i / 10) / 10.0;
        const double x1 = x0 + 0.3, y1 = y0 + 0.15;
        stage << "    def Mesh \"P" << i << "\" (prepend apiSchemas = [\"MaterialBindingAPI\"])\n    {\n"
              << "        point3f[] points = [(" << x0 << "," << y0 << ",0), (" << x1 << "," << y0 << ",0), (" << x1
              << "," << y1 << ",0), (" << x0 << "," << y1 << ",0)]\n"
              << "        int[] faceVertexCounts = [4]\n        int[] faceVertexIndices = [0,1,2,3]\n"
              << "        texCoord2f[] primvars:st = [(0,0), (1,0), (1,1), (0,1)] (interpolation = \"vertex\")\n"
              << "        rel material:binding = </World/M" << i << ">\n    }\n"
              << "    def Material \"M" << i << "\"\n    {\n"
              << "        token outputs:surface.connect = </World/M" << i << "/S.outputs:surface>\n"
              << "        def Shader \"S\"\n        {\n            uniform token info:id = \"UsdPreviewSurface\"\n"
              << "            color3f inputs:diffuseColor.connect = </World/M" << i << "/T.outputs:rgb>\n"
              << "            token outputs:surface\n        }\n"
              << "        def Shader \"T\"\n        {\n            uniform token info:id = \"UsdUVTexture\"\n"
              << "            asset inputs:file = @memtex:/" << name << "@\n"
              << "            float2 inputs:st.connect = </World/M" << i << "/R.outputs:result>\n"
              << "            float3 outputs:rgb\n        }\n"
              << "        def Shader \"R\"\n        {\n            uniform token info:id = \"UsdPrimvarReader_float2\"\n"
              << "            string inputs:varname = \"st\"\n            float2 outputs:result\n        }\n    }\n";
    }
    stage << "}\n";
    const auto stagePath = dir / "watch.usda";
    {
        std::ofstream out(stagePath);
        out << stage.str();
    }
    auto opened = UsdStage::Open(stagePath.string());
    Require(bool(opened), "Cannot open " + stagePath.string());
    Host host(opened);
    host.RenderToConvergence();
    Require(Stat(host.Stats(), "memoryTextures") == kCount,
            "the delegate watches " + std::to_string(Stat(host.Stats(), "memoryTextures")) + " textures");
    std::vector<double> checks;
    for (int frame = 0; frame < 200; ++frame) {
        host.Execute();
        checks.push_back(StatSeconds(host.Stats(), "memoryTextureCheckSeconds"));
    }
    std::sort(checks.begin(), checks.end());
    double sum = 0;
    for (double c : checks) sum += c;
    std::cout << "watch: " << kCount << " textures, check per frame: median " << checks[checks.size() / 2] * 1e6
              << " us, mean " << sum / checks.size() * 1e6 << " us, max " << checks.back() * 1e6 << " us\n";
    const int64_t reloads = Stat(host.Stats(), "memoryTextureReloads");
    Publish("prism_test/watch/t0.png", Pixels(kTexture, kTexture, kGreen, kGreen), kTexture, kTexture, 4,
            memtex::PixelType::UInt8, "srgb_texture");
    host.Execute();
    Require(Stat(host.Stats(), "memoryTextureReloads") == reloads + 1,
            "one republished texture did not cause exactly one reload");
    host.RenderToConvergence();
}

} // namespace

int main(int argc, char **argv)
{
    try {
        Require(argc >= 3, "usage: prism_memtex_test render DIR | republish DIR material|dome");
        const std::string mode = argv[1];
        if (const char *cache = std::getenv("PRISM_TEST_CACHE_DIR")) SetEnvironment("PRISM_CACHE_DIR", cache);
        if (mode == "render") Render(argv[2]);
        else if (mode == "formats") Formats(argv[2]);
        else if (mode == "watch") Watch(argv[2]);
        else if (mode == "republish") {
            Require(argc >= 4, "republish DIR material|dome");
            Republish(argv[2], argv[3]);
        } else throw std::runtime_error("Unknown mode " + mode);
        prism::usd::WaitForBackgroundWork();
        std::cout << "PASS\n";
        std::cout.flush();
        // Static destructors of the MDL SDK, TBB and OIDN are skipped on purpose.
        std::_Exit(0);
    } catch (std::exception const &error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        std::cerr.flush();
        std::_Exit(1);
    }
}
