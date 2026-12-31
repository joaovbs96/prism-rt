// Edits of dispersive glass in an open session with the caustic pass
// (prism:paths:causticPass) on one render device: the Abbe number, the
// dispersion switched off and on again, and the IOR. The pass weighs its light
// paths by the IOR in the material's record (GpuMaterial::textures2), apart
// from the material's own arguments: each edit must refresh both. After every
// edit the image differs from the one before and equals, bit for bit, a new
// delegate's of the same stage. On Metal's shader converter path both may
// differ by rounding.
// With a second scene, moves of its glass ball under a distant light: the light
// paths start on the scene's box, which follows the ball out of its old place.
//   prism_hydra_dispersion_edit <cpu|vulkan|metal> <caustic_prism.usda> [<caustic_sun.usda>]
#include <pxr/base/gf/vec4d.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/xformCommonAPI.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef PRISM_TEST_METAL
#include "device/metal/metal_spirv_cross.h"
#endif

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

constexpr int kWidth = 48, kHeight = 48, kSamples = 32, kSeed = 7;

std::string g_device;
int failures = 0;

void Fail(std::string const& message)
{
    std::printf("FAILED: %s\n", message.c_str());
    ++failures;
}

double Stat(VtDictionary const& stats, const char* name)
{
    auto found = stats.find(name);
    if (found == stats.end()) return 0.0;
    VtValue const& v = found->second;
    if (v.IsHolding<double>()) return v.UncheckedGet<double>();
    if (v.IsHolding<float>()) return v.UncheckedGet<float>();
    if (v.IsHolding<int>()) return v.UncheckedGet<int>();
    if (v.IsHolding<int64_t>()) return double(v.UncheckedGet<int64_t>());
    if (v.IsHolding<uint64_t>()) return double(v.UncheckedGet<uint64_t>());
    return 0.0;
}

std::unique_ptr<UsdImagingGLEngine> MakeEngine(char const* causticPass)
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
    set("prism:device:type", VtValue(TfToken(g_device)));
    // The CPU preview's image, while a GPU prepares, would depend on timing.
    set("prism:device:gpuPreparationPreview", VtValue(false));
    set("prism:sampling:samples", VtValue(kSamples));
    set("prism:sampling:seed", VtValue(kSeed));
    set("prism:sampling:adaptiveThreshold", VtValue(0.0f));
    set("prism:sampling:indirectClamp", VtValue(0.0f));
    set("prism:paths:causticPass", VtValue(std::string(causticPass)));
    // No denoising: it would hide differences.
    set("prism:denoise:enabled", VtValue(false));
    engine->SetEnablePresentation(false);
    engine->SetRendererAovs({HdAovTokens->color});
    return engine;
}

// The colour (RGBA) once the edited scene has converged.
std::vector<float> Render(UsdImagingGLEngine& engine, UsdStageRefPtr const& stage)
{
    UsdImagingGLRenderParams params;
    params.enableSceneMaterials = true;
    params.enableSceneLights = true;
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        engine.Render(stage->GetPseudoRoot(), params);
        const VtDictionary stats = engine.GetRenderStats();
        const bool current = Stat(stats, "displayedGeneration") >= Stat(stats, "preparationGeneration") &&
            Stat(stats, "preparationPending") == 0.0;
        if (current && engine.IsConverged()) break;
        if (std::chrono::steady_clock::now() - start > std::chrono::minutes(5))
            throw std::runtime_error("the delegate did not converge within 5 minutes");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    HdRenderBuffer* buffer = engine.GetAovRenderBuffer(HdAovTokens->color);
    if (!buffer || buffer->GetFormat() != HdFormatFloat32Vec4 || buffer->GetWidth() != unsigned(kWidth) ||
        buffer->GetHeight() != unsigned(kHeight))
        throw std::runtime_error("missing or invalid colour AOV");
    buffer->Resolve();
    auto const* data = static_cast<float const*>(buffer->Map());
    std::vector<float> rgba(data, data + size_t(kWidth) * kHeight * 4);
    buffer->Unmap();
    return rgba;
}

// The Metal shader converter's code may round differently once an edit left the
// materials in another order than a new delegate's.
bool RoundsAfterEdits()
{
#ifdef PRISM_TEST_METAL
    if (g_device == "metal") return !prism::device::metal::UsesSpirvCrossPath();
#endif
    return false;
}

