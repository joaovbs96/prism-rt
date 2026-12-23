// Value edits of a material in an open Hydra session (compile mode auto). An
// edit of a folded value compiles the material folded with the values edited
// so far kept as arguments: later edits of those values, back to earlier ones
// too, bind arguments without a compilation, and an edit of a value not edited
// before compiles once more. After each edit the image equals, bit for bit, a
// fresh class mode engine's image of the same stage, and an engine that opens
// the edited stage in auto mode folds it again.
//   prism_hydra_edit_promotion <cpu|metal|vulkan> <edits|refold|failure|time>
// (a process each: sessions of one process share compiled materials)
#include <pxr/base/gf/matrix4d.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/sphere.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usdLux/domeLight.h>
#include <pxr/usd/usdLux/lightAPI.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include "reference_process.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <array>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

constexpr int kWidth = 64, kHeight = 48, kSamples = 8, kSeed = 7;

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

const SdfPath kSurfacePath("/World/Looks/Paint/Surface");

UsdStageRefPtr BuildStage()
{
    UsdStageRefPtr stage = UsdStage::CreateInMemory();
    UsdGeomSetStageUpAxis(stage, UsdGeomTokens->y);
    stage->DefinePrim(SdfPath("/World"), TfToken("Xform"));
    UsdGeomCamera camera = UsdGeomCamera::Define(stage, SdfPath("/World/Camera"));
    GfMatrix4d view;
    view.SetLookAt(GfVec3d(0, 0.8, 4), GfVec3d(0, 0, 0), GfVec3d(0, 1, 0));
    camera.AddTransformOp().Set(view.GetInverse());
    camera.GetFocalLengthAttr().Set(30.0f);
    camera.GetClippingRangeAttr().Set(GfVec2f(0.1f, 100.0f));
    UsdShadeMaterial material = UsdShadeMaterial::Define(stage, kSurfacePath.GetParentPath());
    UsdShadeShader surface = UsdShadeShader::Define(stage, kSurfacePath);
    surface.CreateIdAttr(VtValue(TfToken("ND_open_pbr_surface_surfaceshader")));
    auto add = [&](const char* name, float value) {
        surface.CreateInput(TfToken(name), SdfValueTypeNames->Float).Set(value);
    };
    surface.CreateInput(TfToken("base_color"), SdfValueTypeNames->Color3f).Set(GfVec3f(0.7f, 0.45f, 0.3f));
    add("specular_roughness", 0.4f);
    add("base_metalness", 0.0f);
    add("coat_weight", 0.0f);
    material.CreateSurfaceOutput(TfToken("mtlx")).ConnectToSource(
        surface.CreateOutput(TfToken("out"), SdfValueTypeNames->Token));
    UsdGeomSphere sphere = UsdGeomSphere::Define(stage, SdfPath("/World/Sphere"));
    sphere.CreateRadiusAttr(VtValue(1.0));
    UsdShadeMaterialBindingAPI::Apply(sphere.GetPrim()).Bind(material);
    UsdLuxDomeLight dome = UsdLuxDomeLight::Define(stage, SdfPath("/World/Dome"));
    UsdLuxLightAPI(dome.GetPrim()).CreateIntensityAttr(VtValue(0.6f));
    return stage;
}

std::string gDevice = "cpu";

std::unique_ptr<UsdImagingGLEngine> MakeEngine(const char* compileMode, float refoldDelay = 0.0f, int samples = kSamples)
{
    UsdImagingGLEngine::Parameters parameters;
    parameters.gpuEnabled = false;
    parameters.rendererPluginId = TfToken("HdPrismRendererPlugin");
    auto engine = std::make_unique<UsdImagingGLEngine>(parameters);
    if (engine->GetCurrentRendererId() != parameters.rendererPluginId)
        throw std::runtime_error("PrismRT plugin not loaded; check PXR_PLUGINPATH_NAME and DLL paths");
    engine->SetCameraPath(SdfPath("/World/Camera"));
    engine->SetRenderViewport(GfVec4d(0, 0, kWidth, kHeight));
    auto set = [&](const char* name, VtValue value) { engine->SetRendererSetting(TfToken(name), value); };
    set("prism:device:type", VtValue(TfToken(gDevice)));
    set("prism:sampling:samples", VtValue(samples));
    set("prism:materials:refoldDelay", VtValue(refoldDelay));
    set("prism:paths:maxDepth", VtValue(6));
    set("prism:sampling:seed", VtValue(kSeed));
    set("prism:sampling:adaptiveThreshold", VtValue(0.0f));
    set("prism:sampling:sampleClamp", VtValue(0.0f));
    set("prism:sampling:indirectClamp", VtValue(0.0f));
    set("prism:materials:compileMode", VtValue(std::string(compileMode)));
    // The CPU preview renders while the GPU prepares, so an image compared with a fresh engine's would
    // be a CPU or a GPU image depending on timing.
    set("prism:device:gpuPreparationPreview", VtValue(false));
    engine->SetEnablePresentation(false);
    engine->SetRendererAovs({HdAovTokens->color});
    return engine;
}

