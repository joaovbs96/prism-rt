// Materials follow incremental Hydra edits. In one open session a value edit of a template argument, a
// texture connected to a material input and disconnected again, a changed topology (a prim added, a prim
// removed) and a rebinding are applied to a stage. After every edit the image of the updated session equals
// a fresh engine's image of the same stage. On a GPU device the session also plans a new material set for a
// structural edit, and a further session of the process that replays the edits ("warm relink") finds its
// compute kernels in the shader cache (its log shows no kernel compile) and converges within a generous
// limit (argument 4, seconds) that only catches a hang. The limit applies to that replay alone: earlier
// replays may still compile kernels, at the speed of a loaded machine. On a CPU implementation of Vulkan
// (lavapipe) the time limit is not checked.
//   argv: <device: vulkan|metal|cpu> <texture> [<time limit seconds>]
//   prism_hydra_material_edit_cpu, prism_hydra_material_edit_vulkan, prism_hydra_material_edit_callables_vulkan
// `--callables` and `--background-kernel` (Vulkan): a first image from callables while the compute kernel
// compiles, an intensity edit, and the kernel taking over (prism_hydra_background_kernel_vulkan).
// `--after <first stage> <stage>`: a stage opened after another one equals a fresh process's image
// (prism_hydra_custom_surface_next_stage).
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/sphere.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usdLux/distantLight.h>
#include <pxr/usd/usdLux/domeLight.h>
#include <pxr/usd/usdLux/lightAPI.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include "cerr_capture.h"
#include "reference_process.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <sstream>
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

std::string gDevice = "vulkan";
std::string gTexture;
double gBudgetSeconds = 300.0;
// Set when the Vulkan device reports a CPU implementation (lavapipe): its relink times measure the
// host's shader compiler and CPU load, not the relink, so the time limit is not checked there.
bool gSoftwareDevice = false;

const SdfPath kLooks("/World/Looks");
const SdfPath kSpheres("/World/Spheres");

// The authored value of one OpenPBR input of a material.
void SetValue(UsdStageRefPtr const& stage, std::string const& material, const char* input, VtValue const& value)
{
    UsdShadeShader shader(stage->GetPrimAtPath(kLooks.AppendChild(TfToken(material)).AppendChild(TfToken("Surface"))));
    UsdShadeInput in = shader.GetInput(TfToken(input));
    if (!in) throw std::runtime_error("no input " + std::string(input) + " on " + material);
    in.GetAttr().Set(value);
}

UsdShadeShader DefineMaterial(UsdStageRefPtr const& stage, std::string const& name, GfVec3f const& base,
                              float roughness, float metalness, float coat, float transmission)
{
    const SdfPath path = kLooks.AppendChild(TfToken(name));
    UsdShadeMaterial material = UsdShadeMaterial::Define(stage, path);
    UsdShadeShader surface = UsdShadeShader::Define(stage, path.AppendChild(TfToken("Surface")));
    surface.CreateIdAttr(VtValue(TfToken("ND_open_pbr_surface_surfaceshader")));
    surface.CreateInput(TfToken("base_color"), SdfValueTypeNames->Color3f).Set(base);
    surface.CreateInput(TfToken("specular_roughness"), SdfValueTypeNames->Float).Set(roughness);
    surface.CreateInput(TfToken("base_metalness"), SdfValueTypeNames->Float).Set(metalness);
    if (coat > 0) surface.CreateInput(TfToken("coat_weight"), SdfValueTypeNames->Float).Set(coat);
    if (transmission > 0) surface.CreateInput(TfToken("transmission_weight"), SdfValueTypeNames->Float).Set(transmission);
    material.CreateSurfaceOutput(TfToken("mtlx")).ConnectToSource(
        surface.CreateOutput(TfToken("out"), SdfValueTypeNames->Token));
    return surface;
}

void DefineSphere(UsdStageRefPtr const& stage, std::string const& name, double x, std::string const& material)
{
    UsdGeomSphere sphere = UsdGeomSphere::Define(stage, kSpheres.AppendChild(TfToken(name)));
    sphere.CreateRadiusAttr(VtValue(0.45));
    GfMatrix4d place;
    place.SetTranslate(GfVec3d(x, 0.5, 0));
    UsdGeomXformable(sphere.GetPrim()).AddTransformOp().Set(place);
    UsdShadeMaterialBindingAPI::Apply(sphere.GetPrim()).Bind(
        UsdShadeMaterial(stage->GetPrimAtPath(kLooks.AppendChild(TfToken(material)))));
}