// Relative to the image: its values are far from 1.
double Nrmse(std::vector<float> const& a, std::vector<float> const& b)
{
    double squared = 0.0, reference = 0.0;
    for (size_t i = 0; i < b.size(); ++i) {
        const double d = double(a[i]) - double(b[i]);
        squared += d * d;
        reference += double(b[i]) * double(b[i]);
    }
    if (!(reference > 0.0)) throw std::runtime_error("a black image");
    return std::sqrt(squared / reference);
}

void Moves(char const* path)
{
    UsdStageRefPtr stage = UsdStage::Open(path);
    if (!stage) throw std::runtime_error(std::string("cannot open ") + path);
    stage->SetEditTarget(stage->GetSessionLayer());
    UsdGeomXformCommonAPI ball(stage->GetPrimAtPath(SdfPath("/World/Glass")));
    auto engine = MakeEngine("on");
    std::vector<float> shown = Render(*engine, stage);
    if (Render(*MakeEngine("off"), stage) == shown) Fail("the caustic pass does not run with a distant light");
    // Above the scene, back, and past the floor's edge towards the light.
    for (GfVec3d const& to : {GfVec3d(-0.5, 1.6, 0.2), GfVec3d(-0.5, 0.6, 0.0), GfVec3d(0.4, 1.2, 1.0)}) {
        if (!ball.SetTranslate(to)) throw std::runtime_error("cannot move the ball");
        const std::vector<float> updated = Render(*engine, stage);
        const std::vector<float> fresh = Render(*MakeEngine("on"), stage);
        if (updated == shown) Fail("a move did not change the image");
        if (updated != fresh)
            Fail("a move: the image differs from a new delegate's (NRMSE " + std::to_string(Nrmse(updated, fresh)) + ")");
        else
            std::printf("ok: a move to height %g\n", to[1]);
        shown = updated;
    }
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 3 && argc != 4) {
        std::cerr << "usage: prism_hydra_dispersion_edit <cpu|vulkan|metal> <caustic_prism.usda> [<caustic_sun.usda>]\n";
        return 2;
    }
    g_device = argv[1];
    try {
        UsdStageRefPtr stage = UsdStage::Open(argv[2]);
        if (!stage) throw std::runtime_error(std::string("cannot open ") + argv[2]);
        stage->SetEditTarget(stage->GetSessionLayer());
        UsdShadeShader glass(stage->GetPrimAtPath(SdfPath("/World/Looks/Glass/Surface")));
        auto engine = MakeEngine("on");
        std::vector<float> shown = Render(*engine, stage);
        if (Render(*MakeEngine("off"), stage) == shown) Fail("the caustic pass does not run");
        struct Edit {
            char const* name;
            char const* input;
            float value;
        };
        const Edit edits[] = {
            {"a larger Abbe number", "transmission_dispersion_abbe_number", 40.0f},
            {"no dispersion", "transmission_dispersion_scale", 0.0f},
            {"dispersion again", "transmission_dispersion_scale", 1.0f},
            {"a smaller Abbe number", "transmission_dispersion_abbe_number", 10.0f},
            {"another IOR", "specular_ior", 1.6f},
        };
        for (Edit const& edit : edits) {
            UsdShadeInput input = glass.GetInput(TfToken(edit.input));
            if (!input) throw std::runtime_error(std::string("no input ") + edit.input);
            input.Set(edit.value);
            const std::vector<float> updated = Render(*engine, stage);
            const std::vector<float> fresh = Render(*MakeEngine("on"), stage);
            const double difference = Nrmse(updated, fresh);
            if (updated == shown) Fail(std::string(edit.name) + " did not change the image");
            if (updated != fresh && !(RoundsAfterEdits() && difference <= 1e-5))
                Fail(std::string(edit.name) + ": the image differs from a new delegate's (NRMSE " +
                     std::to_string(difference) + ")");
            else
                std::printf("ok: %s%s\n", edit.name, updated == fresh ? "" : " (rounding only)");
            shown = updated;
        }
        if (argc == 4) Moves(argv[3]);
    } catch (std::exception const& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    return failures ? 1 : 0;
}
