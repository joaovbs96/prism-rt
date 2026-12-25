// Material AOVs in Hydra ("shader:<name>", docs/hydra.md) against the command line's --material-aov
// layers, and unknown values, switches in one session, edits and previews; the colour stays the same.
// Run by shader_aovs.cmake: argv: <device> <material_aovs.usda> <EXR with the layers>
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
    kHalf("shader:NG/Mul/in2"), kUnknown("shader:no_such_input"), kNoValue("shader:NG/Mul");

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

GfVec3f At(std::vector<float> const& values, int column)
{
    float const* v = values.data() + (size_t(kHeight / 2) * kWidth + column) * 3;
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

// A layer of the command line's EXR as the AOV holds it: three floats, a single value in all of them.
std::vector<float> Layer(OIIO::ImageBuf const& image, std::string const& name)
{
    OIIO::ImageSpec const& spec = image.spec();
    int channels[3] = {spec.channelindex(name + ".R"), spec.channelindex(name + ".G"), spec.channelindex(name + ".B")};
    if (channels[0] < 0) channels[0] = channels[1] = channels[2] = spec.channelindex(name + ".Y");
    if (channels[0] < 0 || spec.width != kWidth || spec.height != kHeight || spec.format != OIIO::TypeDesc::FLOAT)
        throw std::runtime_error("the command line's image has no float layer " + name);
    std::vector<float> values;
    for (int y = kHeight - 1; y >= 0; --y)
        for (int x = 0; x < kWidth; ++x)
            for (int channel : channels) values.push_back(image.getchannel(x, y, 0, channel));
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

    // Bound with the colour.
    auto engine = MakeEngine(device, {HdAovTokens->color, kBaseColor, kRoughness, kHalf});
    Render(*engine, stage);
    check(Shader(*engine, kBaseColor) == Layer(image, "base_color"), "base_color differs from --material-aov");
    check(Shader(*engine, kRoughness) == Layer(image, "specular_roughness"),
          "specular_roughness differs from --material-aov");
    check(Shader(*engine, kHalf) == Layer(image, "half"), "NG/Mul/in2 differs from --material-aov");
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
    UsdShadeShader(stage->GetPrimAtPath(SdfPath("/World/Looks/A/Surface")))
        .GetInput(TfToken("specular_roughness")).Set(0.75f);
    Render(*engine, stage);
    std::vector<float> const edited = Shader(*engine, kRoughness);
    check(At(edited, kColumnA) == GfVec3f(0.75f), "an edited roughness is not shown");
    check(At(edited, kColumnB) == At(roughness, kColumnB) && At(edited, kColumnC) == At(roughness, kColumnC),
          "an edit changed another material's roughness");
    check(Conversions(*engine) > conversions, "the edit is not in the count of converted materials");
    engine.reset();

    // The preview of a moved camera has the values too, beside the colour and alone. The moves are below
    // half a pixel, there and back.
    double x = 0.0;
    for (TfTokenVector const& aovs : {TfTokenVector{HdAovTokens->color, kRoughness}, TfTokenVector{kRoughness}}) {
        engine = MakeEngine(device, aovs);
        engine->SetRendererSetting(TfToken("prism:preview:refinementDelayMs"), VtValue(2000));
        Render(*engine, stage);
        int64_t const previews = Stat(*engine, "previewPublishes");
        stage->GetPrimAtPath(SdfPath("/World/Camera")).GetAttribute(TfToken("xformOp:translate"))
            .Set(GfVec3d(x = 0.1 - x, 0, 5));
        const auto start = std::chrono::steady_clock::now();
        do {
            RenderOnce(*engine, stage);
            if (std::chrono::steady_clock::now() - start > std::chrono::minutes(1))
                throw std::runtime_error("no preview after a camera move");
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        } while (Stat(*engine, "previewPublishes") == previews);
        std::vector<float> const preview = Shader(*engine, kRoughness);
        for (int column : {0, kColumnA, kColumnB, kColumnC})
            check(At(preview, column) == At(edited, column), "a preview shows " + TfStringify(At(preview, column)) +
                  " in column " + std::to_string(column) + ", not " + TfStringify(At(edited, column)));
    }

    // A session may end while a value compiles.
    engine->SetRendererAovs({TfToken("shader:coat_weight")});
    RenderOnce(*engine, stage);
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
