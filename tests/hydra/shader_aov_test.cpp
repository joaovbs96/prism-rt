// Material AOVs in Hydra ("shader:<name>", docs/hydra.md) against the command line's --material-aov
// layers, and unknown values, switches and stops in one session, edits and previews; the colour stays
// the same. Run by shader_aovs.cmake: argv: <device> <shader_aov_values.usda> <EXR with the layers>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/diagnosticMgr.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include <OpenImageIO/imagebuf.h>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

// The fixture's view: quads A, B and C in columns 1-5, 8-11 and 14-18.
constexpr int kWidth = 20, kHeight = 8, kColumnA = 3, kColumnB = 9, kColumnC = 16;

const TfToken kBaseColor("shader:base_color"), kRoughness("shader:specular_roughness"),
    kHalf("shader:NG/Mul/in2"), kUv("shader:NG/Image/texcoord"), kOrder("shader:NG/Place/operationorder"),
    kUnknown("shader:no_such_input"), kNoValue("shader:NG/Mul");

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

std::unique_ptr<UsdImagingGLEngine> MakeEngine(std::string const& device, TfTokenVector const& aovs)
{
    UsdImagingGLEngine::Parameters parameters;
    parameters.gpuEnabled = false;
    parameters.rendererPluginId = TfToken("HdPrismRendererPlugin");
    auto engine = std::make_unique<UsdImagingGLEngine>(parameters);
    if (engine->GetCurrentRendererId() != parameters.rendererPluginId)
        throw std::runtime_error("PrismRT plugin not loaded; check PXR_PLUGINPATH_NAME and DLL paths");
    engine->SetCameraPath(SdfPath("/World/Camera"));
    engine->SetRenderViewport(GfVec4d(0, 0, kWidth, kHeight));
    engine->SetRendererSetting(TfToken("prism:device:type"), VtValue(TfToken(device)));
    engine->SetRendererSetting(TfToken("prism:sampling:samples"), VtValue(8));
    engine->SetRendererSetting(TfToken("prism:sampling:adaptiveThreshold"), VtValue(0.0f));
    engine->SetRendererSetting(TfToken("prism:device:gpuPreparationPreview"), VtValue(false));
    engine->SetRendererSetting(TfToken("prism:materials:refoldDelay"), VtValue(0.0f));
    engine->SetEnablePresentation(false);
    if (!engine->SetRendererAovs(aovs)) throw std::runtime_error("the engine refused the AOVs");
    return engine;
}

void RenderOnce(UsdImagingGLEngine& engine, UsdStageRefPtr const& stage)
{
    UsdImagingGLRenderParams params;
    params.enableSceneMaterials = true;
    params.enableSceneLights = true;
    engine.Render(stage->GetPseudoRoot(), params);
}