// Two materials of one structure (a template: only their values differ), a metal and a coat; a sphere each.
UsdStageRefPtr BuildStage()
{
    UsdStageRefPtr stage = UsdStage::CreateInMemory();
    UsdGeomSetStageUpAxis(stage, UsdGeomTokens->y);
    stage->DefinePrim(SdfPath("/World"), TfToken("Xform"));
    UsdGeomCamera camera = UsdGeomCamera::Define(stage, SdfPath("/World/Camera"));
    GfMatrix4d view;
    view.SetLookAt(GfVec3d(0, 1.6, 6.5), GfVec3d(0, 0.5, 0), GfVec3d(0, 1, 0));
    camera.AddTransformOp().Set(view.GetInverse());
    camera.GetFocalLengthAttr().Set(24.0f);
    camera.GetClippingRangeAttr().Set(GfVec2f(0.1f, 100.0f));
    DefineMaterial(stage, "Clay", GfVec3f(0.7f, 0.45f, 0.3f), 0.5f, 0, 0, 0);
    DefineMaterial(stage, "Teal", GfVec3f(0.2f, 0.55f, 0.55f), 0.35f, 0, 0, 0);
    DefineMaterial(stage, "Gold", GfVec3f(0.95f, 0.75f, 0.45f), 0.25f, 1, 0, 0);
    DefineMaterial(stage, "Lacquer", GfVec3f(0.2f, 0.35f, 0.7f), 0.4f, 0, 1, 0);
    DefineSphere(stage, "Clay", -2.1, "Clay");
    DefineSphere(stage, "Teal", -0.7, "Teal");
    DefineSphere(stage, "Gold", 0.7, "Gold");
    DefineSphere(stage, "Lacquer", 2.1, "Lacquer");
    UsdLuxDomeLight dome = UsdLuxDomeLight::Define(stage, SdfPath("/World/Dome"));
    UsdLuxLightAPI(dome.GetPrim()).CreateIntensityAttr(VtValue(0.6f));
    UsdLuxDistantLight key = UsdLuxDistantLight::Define(stage, SdfPath("/World/Key"));
    UsdLuxLightAPI(key.GetPrim()).CreateIntensityAttr(VtValue(2.0f));
    GfMatrix4d aim;
    aim.SetRotate(GfRotation(GfVec3d(1, 0, 0), -40.0));
    UsdGeomXformable(key.GetPrim()).AddTransformOp().Set(aim);
    return stage;
}

std::unique_ptr<UsdImagingGLEngine> MakeEngine()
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
    set("prism:sampling:samples", VtValue(kSamples));
    set("prism:paths:maxDepth", VtValue(6));
    set("prism:sampling:seed", VtValue(kSeed));
    set("prism:sampling:adaptiveThreshold", VtValue(0.0f));
    set("prism:sampling:sampleClamp", VtValue(0.0f));
    // The CPU preview renders while the GPU prepares, so an image compared with a fresh engine's would
    // be a CPU or a GPU image depending on timing.
    set("prism:device:gpuPreparationPreview", VtValue(false));
    engine->SetEnablePresentation(false);
    engine->SetRendererAovs({HdAovTokens->color});
    return engine;
}

struct Frame {
    std::vector<float> rgba;
    std::string log;
    double seconds = 0; // from the call to the converged image
    VtDictionary stats;
};

// The colour (RGBA) once converged; `log` receives what the renderer wrote to std::cerr meanwhile.
int64_t Stat(VtDictionary const& stats, const char* name);