// Renders until `done` (default: converged).
void RenderUntil(UsdImagingGLEngine& engine, UsdStageRefPtr const& stage, std::function<bool()> const& done,
                 UsdTimeCode time = UsdTimeCode::Default())
{
    UsdImagingGLRenderParams params;
    params.enableSceneMaterials = true;
    params.enableSceneLights = true;
    params.frame = time;
    const auto start = std::chrono::steady_clock::now();
    do {
        engine.Render(stage->GetPseudoRoot(), params);
        if (std::chrono::steady_clock::now() - start > std::chrono::minutes(5))
            throw std::runtime_error("the delegate did not get there within 5 minutes");
        if (!done()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (!done());
}

// The colour (RGBA) once converged.
std::vector<float> Render(UsdImagingGLEngine& engine, UsdStageRefPtr const& stage,
                          UsdTimeCode time = UsdTimeCode::Default())
{
    RenderUntil(engine, stage, [&] { return engine.IsConverged(); }, time);
    HdRenderBuffer* buffer = engine.GetAovRenderBuffer(HdAovTokens->color);
    if (!buffer || buffer->GetFormat() != HdFormatFloat32Vec4 || buffer->GetWidth() != unsigned(kWidth) ||
        buffer->GetHeight() != unsigned(kHeight))
        throw std::runtime_error("missing or invalid colour AOV");
    buffer->Resolve();
    auto const* data = static_cast<float const*>(buffer->Map());
    std::vector<float> rgba(data, data + size_t(kWidth) * kHeight * 4);
    buffer->Unmap();
    // A preview-rendered image is a CPU image: it cannot be compared with a fresh engine's beyond noise.
    const VtDictionary stats = engine.GetRenderStats();
    for (const char* name : {"gpuPreviewHandovers", "gpuPreviewPasses"}) {
        const auto found = stats.find(name);
        if (found != stats.end() && found->second.IsHolding<int64_t>() && found->second.UncheckedGet<int64_t>() > 0)
            throw std::runtime_error("the CPU preparation preview rendered; the image is not comparable with a fresh engine's");
    }
    return rgba;
}

size_t Differing(std::vector<float> const& a, std::vector<float> const& b)
{
    if (a.size() != b.size()) return std::max(a.size(), b.size());
    size_t count = 0;
    for (size_t i = 0; i < a.size(); ++i) count += std::memcmp(&a[i], &b[i], sizeof(float)) != 0;
    return count;
}

double Mean(std::vector<float> const& rgba)
{
    double sum = 0;
    for (size_t i = 0; i < rgba.size(); i += 4) sum += rgba[i] + rgba[i + 1] + rgba[i + 2];
    return sum / double(std::max<size_t>(rgba.size() / 4 * 3, 1));
}

void SetEnvironment(const char* name, const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

int64_t Stat(UsdImagingGLEngine& engine, const char* name)
{
    const VtDictionary stats = engine.GetRenderStats();
    const auto found = stats.find(name);
    return found != stats.end() && found->second.IsHolding<int64_t>() ? found->second.UncheckedGet<int64_t>() : -1;
}

// The value edits of the edits scenario, in order; each is followed by a render that resolves it.
// keptWeightAtZero: after the edit a weight the material keeps as an argument (edited before) is 0.
struct EditStep {
    const char* what;
    std::function<void(UsdShadeShader&)> edit;
    int64_t compilations; // those of the build the edit caused
    bool keptWeightAtZero;
};

template <class T>
void SetInput(UsdShadeShader& surface, const char* name, T value)
{
    surface.GetInput(TfToken(name)).GetAttr().Set(value);
}

std::vector<EditStep> EditSteps()
{
    return {
        {"first edit", [](auto& s) { SetInput(s, "base_color", GfVec3f(0.2f, 0.5f, 0.3f)); }, 1, false},
        {"the same value again", [](auto& s) { SetInput(s, "base_color", GfVec3f(0.3f, 0.3f, 0.6f)); }, 0, false},
        // specular_roughness was edited with the first step (AfterFirstEdit): it binds.
        {"another value edited before", [](auto& s) { SetInput(s, "specular_roughness", 0.25f); }, 0, false},
        {"0 to 1, a value not edited before", [](auto& s) { SetInput(s, "coat_weight", 1.0f); }, 1, false},
        {"1 to 0.5", [](auto& s) { SetInput(s, "coat_weight", 0.5f); }, 0, false},
        {"0 to 1, another value not edited before", [](auto& s) { SetInput(s, "base_metalness", 1.0f); }, 1, false},
        {"back to an earlier value", [](auto& s) { SetInput(s, "base_metalness", 0.0f); }, 0, true},
        {"back to 0", [](auto& s) { SetInput(s, "coat_weight", 0.0f); }, 0, true},
    };
}

// After the first edit: a second session opens the edited stage (its first load folds: its folded
// compilations are returned), then this session edits specular_roughness, which it keeps from then on.
int64_t AfterFirstEdit(UsdStageRefPtr const& stage, UsdShadeShader& surface, UsdImagingGLEngine& engine)
{
    SetInput(surface, "specular_roughness", 0.55f); // a value the session does not render
    auto other = MakeEngine("auto");
    Render(*other, stage);
    const int64_t folded = Stat(*other, "materialFoldedCompilations");
    SetInput(surface, "specular_roughness", 0.4f);
    Render(engine, stage);
    return folded;
}

// The edits scenario's session after its first `count` steps, replayed from a new stage: the same
// programs, compiled with the same kept values.
std::vector<float> ReplayEdits(size_t count, int samples)
{
    UsdStageRefPtr stage = BuildStage();
    UsdShadeShader surface(stage->GetPrimAtPath(kSurfacePath));
    auto engine = MakeEngine("auto", 0.0f, samples);
    std::vector<float> image = Render(*engine, stage);
    const std::vector<EditStep> steps = EditSteps();
    for (size_t i = 0; i < count && i < steps.size(); ++i) {
        steps[i].edit(surface);
        image = Render(*engine, stage);
        if (i == 0) {
            AfterFirstEdit(stage, surface, *engine);
            image = Render(*engine, stage);
        }
    }
    return image;
}

// Per-channel means of an RGBA image.
std::array<double, 3> ChannelMeans(std::vector<float> const& rgba)
{
    std::array<double, 3> sums{};
    for (size_t i = 0; i + 3 < rgba.size(); i += 4)
        for (int c = 0; c < 3; ++c) sums[c] += rgba[i + c];
    for (auto& sum : sums) sum /= double(std::max<size_t>(rgba.size() / 4, 1));
    return sums;
}

} // namespace

int main(int argc, char** argv)
{
    // A reference image: a fresh session of the given compile mode renders the exported stage in this
    // process (reference_process.h).
    // --reference <device> <compile mode> <samples> <stage> <image>: a fresh session of the exported stage.
    if (argc == 7 && std::string(argv[1]) == "--reference") {
        try {
            gDevice = argv[2];
            UsdStageRefPtr stage = UsdStage::Open(argv[5]);
            if (!stage) throw std::runtime_error(std::string("cannot open ") + argv[5]);
            auto engine = MakeEngine(argv[3], 0.0f, std::atoi(argv[4]));
            prism_test::WriteImage(argv[6], Render(*engine, stage));
            return 0;
        } catch (std::exception const& error) {
            std::cerr << "FAILED (reference): " << error.what() << '\n';
            return 1;
        }
    }
    // --replay <device> <steps> <samples> <image>: the edits scenario's session after its first steps.
    if (argc == 6 && std::string(argv[1]) == "--replay") {
        try {
            gDevice = argv[2];
            prism_test::WriteImage(argv[5], ReplayEdits(size_t(std::atoi(argv[3])), std::atoi(argv[4])));
            return 0;
        } catch (std::exception const& error) {
            std::cerr << "FAILED (reference): " << error.what() << '\n';
            return 1;
        }
    }
    if (argc < 3) {
        std::cerr << "usage: prism_hydra_edit_promotion <cpu|metal|vulkan> <edits|refold|failure|time>\n";
        return 2;
    }
    gDevice = argv[1];
    const std::string scenario = argv[2];
    try {
        UsdStageRefPtr stage = BuildStage();
        UsdShadeShader surface(stage->GetPrimAtPath(kSurfacePath));
        auto set = [&](const char* name, auto value) { surface.GetInput(TfToken(name)).GetAttr().Set(value); };
        // Folding again: after the edit the program keeping the edited value renders, then the
        // folded program; the image equals a fresh session's of the edited stage. The next edit of
        // that value binds the program of before, which keeps it as an argument.
        if (scenario == "refold") {
            constexpr int kMany = 20000;
            auto session = MakeEngine("auto", 0.3f, kMany);
            RenderUntil(*session, stage, [&] { return Stat(*session, "completedSamples") > 0; });
            set("base_color", GfVec3f(0.65f, 0.4f, 0.25f));
            RenderUntil(*session, stage, [&] { return Stat(*session, "materialsForEditing") == 1; });
            const auto start = std::chrono::steady_clock::now();
            RenderUntil(*session, stage, [&] {
                return Stat(*session, "materialRefolds") == 1 && Stat(*session, "materialsForEditing") == 0;
            });
            std::cout << "folded again after "
                      << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() << " s"
                      << std::endl;
            session->SetRendererSetting(TfToken("prism:sampling:samples"), VtValue(kSamples));
            const std::vector<float> refolded = Render(*session, stage);
            check(Stat(*session, "materialsForEditing") == 0, "the refolded material is still compiled for editing");
            auto fresh = MakeEngine("auto");
            const std::vector<float> expected = Render(*fresh, stage);
            check(Differing(refolded, expected) == 0, "the refolded image differs from a fresh session's");
            set("base_color", GfVec3f(0.6f, 0.35f, 0.2f));
            Render(*session, stage);
            check(Stat(*session, "materialCompilations") == 0,
                  "an edit of the same value after folding again compiles (" +
                      std::to_string(Stat(*session, "materialCompilations")) + " compilations)");
        }
        // A scene that could not be prepared is left alone while an edited material waits to fold:
        // the material folds once an edit can be prepared.
        if (scenario == "failure") {
            constexpr float kDelay = 0.1f;
            auto session = MakeEngine("auto", 0.0f, 20000);
            auto snapshotError = [&] {
                const VtDictionary stats = session->GetRenderStats();
                const auto found = stats.find("snapshotError");
                return found != stats.end() && found->second.IsHolding<std::string>()
                    ? found->second.UncheckedGet<std::string>() : std::string();
            };
            RenderUntil(*session, stage, [&] { return Stat(*session, "completedSamples") > 0; });
            set("base_color", GfVec3f(0.65f, 0.4f, 0.25f));
            RenderUntil(*session, stage, [&] { return Stat(*session, "materialsForEditing") == 1; });
            SetEnvironment("PRISM_TEST_SNAPSHOT_FAILURE", "1");
            UsdGeomSphere sphere(stage->GetPrimAtPath(SdfPath("/World/Sphere")));
            sphere.GetRadiusAttr().Set(0.9);
            RenderUntil(*session, stage, [&] { return !snapshotError().empty(); });
            const int64_t failed = Stat(*session, "preparationGeneration");
            session->SetRendererSetting(TfToken("prism:materials:refoldDelay"), VtValue(kDelay));
            const auto start = std::chrono::steady_clock::now();
            const int64_t samples = Stat(*session, "completedSamples");
            RenderUntil(*session, stage, [&] {
                return Stat(*session, "preparationGeneration") != failed ||
                    (std::chrono::steady_clock::now() - start > std::chrono::duration<float>(10 * kDelay) &&
                     (Stat(*session, "completedSamples") > samples || session->IsConverged()));
            });
            check(Stat(*session, "preparationGeneration") == failed && !snapshotError().empty(),
                  "a scene that could not be prepared is prepared again without a change");
            check(Stat(*session, "materialsForEditing") == 1, "a material of a scene that could not be prepared folded");
            SetEnvironment("PRISM_TEST_SNAPSHOT_FAILURE", "");
            sphere.GetRadiusAttr().Set(0.8);
            RenderUntil(*session, stage, [&] {
                return snapshotError().empty() && Stat(*session, "materialsForEditing") == 0;
            });
        }
        // A step in time is not an edit.
        if (scenario == "time") {
            UsdAttribute roughness = surface.GetInput(TfToken("specular_roughness")).GetAttr();
            roughness.Set(0.35f, UsdTimeCode(1.0));
            roughness.Set(0.45f, UsdTimeCode(2.0));
            auto session = MakeEngine("auto");
            Render(*session, stage, UsdTimeCode(1.0));
            Render(*session, stage, UsdTimeCode(2.0));
            check(Stat(*session, "materialsForEditing") == 0, "a step in time compiles for editing");
            check(Stat(*session, "materialFoldedCompilations") == 1, "a step in time does not fold");
            set("base_color", GfVec3f(0.5f, 0.2f, 0.3f));
            Render(*session, stage, UsdTimeCode(2.0));
            check(Stat(*session, "materialsForEditing") == 1, "an edit at the same time does not compile for editing");
        }
        if (scenario == "edits") {
            auto engine = MakeEngine("auto");
            std::vector<float> previous = Render(*engine, stage);
            check(Mean(previous) > 1e-3, "black image");
            check(Stat(*engine, "materialFoldedCompilations") == 1, "the first load does not fold");
            const char* cache = std::getenv("PRISM_CACHE_DIR");
            const std::string base = cache && *cache ? cache : "edit_promotion";
            const std::filesystem::path files = base + "_reference_files", references = base + "_reference";
            std::filesystem::create_directories(files);
            const std::vector<EditStep> steps = EditSteps();
            for (size_t index = 0; index < steps.size(); ++index) {
                EditStep const& step = steps[index];
                step.edit(surface);
                const std::vector<float> image = Render(*engine, stage);
                const int64_t compilations = Stat(*engine, "materialCompilations");
                if (index == 0)
                    check(AfterFirstEdit(stage, surface, *engine) == 1, "a new session's first load does not fold");
                // The reference: the same session replayed in a process of its own, so its programs
                // are compiled anew with the same values kept as arguments. Only rounding may
                // differ (measured: at most a few 1e-7, relative rms about 1e-8).
                const std::vector<float> reference = prism_test::RunChild(
                    argv[0], {"--replay", gDevice, std::to_string(index + 1), std::to_string(kSamples)},
                    files / "replay.rgba", references);
                const prism_test::ImageDifference difference = prism_test::Difference(image, reference);
                std::cout << step.what << ": " << compilations << " compilation(s); vs the replayed session: "
                          << difference.differing << " values differ, max " << difference.maxAbs
                          << ", relative rms " << difference.relativeRms << std::endl;
                check(compilations == step.compilations, std::string(step.what) + ": unexpected compilations");
                check(difference.relativeRms <= 1e-6 && difference.maxAbs <= 1e-5,
                      std::string(step.what) + ": the image differs from the replayed session's beyond rounding");
                check(Differing(image, previous) > 0, std::string(step.what) + ": the edit changed nothing");
                // A weight kept as an argument at 0 leaves its layer in the program, where the folded
                // program a fresh session compiles drops it: the two sample some paths differently
                // (measured: relative rms 5.6e-3 at 8 samples, 1.9e-4 at 1024; same on every device)
                // for the same expectation. Their means agree within the noise at 1024 samples.
                if (step.keptWeightAtZero) {
                    constexpr int kMany = 1024;
                    const std::vector<float> kept = prism_test::RunChild(
                        argv[0], {"--replay", gDevice, std::to_string(index + 1), std::to_string(kMany)},
                        files / "replay_many.rgba", references);
                    const std::vector<float> folded = prism_test::RenderInChild(
                        argv[0], {gDevice, "auto", std::to_string(kMany)}, stage, files, references);
                    const auto keptMeans = ChannelMeans(kept), foldedMeans = ChannelMeans(folded);
                    double worst = 0;
                    for (int c = 0; c < 3; ++c)
                        worst = std::max(worst, std::abs(keptMeans[c] - foldedMeans[c]) / std::max(foldedMeans[c], 1e-6));
                    std::cout << "  vs a fresh folded session at " << kMany << " samples: means differ by " << worst
                              << " (relative, worst channel)" << std::endl;
                    check(worst <= 1e-3, std::string(step.what) + ": the kept-weight program's mean differs from the "
                                                                  "folded program's (" + std::to_string(worst) + ")");
                }
                previous = image;
            }
        }
    } catch (std::exception const& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "Edit promotion checks passed\n";
    return 0;
}