void Render(UsdImagingGLEngine& engine, UsdStageRefPtr const& stage)
{
    const auto start = std::chrono::steady_clock::now();
    do {
        RenderOnce(engine, stage);
        if (std::chrono::steady_clock::now() - start > std::chrono::minutes(5))
            throw std::runtime_error("the delegate did not converge within 5 minutes");
        if (!engine.IsConverged()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (!engine.IsConverged());
}

// The AOV's floats, the bottom row first.
std::vector<float> Read(UsdImagingGLEngine& engine, TfToken const& aov, HdFormat format)
{
    HdRenderBuffer* buffer = engine.GetAovRenderBuffer(aov);
    if (!buffer || buffer->GetFormat() != format || buffer->GetWidth() != unsigned(kWidth) ||
        buffer->GetHeight() != unsigned(kHeight))
        throw std::runtime_error("missing or invalid AOV " + aov.GetString());
    buffer->Resolve();
    auto const* data = static_cast<float const*>(buffer->Map());
    std::vector<float> values(data, data + size_t(kWidth) * kHeight * HdGetComponentCount(format));
    buffer->Unmap();
    return values;
}
std::vector<float> Shader(UsdImagingGLEngine& engine, TfToken const& aov)
{
    return Read(engine, aov, HdFormatFloat32Vec3);
}
std::vector<float> Colour(UsdImagingGLEngine& engine) { return Read(engine, HdAovTokens->color, HdFormatFloat32Vec4); }

GfVec3f At(std::vector<float> const& values, int column, int row = kHeight / 2)
{
    float const* v = values.data() + (size_t(row) * kWidth + column) * 3;
    return {v[0], v[1], v[2]};
}

int64_t Stat(UsdImagingGLEngine& engine, char const* name)
{
    const VtDictionary stats = engine.GetRenderStats();
    auto const found = stats.find(name);
    return found != stats.end() && found->second.IsHolding<int64_t>() ? found->second.UncheckedGet<int64_t>() : -1;
}

// The materials converted for rendering since the session began.
int64_t Conversions(UsdImagingGLEngine& engine) { return Stat(engine, "materialConversionCalls"); }
// The materials compiled for AOVs since the session began, and whether a job compiles some now.
int64_t Compiles(UsdImagingGLEngine& engine) { return Stat(engine, "materialAovCompiles"); }
bool Compiling(UsdImagingGLEngine& engine) { return Stat(engine, "materialAovJobsRunning") > 0; }

// 0 as authored; the tests move it by less than half a pixel, there and back.
void SetCamera(UsdStageRefPtr const& stage, double x)
{
    stage->GetPrimAtPath(SdfPath("/World/Camera")).GetAttribute(TfToken("xformOp:translate")).Set(GfVec3d(x, 0, 5));
}

// Repeats `step` until `done`.
void Until(std::function<bool()> const& done, std::string const& what, std::function<void()> const& step = [] {})
{
    const auto start = std::chrono::steady_clock::now();
    do {
        step();
        if (std::chrono::steady_clock::now() - start > std::chrono::minutes(2)) throw std::runtime_error(what);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    } while (!done());
}

// A layer of the command line's EXR as the AOV holds it: three floats, a single value in all of them,
// two with a zero after them.
std::vector<float> Layer(OIIO::ImageBuf const& image, std::string const& name)
{
    OIIO::ImageSpec const& spec = image.spec();
    int channels[3] = {spec.channelindex(name + ".R"), spec.channelindex(name + ".G"), spec.channelindex(name + ".B")};
    if (channels[0] < 0) channels[0] = channels[1] = channels[2] = spec.channelindex(name + ".Y");
    if (const int x = spec.channelindex(name + ".X"); x >= 0) channels[0] = x, channels[2] = -1;
    if (channels[0] < 0 || spec.width != kWidth || spec.height != kHeight || spec.format != OIIO::TypeDesc::FLOAT)
        throw std::runtime_error("the command line's image has no float layer " + name);
    std::vector<float> values;
    for (int y = kHeight - 1; y >= 0; --y)
        for (int x = 0; x < kWidth; ++x)
            for (int channel : channels) values.push_back(channel < 0 ? 0.0f : image.getchannel(x, y, 0, channel));
    return values;
}

// The warnings of its lifetime.
class Warnings final : public TfDiagnosticMgr::Delegate {
public:
    Warnings() { TfDiagnosticMgr::GetInstance().AddDelegate(this); }
    ~Warnings() override { TfDiagnosticMgr::GetInstance().RemoveDelegate(this); }
    void IssueError(TfError const&) override {}
    void IssueFatalError(TfCallContext const&, std::string const&) override {}
    void IssueStatus(TfStatus const&) override {}
    void IssueWarning(TfWarning const& warning) override
    {
        std::lock_guard lock(m_mutex);
        m_text += warning.GetCommentary() + '\n';
    }
    std::string text() const
    {
        std::lock_guard lock(m_mutex);
        return m_text;
    }

private:
    mutable std::mutex m_mutex;
    std::string m_text;
};

#ifndef _WIN32
// Shows a value for the first time while the process exits, which compiles nothing any more
// (core/exit_guard.h): no warning may say that no material has it. An exit of Windows ends the threads.
void ShowAtExit(UsdStageRefPtr const& stage)
{
    static UsdStageRefPtr shown = stage;
    static std::unique_ptr<UsdImagingGLEngine> engine = MakeEngine("cpu", {HdAovTokens->color});
    Render(*engine, shown);
    // On a thread of its own: the main thread's thread_local objects are gone by then.
    std::atexit([] {
        std::thread([] {
            Warnings warnings;
            engine->SetRendererAovs({kBaseColor});
            // The render may never converge now.
            auto const start = std::chrono::steady_clock::now();
            do {
                RenderOnce(*engine, shown);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            } while (!engine->IsConverged() && std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
            check(Compiles(*engine) == 0, "a value compiles while the process exits");
            check(warnings.text().find("no material of the scene has the source") == std::string::npos,
                  "a false warning at exit: " + warnings.text());
            engine.reset();
            shown.Reset();
        }).join();
        if (failures) std::_Exit(1);
    });
}
#endif

void Test(std::string const& device, std::string const& scene, std::string const& exr)
{
    OIIO::ImageBuf image(exr);
    if (!image.read(0, 0, true, OIIO::TypeDesc::FLOAT)) throw std::runtime_error("cannot read " + exr);
    UsdStageRefPtr const stage = UsdStage::Open(scene);
    if (!stage) throw std::runtime_error("cannot open " + scene);

    // The colour of a session that never shows a material AOV.
    auto plain = MakeEngine(device, {HdAovTokens->color});
    Render(*plain, stage);
    std::vector<float> const colour = Colour(*plain);
    plain.reset();

    // Bound with the colour: one compile of each material for all values.
    auto engine = MakeEngine(device, {HdAovTokens->color, kBaseColor, kRoughness, kHalf, kUv, kOrder});
    Render(*engine, stage);
    check(Compiles(*engine) == 3, "the values of 3 materials took " + std::to_string(Compiles(*engine)) + " compiles");
    check(Shader(*engine, kBaseColor) == Layer(image, "base_color"), "base_color differs from --material-aov");
    check(Shader(*engine, kRoughness) == Layer(image, "specular_roughness"),
          "specular_roughness differs from --material-aov");
    check(Shader(*engine, kHalf) == Layer(image, "half"), "NG/Mul/in2 differs from --material-aov");
    check(Shader(*engine, kUv) == Layer(image, "uv"), "NG/Image/texcoord differs from --material-aov");
    check(Shader(*engine, kOrder) == Layer(image, "order") && At(Shader(*engine, kOrder), kColumnA) == GfVec3f(1),
          "NG/Place/operationorder differs from --material-aov");
    for (TfToken const& aov : {kBaseColor, kUv}) {
        std::vector<float> const values = Shader(*engine, aov);
        check(At(values, kColumnA, 2) != At(values, kColumnA, 5) && At(values, kColumnA) != At(values, kColumnA + 1),
              aov.GetString() + " does not differ per row and column");
    }
    check(Colour(*engine) == colour, "the colour differs with material AOVs bound");
    std::vector<float> const roughness = Shader(*engine, kRoughness);
    check(At(roughness, 0) == GfVec3f(0) && At(roughness, kColumnA) == GfVec3f(0.3f) &&
              GfIsClose(At(roughness, kColumnB), GfVec3f(0.2f), 1e-6) &&
              GfIsClose(At(roughness, kColumnC), GfVec3f(0.6f), 1e-6),
          "the roughness is not the materials' own");

    // Switching in one session, also before a view converged. The switch compiles no material.
    int64_t const conversions = Conversions(*engine);
    check(conversions >= 0, "no materialConversionCalls statistic");
    engine->SetRendererAovs({HdAovTokens->color});
    RenderOnce(*engine, stage);
    engine->SetRendererAovs({kBaseColor});
    RenderOnce(*engine, stage);
    engine->SetRendererAovs({kRoughness});
    Render(*engine, stage);
    check(Shader(*engine, kRoughness) == roughness, "the roughness differs after a switch");
    engine->SetRendererAovs({HdAovTokens->color});
    Render(*engine, stage);
    check(Colour(*engine) == colour, "the colour differs after material AOVs were shown");
    check(Compiles(*engine) == 3, "a switch back to a value compiled it again");

    // A value no material has, and one that is no value.
    Warnings warnings;
    engine->SetRendererAovs({kUnknown});
    Render(*engine, stage);
    check(Shader(*engine, kUnknown) == std::vector<float>(size_t(kWidth) * kHeight * 3, 0.0f),
          "a value that no material has is not 0");
    check(warnings.text().find("'shader:no_such_input'") != std::string::npos,
          "no warning names the unknown value:\n" + warnings.text());
    engine->SetRendererAovs({kNoValue});
    Render(*engine, stage);
    std::vector<float> const noValue = Shader(*engine, kNoValue);
    check(std::isnan(At(noValue, kColumnB)[0]) && std::isnan(At(noValue, kColumnB)[2]) &&
              At(noValue, kColumnA) == GfVec3f(0) && At(noValue, 0) == GfVec3f(0),
          "a value that cannot be computed is not NaN on its materials alone");
    check(warnings.text().find("/World/Looks/B: output 'NG/Mul'") != std::string::npos,
          "no warning names the material:\n" + warnings.text());
    check(Conversions(*engine) == conversions, "a material AOV compiled materials again");

    // An edited material, the others unchanged.
    engine->SetRendererAovs({kRoughness});
    Render(*engine, stage);
    int64_t const compiles = Compiles(*engine);
    UsdShadeShader(stage->GetPrimAtPath(SdfPath("/World/Looks/A/Surface")))
        .GetInput(TfToken("specular_roughness")).Set(0.75f);
    Render(*engine, stage);
    std::vector<float> const edited = Shader(*engine, kRoughness);
    check(At(edited, kColumnA) == GfVec3f(0.75f), "an edited roughness is not shown");
    check(At(edited, kColumnB) == At(roughness, kColumnB) && At(edited, kColumnC) == At(roughness, kColumnC),
          "an edit changed another material's roughness");
    check(Conversions(*engine) > conversions, "the edit is not in the count of converted materials");
    check(Compiles(*engine) == compiles + 1, "an edit compiled the values of more than its material");
    engine.reset();

    // Camera moves stop the render while a value compiles beside one that is ready: none starts it again,
    // however few of them come before the compile ends.
    engine = MakeEngine(device, {HdAovTokens->color, kRoughness});
    Render(*engine, stage);
    engine->SetRendererAovs({HdAovTokens->color, kRoughness, kBaseColor});
    double x = 0.0;
    Until([&] { return Compiles(*engine) > 3 && !Compiling(*engine); }, "no job compiles a new value", [&] {
        SetCamera(stage, x = 0.1 - x);
        RenderOnce(*engine, stage);
    });
    SetCamera(stage, x = 0.0);
    Render(*engine, stage);
    check(Compiles(*engine) == 6, "a stopped render took " + std::to_string(Compiles(*engine)) + " compiles, not 6");
    check(Shader(*engine, kBaseColor) == Layer(image, "base_color"), "base_color differs after stopped renders");
    engine.reset();

    // The preview of a moved camera has the final values, beside the colour and alone.
    for (TfTokenVector const& aovs : {TfTokenVector{HdAovTokens->color, kBaseColor}, TfTokenVector{kBaseColor}}) {
        engine = MakeEngine(device, aovs);
        engine->SetRendererSetting(TfToken("prism:preview:refinementDelayMs"), VtValue(2000));
        engine->SetRendererSetting(TfToken("prism:preview:minScale"), VtValue(1.0f));
        Render(*engine, stage);
        int64_t const previews = Stat(*engine, "previewPublishes");
        SetCamera(stage, x = 0.1 - x);
        Until([&] { return Stat(*engine, "previewPublishes") != previews; }, "no preview after a camera move",
              [&] { RenderOnce(*engine, stage); });
        std::vector<float> const preview = Shader(*engine, kBaseColor);
        check(!engine->IsConverged(), "no preview was read");
        Render(*engine, stage);
        check(preview == Shader(*engine, kBaseColor), "a preview's base_color differs from the final one");
    }

    // A session may end while values compile: the job ends on its own.
    auto other = MakeEngine(device, {HdAovTokens->color});
    Render(*other, stage);
    int64_t const started = Compiles(*engine);
    engine->SetRendererAovs({TfToken("shader:coat_color"), TfToken("shader:coat_roughness"), TfToken("shader:sheen")});
    Until([&] { return Compiles(*engine) > started; }, "no job compiles new values",
          [&] { RenderOnce(*engine, stage); });
    engine.reset();
    Until([&] { return !Compiling(*other); }, "the job of a closed session does not end");
#ifndef _WIN32
    ShowAtExit(stage);
#endif
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 4) {
        std::cerr << "usage: prism_hydra_shader_aov_test <cpu|vulkan|metal> <scene> <EXR of the command line>\n";
        return 2;
    }
    try {
        Test(argv[1], argv[2], argv[3]);
    } catch (std::exception const& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    if (failures) return 1;
    std::cout << "Hydra material AOVs: all checks passed\n";
    return 0;
}