Frame Render(UsdImagingGLEngine& engine, UsdStageRefPtr const& stage)
{
    Frame frame;
    prism_test::ScopedCerrCapture captured;
    UsdImagingGLRenderParams params;
    params.enableSceneMaterials = true;
    params.enableSceneLights = true;
    const auto start = std::chrono::steady_clock::now();
    do {
        engine.Render(stage->GetPseudoRoot(), params);
        if (std::chrono::steady_clock::now() - start > std::chrono::minutes(5))
            throw std::runtime_error("the delegate did not converge within 5 minutes");
        if (!engine.IsConverged()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (!engine.IsConverged());
    frame.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    HdRenderBuffer* buffer = engine.GetAovRenderBuffer(HdAovTokens->color);
    if (!buffer || buffer->GetFormat() != HdFormatFloat32Vec4 || buffer->GetWidth() != unsigned(kWidth) ||
        buffer->GetHeight() != unsigned(kHeight))
        throw std::runtime_error("missing or invalid colour AOV");
    buffer->Resolve();
    auto const* data = static_cast<float const*>(buffer->Map());
    frame.rgba.assign(data, data + size_t(kWidth) * kHeight * 4);
    buffer->Unmap();
    frame.stats = engine.GetRenderStats();
    if (Stat(frame.stats, "gpuPreviewHandovers") > 0 || Stat(frame.stats, "gpuPreviewPasses") > 0)
        throw std::runtime_error("the CPU preparation preview rendered; the image is not comparable with a fresh engine's");
    frame.log = captured.End();
    if (frame.log.find(" is a CPU implementation") != std::string::npos) gSoftwareDevice = true;
    return frame;
}

int64_t Stat(VtDictionary const& stats, const char* name)
{
    auto it = stats.find(name);
    if (it == stats.end()) return -1;
    if (it->second.IsHolding<int64_t>()) return it->second.UncheckedGet<int64_t>();
    if (it->second.IsHolding<int>()) return it->second.UncheckedGet<int>();
    if (it->second.IsHolding<bool>()) return it->second.UncheckedGet<bool>() ? 1 : 0;
    return -1;
}

double DoubleStat(VtDictionary const& stats, const char* name)
{
    auto it = stats.find(name);
    return it != stats.end() && it->second.IsHolding<double>() ? it->second.UncheckedGet<double>() : -1;
}

// Normalized RMSE of `a` against `b`, 0 for equal images.
double Nrmse(std::vector<float> const& a, std::vector<float> const& b)
{
    if (a.size() != b.size()) return 1e9;
    double diff = 0, ref = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        const double d = double(a[i]) - double(b[i]);
        diff += d * d;
        ref += double(b[i]) * double(b[i]);
    }
    return std::sqrt(diff / std::max(ref, 1e-30));
}

double Mean(std::vector<float> const& rgba)
{
    double sum = 0;
    for (size_t i = 0; i < rgba.size(); i += 4) sum += rgba[i] + rgba[i + 1] + rgba[i + 2];
    return sum / double(std::max<size_t>(rgba.size() / 4 * 3, 1));
}

std::string StringStat(VtDictionary const& stats, const char* name)
{
    auto it = stats.find(name);
    return it != stats.end() && it->second.IsHolding<std::string>() ? it->second.UncheckedGet<std::string>()
                                                                    : std::string();
}

// Renders until `ready` holds for the statistics of an image of the current scene; returns them.
template <class Ready>
VtDictionary RenderUntil(UsdImagingGLEngine& engine, UsdStageRefPtr const& stage, const char* what, Ready ready)
{
    UsdImagingGLRenderParams params;
    params.enableSceneMaterials = true;
    params.enableSceneLights = true;
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        engine.Render(stage->GetPseudoRoot(), params);
        VtDictionary stats = engine.GetRenderStats();
        if (Stat(stats, "displayedFrameCurrent") == 1 && Stat(stats, "completedSamples") > 0 && ready(stats)) return stats;
        if (std::chrono::steady_clock::now() - start > std::chrono::minutes(5))
            throw std::runtime_error(std::string(what) + ": not reached within 5 minutes");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

// The default interactive path (gpuPreparationPreview on, denoised) with callables but no kernel in the cache.
void TestBackgroundKernel()
{
    UsdStageRefPtr stage = BuildStage();
    auto engine = MakeEngine();
    engine->SetRendererSetting(TfToken("prism:device:gpuPreparationPreview"), VtValue(true));
    // Enough samples left for the kernel.
    engine->SetRendererSetting(TfToken("prism:sampling:samples"), VtValue(1 << 20));
    auto layout = [](VtDictionary const& stats) { return StringStat(stats, "prismMaterialPlanLayout"); };
    auto any = [](VtDictionary const&) { return true; };
    check(layout(RenderUntil(*engine, stage, "first image", any)) == "callables", "the first image waited for the kernel");
    UsdLuxLightAPI(stage->GetPrimAtPath(SdfPath("/World/Key"))).GetIntensityAttr().Set(3.0f);
    check(layout(RenderUntil(*engine, stage, "intensity edit", any)) == "callables",
          "an intensity edit does not report the callables that render");
    int64_t samples = 0;
    bool restarted = false;
    RenderUntil(*engine, stage, "kernel", [&](VtDictionary const& stats) {
        const int64_t completed = Stat(stats, "completedSamples");
        restarted |= completed < samples;
        samples = completed;
        return layout(stats) == "kernel";
    });
    const int64_t swapped = samples;
    RenderUntil(*engine, stage, "samples of the kernel", [&](VtDictionary const& stats) {
        const int64_t completed = Stat(stats, "completedSamples");
        restarted |= completed < samples;
        samples = completed;
        return completed > swapped;
    });
    check(!restarted, "the accumulation started over when the kernel took over");
    // An accumulation of the kernel alone equals a session's that waited for it.
    // Fewer samples alone keep the accumulation; the light's edit starts a new one.
    engine->SetRendererSetting(TfToken("prism:sampling:samples"), VtValue(kSamples));
    UsdLuxLightAPI(stage->GetPrimAtPath(SdfPath("/World/Key"))).GetIntensityAttr().Set(4.0f);
    const Frame frame = Render(*engine, stage);
    check(layout(frame.stats) == "kernel" && Stat(frame.stats, "completedSamples") == kSamples,
          "the kernel's image is of " + layout(frame.stats) + " and " +
              std::to_string(Stat(frame.stats, "completedSamples")) + " samples");
    auto fresh = MakeEngine();
    check(frame.rgba == Render(*fresh, stage).rgba, "the image after the kernel took over differs from a fresh engine's");
}

// The materials of a stage do not depend on the stages the process opened before.
void TestNextStage(std::string const& executable, std::string const& first, std::string const& second)
{
    gDevice = "cpu";
    Frame frame;
    for (std::string const& file : {first, second}) {
        UsdStageRefPtr stage = UsdStage::Open(file);
        if (!stage) throw std::runtime_error("cannot open " + file);
        frame = Render(*MakeEngine(), stage);
    }
    const char* cache = std::getenv("PRISM_CACHE_DIR");
    const std::string base = cache && *cache ? cache : "material_next_stage";
    const prism_test::ImageDifference difference = prism_test::Difference(frame.rgba,
        prism_test::RunChild(executable, {"--reference", gDevice, second}, base + "_reference.rgba", base + "_reference"));
    check(difference.relativeRms <= 1e-6 && difference.maxAbs <= 1e-5,
          second + " opened after " + first + " differs from a fresh process's image (relative rms " +
              std::to_string(difference.relativeRms) + ", max " + std::to_string(difference.maxAbs) + ")");
}

} // namespace

int main(int argc, char** argv)
{
    // Before any engine starts a thread that writes to std::cerr.
    prism_test::CerrCapture::Instance();
    // The reference of a step: a fresh session's image of the exported stage, in this process
    // (reference_process.h).
    if (argc == 5 && std::string(argv[1]) == "--reference") {
        try {
            gDevice = argv[2];
            UsdStageRefPtr stage = UsdStage::Open(argv[3]);
            if (!stage) throw std::runtime_error(std::string("cannot open ") + argv[3]);
            auto engine = MakeEngine();
            const Frame frame = Render(*engine, stage);
            prism_test::WriteImage(argv[4], frame.rgba);
            // The materials its plan holds, for the comparison with the session's.
            std::ofstream(std::string(argv[4]) + ".plan") << Stat(frame.stats, "prismMaterialPlanMaterials");
            return 0;
        } catch (std::exception const& error) {
            std::cerr << "FAILED (reference): " << error.what() << '\n';
            return 1;
        }
    }
    if (argc == 2 && (std::string(argv[1]) == "--callables" || std::string(argv[1]) == "--background-kernel")) {
        try {
            if (std::string(argv[1]) == "--callables") Render(*MakeEngine(), BuildStage());
            else TestBackgroundKernel();
        } catch (std::exception const& error) {
            std::cerr << "FAILED: " << error.what() << '\n';
            return 1;
        }
        if (!failures) std::cout << "Background kernel checks passed\n";
        return failures ? 1 : 0;
    }
    if (argc == 4 && std::string(argv[1]) == "--after") {
        try {
            TestNextStage(argv[0], argv[2], argv[3]);
        } catch (std::exception const& error) {
            std::cerr << "FAILED: " << error.what() << '\n';
            return 1;
        }
        if (!failures) std::cout << "Next stage check passed\n";
        return failures ? 1 : 0;
    }
    if (argc < 3) {
        std::cerr << "usage: prism_hydra_material_edit <vulkan|metal|cpu> <texture> [<time limit seconds>]\n";
        return 2;
    }
    gDevice = argv[1];
    gTexture = argv[2];
    if (argc > 3) gBudgetSeconds = std::atof(argv[3]);
    const bool gpu = gDevice != "cpu";
    try {
        UsdStageRefPtr stage = BuildStage();
        auto engine = MakeEngine();

        // Value: a template argument, no relink. Structural: the program of a material changes or a
        // material is added, so the set is planned again. Topology: prims come and go, bindings move.
        enum class Kind { Initial, Value, Structural, Topology, None };
        struct Step {
            const char* what;
            Kind kind;
        };
        const Step steps[] = {
            {"initial: two template members, a conductor, a coated base", Kind::Initial},
            {"value edit: a template member's base colour and roughness", Kind::Value},
            {"connect a texture to a base colour", Kind::Structural},
            {"change the texture node's address mode (still connected)", Kind::None},
            {"value edit: the roughness of the material alone in its program", Kind::None},
            {"disconnect the texture", Kind::Structural},
            {"add a transmissive sphere and its material", Kind::Structural},
            {"remove a sphere", Kind::Topology},
            {"bind a sphere to another material", Kind::Topology},
        };
        // Applies step s's edit to a stage built by BuildStage (and edited by the steps before).
        auto applyEdit = [](UsdStageRefPtr const& stage, size_t s) {
            switch (s) {
            case 0: break;
            case 1:
                SetValue(stage, "Clay", "base_color", VtValue(GfVec3f(0.85f, 0.3f, 0.25f)));
                SetValue(stage, "Clay", "specular_roughness", VtValue(0.7f));
                break;
            case 2: {
                const SdfPath path = kLooks.AppendChild(TfToken("Clay")).AppendChild(TfToken("Albedo"));
                UsdShadeShader image = UsdShadeShader::Define(stage, path);
                image.CreateIdAttr(VtValue(TfToken("ND_image_color3")));
                image.CreateInput(TfToken("file"), SdfValueTypeNames->Asset).Set(SdfAssetPath(gTexture));
                UsdShadeOutput out = image.CreateOutput(TfToken("out"), SdfValueTypeNames->Color3f);
                UsdShadeShader surface(stage->GetPrimAtPath(path.GetParentPath().AppendChild(TfToken("Surface"))));
                surface.GetInput(TfToken("base_color")).ConnectToSource(out);
                break;
            }
            case 4:
                // A material alone in its program (it has a texture).
                SetValue(stage, "Clay", "specular_roughness", VtValue(0.2f));
                break;
            case 3: {
                // A parameter of the texture node, not of the surface: the structure stays.
                const SdfPath path = kLooks.AppendChild(TfToken("Clay")).AppendChild(TfToken("Albedo"));
                UsdShadeShader image(stage->GetPrimAtPath(path));
                image.CreateInput(TfToken("uaddressmode"), SdfValueTypeNames->String).Set(std::string("mirror"));
                break;
            }
            case 5: {
                UsdShadeShader surface(stage->GetPrimAtPath(
                    kLooks.AppendChild(TfToken("Clay")).AppendChild(TfToken("Surface"))));
                surface.GetInput(TfToken("base_color")).GetAttr().ClearConnections();
                surface.GetInput(TfToken("base_color")).Set(GfVec3f(0.7f, 0.45f, 0.3f));
                stage->RemovePrim(kLooks.AppendChild(TfToken("Clay")).AppendChild(TfToken("Albedo")));
                break;
            }
            case 6:
                DefineMaterial(stage, "Glass", GfVec3f(1, 1, 1), 0.1f, 0, 0, 1);
                DefineSphere(stage, "Glass", 0, "Glass");
                break;
            case 7: stage->RemovePrim(kSpheres.AppendChild(TfToken("Gold"))); break;
            case 8:
                UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(kSpheres.AppendChild(TfToken("Teal"))))
                    .Bind(UsdShadeMaterial(stage->GetPrimAtPath(kLooks.AppendChild(TfToken("Lacquer")))));
                break;
            }
        };
        int64_t previousSets = 0;
        double previousMean = 0;
        int64_t previousPreviews = 0, previousDelays = 0;
        std::vector<std::string> times;
        for (size_t s = 0; s < std::size(steps); ++s) {
            Step const& step = steps[s];
            applyEdit(stage, s);
            // The session first (the cold relink, what an artist waits for), then a fresh session in a
            // process of its own, whose materials are compiled anew rather than found in this one's.
            Frame updated = Render(*engine, stage);
            Frame fresh;
            {
                const char* cache = std::getenv("PRISM_CACHE_DIR");
                const std::filesystem::path base = cache && *cache ? cache : "material_edit";
                const auto start = std::chrono::steady_clock::now();
                fresh.rgba = prism_test::RenderInChild(argv[0], {gDevice}, stage, base.string() + "_reference_files",
                                                       base.string() + "_reference");
                int64_t planned = -1;
                std::ifstream(base.string() + "_reference_files/reference.rgba.plan") >> planned;
                fresh.stats["prismMaterialPlanMaterials"] = VtValue(planned);
                fresh.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            }
            const std::string name = "step " + std::to_string(s) + " (" + step.what + ")";
            const double error = Nrmse(updated.rgba, fresh.rgba);
            const prism_test::ImageDifference difference = prism_test::Difference(updated.rgba, fresh.rgba);
            const double mean = Mean(updated.rgba);
            const int64_t sets = Stat(updated.stats, "prismMaterialPlanSets");
            std::ostringstream line;
            line << name << ": nrmse vs a fresh engine " << error << ", mean " << mean << ", " << updated.seconds
                 << " s to converge (fresh engine " << fresh.seconds << " s), sets planned " << sets << ", layout "
                 << (updated.stats.count("prismMaterialPlanLayout")
                         ? updated.stats["prismMaterialPlanLayout"].Get<std::string>() : std::string("?"))
                 << ", device preparation " << DoubleStat(updated.stats, "devicePreparationSeconds") << " s"
                 << "; vs the fresh process: " << difference.differing << " values differ, max "
                 << difference.maxAbs << ", relative rms " << difference.relativeRms;
            std::cout << line.str() << std::endl;
            if (step.kind != Kind::Initial)
                times.push_back(std::to_string(s) + ":" + std::to_string(updated.seconds));

            // Against a fresh process: values kept as runtime arguments round differently from folded
            // constants (measured: at most a few 1e-7, relative rms about 1e-9).
            check(difference.relativeRms <= 1e-6 && difference.maxAbs <= 1e-5,
                  name + ": the updated image differs from a fresh session's beyond rounding (relative rms " +
                      std::to_string(difference.relativeRms) + ", max " + std::to_string(difference.maxAbs) + ")");
            check(mean > 1e-3, name + ": black image");
            if (gpu) {
                check(Stat(updated.stats, "prismMaterialPlanned") == 1, name + ": the device made no material plan");
                check(Stat(updated.stats, "prismMaterialPlanMaterials") == Stat(fresh.stats, "prismMaterialPlanMaterials"),
                      name + ": the session planned " + std::to_string(Stat(updated.stats, "prismMaterialPlanMaterials")) +
                          " materials, a fresh engine " + std::to_string(Stat(fresh.stats, "prismMaterialPlanMaterials")));
                if (step.kind == Kind::Structural)
                    check(sets > previousSets, name + ": a structural edit planned no new material set");
            }
            // What the relink consisted of: the Vulkan lines of the log (the kernel, the pipeline).
            {
                std::istringstream lines(updated.log);
                std::string text;
                while (std::getline(lines, text))
                    if (text.find("PrismRT Vulkan:") != std::string::npos)
                        std::cout << "    " << text << '\n';
            }
            if (s == 1) check(std::abs(mean - previousMean) > 1e-5, name + ": the value edit changed no pixel");
            // The refinement delay keeps full-resolution passes from contending with camera motion: an edit
            // with the camera at rest refines right after its preview, and an edit of material values alone
            // (no material compiled) keeps the image on display instead of a preview.
            const int64_t previews = Stat(updated.stats, "previewPublishes");
            const int64_t delays = Stat(updated.stats, "refinementDelays");
            check(previews >= 0 && delays >= 0, name + ": no preview or refinement-delay statistics");
            if (step.kind == Kind::Initial)
                check(previews >= 1, name + ": the first accumulation published no preview");
            else
                check(delays == previousDelays, name + ": an edit with the camera at rest waited for the refinement delay");
            if (s == 1)
                check(previews == previousPreviews, name + ": a material value edit published a preview");
            if (s == 6)
                check(previews > previousPreviews, name + ": a topology edit published no preview");
            previousSets = sets;
            previousMean = mean;
            previousPreviews = previews;
            previousDelays = delays;
        }
        {
            // A camera move waits for the refinement delay after its preview.
            UsdGeomCamera camera(stage->GetPrimAtPath(SdfPath("/World/Camera")));
            GfMatrix4d moved;
            camera.GetPrim().GetAttribute(TfToken("xformOp:transform")).Get(&moved);
            moved.SetTranslateOnly(moved.ExtractTranslation() + GfVec3d(0.2, 0, 0));
            camera.GetPrim().GetAttribute(TfToken("xformOp:transform")).Set(moved);
            const Frame frame = Render(*engine, stage);
            check(Stat(frame.stats, "previewPublishes") > previousPreviews, "camera move: no preview");
            check(Stat(frame.stats, "refinementDelays") > previousDelays,
                  "camera move: refinement did not wait for the refinement delay");
        }
        std::cout << "cold relink seconds (step:seconds):";
        for (auto const& t : times) std::cout << ' ' << t;
        std::cout << std::endl;
        if (gpu) {
            // Warm relinks: the same edits replayed in further sessions of this process. The compute kernels
            // are stored in the shader cache; a session stores those it built before it converged, and a
            // kernel variant built in the background after the last frame of a step (which one depends on the
            // speed of the machine) is left for a later session. So the replays go on until one builds no
            // kernel: that replay is the warm relink, where an edit finds its kernel stored. A relink that
            // does not become clean in a few replays (a cache that does not store) fails.
            constexpr int kReplays = 4;
            bool clean = false;
            std::string lastCompiled;
            for (int replay = 0; replay < kReplays && !clean; ++replay) {
                UsdStageRefPtr warmStage = BuildStage();
                auto warmEngine = MakeEngine();
                std::vector<std::string> warm;
                lastCompiled.clear();
                std::string slow;
                for (size_t s = 0; s < std::size(steps); ++s) {
                    applyEdit(warmStage, s);
                    const Frame frame = Render(*warmEngine, warmStage);
                    if (steps[s].kind != Kind::Structural && steps[s].kind != Kind::Topology) continue;
                    warm.push_back(std::to_string(s) + ":" + std::to_string(frame.seconds));
                    const std::string what = "warm step " + std::to_string(s) + " (" + steps[s].what + ")";
                    // "compiling the GPU kernel" is logged when the kernel is not in the shader cache.
                    if (frame.log.find("compiling the GPU kernel") != std::string::npos)
                        lastCompiled += what + ": \"compiling the GPU kernel\" in the log\n" + frame.log;
                    // A wall-clock limit that only catches a relink that hangs; the relink's speed varies with
                    // the load of the machine and is not checked. Checked below for the replay that built no
                    // kernel (the warm relink); a replay that still compiles takes a cold rebuild's time.
                    if (!gSoftwareDevice && frame.seconds > gBudgetSeconds)
                        slow += what + ": relink took " + std::to_string(frame.seconds) + " s, over the " +
                                std::to_string(gBudgetSeconds) + " s limit\n";
                }
                clean = lastCompiled.empty();
                if (clean) check(slow.empty(), slow);
                std::cout << "warm replay " << replay << (clean ? ": no kernel built" : ": a kernel compiled")
                          << ", relink seconds (step:seconds):";
                for (auto const& t : warm) std::cout << ' ' << t;
                if (gSoftwareDevice)
                    std::cout << " (limit not checked: the Vulkan device is a CPU implementation, whose times"
                                 " measure the host's shader compiler and load)";
                else
                    std::cout << " (limit " << gBudgetSeconds << " s)";
                std::cout << std::endl;
            }
            check(clean, "no warm replay of the edits was free of kernel compiles in " + std::to_string(kReplays) +
                             " replays; the last one:\n" + lastCompiled);
        }
    } catch (std::exception const& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "Material edit checks passed\n";
    return 0;
}
