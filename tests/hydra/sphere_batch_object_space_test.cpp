// Sphere batching (prism:geometry:sphereBatching) and object space: a batched
// sphere has no placement of its own, so a material that reads object space
// (MaterialX position, normal, ... with space "object", the transform nodes)
// would see world space there. Such spheres are placed on their own instead,
// also when an edit of an open session makes a batched sphere's material read
// object space: its network gains an object-space node, or the sphere is bound
// to such a material. After each edit the session's image equals a fresh
// engine's, and the batches hold only the spheres whose materials do not read
// object space.
//   prism_hydra_sphere_batch_object_space
#include <pxr/base/gf/matrix4d.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/sphere.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

constexpr int kWidth = 64, kHeight = 32;

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

const SdfPath kLooks("/World/Looks");
const SdfPath kSpheres("/World/Spheres");

UsdShadeShader Surface(UsdStageRefPtr const& stage, std::string const& material)
{
    return UsdShadeShader(stage->GetPrimAtPath(kLooks.AppendChild(TfToken(material)).AppendChild(TfToken("Surface"))));
}

// An emitter of a constant colour (nothing else scattered).
void DefineMaterial(UsdStageRefPtr const& stage, std::string const& name, GfVec3f const& color)
{
    const SdfPath path = kLooks.AppendChild(TfToken(name));
    UsdShadeMaterial material = UsdShadeMaterial::Define(stage, path);
    UsdShadeShader surface = UsdShadeShader::Define(stage, path.AppendChild(TfToken("Surface")));
    surface.CreateIdAttr(VtValue(TfToken("ND_standard_surface_surfaceshader")));
    surface.CreateInput(TfToken("base"), SdfValueTypeNames->Float).Set(0.0f);
    surface.CreateInput(TfToken("specular"), SdfValueTypeNames->Float).Set(0.0f);
    surface.CreateInput(TfToken("emission"), SdfValueTypeNames->Float).Set(1.0f);
    surface.CreateInput(TfToken("emission_color"), SdfValueTypeNames->Color3f).Set(color);
    material.CreateSurfaceOutput(TfToken("mtlx")).ConnectToSource(
        surface.CreateOutput(TfToken("out"), SdfValueTypeNames->Token));
}

// The material's emission becomes its object-space position, 0.5 + 0.5 p.
void ReadObjectSpace(UsdStageRefPtr const& stage, std::string const& name)
{
    const SdfPath path = kLooks.AppendChild(TfToken(name));
    auto node = [&](const char* child, const char* id) {
        UsdShadeShader shader = UsdShadeShader::Define(stage, path.AppendChild(TfToken(child)));
        shader.CreateIdAttr(VtValue(TfToken(id)));
        return shader;
    };
    UsdShadeShader position = node("Position", "ND_position_vector3");
    position.CreateInput(TfToken("space"), SdfValueTypeNames->String).Set(std::string("object"));
    UsdShadeShader scale = node("Scale", "ND_multiply_vector3FA");
    scale.CreateInput(TfToken("in1"), SdfValueTypeNames->Vector3f)
        .ConnectToSource(position.CreateOutput(TfToken("out"), SdfValueTypeNames->Vector3f));
    scale.CreateInput(TfToken("in2"), SdfValueTypeNames->Float).Set(0.5f);
    UsdShadeShader offset = node("Offset", "ND_add_vector3FA");
    offset.CreateInput(TfToken("in1"), SdfValueTypeNames->Vector3f)
        .ConnectToSource(scale.CreateOutput(TfToken("out"), SdfValueTypeNames->Vector3f));
    offset.CreateInput(TfToken("in2"), SdfValueTypeNames->Float).Set(0.5f);
    UsdShadeShader encode = node("Encode", "ND_convert_vector3_color3");
    encode.CreateInput(TfToken("in"), SdfValueTypeNames->Vector3f)
        .ConnectToSource(offset.CreateOutput(TfToken("out"), SdfValueTypeNames->Vector3f));
    Surface(stage, name).GetInput(TfToken("emission_color"))
        .ConnectToSource(encode.CreateOutput(TfToken("out"), SdfValueTypeNames->Color3f));
}

void Bind(UsdStageRefPtr const& stage, std::string const& sphere, std::string const& material)
{
    UsdShadeMaterialBindingAPI::Apply(stage->GetPrimAtPath(kSpheres.AppendChild(TfToken(sphere))))
        .Bind(UsdShadeMaterial(stage->GetPrimAtPath(kLooks.AppendChild(TfToken(material)))));
}

// Three translated, uniformly scaled spheres (which batching merges) seen
// from the front.
UsdStageRefPtr BuildStage()
{
    UsdStageRefPtr stage = UsdStage::CreateInMemory();
    UsdGeomSetStageUpAxis(stage, UsdGeomTokens->y);
    stage->DefinePrim(SdfPath("/World"), TfToken("Xform"));
    UsdGeomCamera camera = UsdGeomCamera::Define(stage, SdfPath("/World/Camera"));
    GfMatrix4d view;
    view.SetLookAt(GfVec3d(0, 0, 8), GfVec3d(0, 0, 0), GfVec3d(0, 1, 0));
    camera.AddTransformOp().Set(view.GetInverse());
    camera.GetFocalLengthAttr().Set(35.0f);
    camera.GetClippingRangeAttr().Set(GfVec2f(0.1f, 100.0f));
    DefineMaterial(stage, "Probe", GfVec3f(0.6f, 0.3f, 0.2f));
    DefineMaterial(stage, "Plain", GfVec3f(0.2f, 0.4f, 0.6f));
    const char* names[3] = {"A", "B", "C"};
    for (int i = 0; i < 3; ++i) {
        UsdGeomSphere sphere = UsdGeomSphere::Define(stage, kSpheres.AppendChild(TfToken(names[i])));
        sphere.CreateRadiusAttr(VtValue(1.0));
        GfMatrix4d place;
        place.SetScale(0.8);
        place.SetTranslateOnly(GfVec3d(-2.2 + 2.2 * i, 0.3, 0.5 * i));
        UsdGeomXformable(sphere.GetPrim()).AddTransformOp().Set(place);
        Bind(stage, names[i], i == 0 ? "Probe" : "Plain");
    }
    return stage;
}

std::unique_ptr<UsdImagingGLEngine> MakeEngine()
{
    UsdImagingGLEngine::Parameters parameters;
    parameters.gpuEnabled = false;
    parameters.rendererPluginId = TfToken("HdPrismRendererPlugin");
    auto engine = std::make_unique<UsdImagingGLEngine>(parameters);
    if (engine->GetCurrentRendererId() != parameters.rendererPluginId)
        throw std::runtime_error("PrismRT plugin not loaded; check PXR_PLUGINPATH_NAME and library paths");
    engine->SetCameraPath(SdfPath("/World/Camera"));
    engine->SetRenderViewport(GfVec4d(0, 0, kWidth, kHeight));
    auto set = [&](const char* name, VtValue value) { engine->SetRendererSetting(TfToken(name), value); };
    set("prism:device:type", VtValue(TfToken("cpu")));
    set("prism:geometry:sphereBatching", VtValue(true));
    set("prism:sampling:samples", VtValue(4));
    set("prism:paths:maxDepth", VtValue(1));
    set("prism:sampling:seed", VtValue(3));
    set("prism:sampling:adaptiveThreshold", VtValue(0.0f));
    engine->SetEnablePresentation(false);
    engine->SetRendererAovs({HdAovTokens->color});
    return engine;
}

int64_t Stat(VtDictionary const& stats, const char* name)
{
    auto it = stats.find(name);
    if (it == stats.end()) return -1;
    if (it->second.IsHolding<int64_t>()) return it->second.UncheckedGet<int64_t>();
    if (it->second.IsHolding<int>()) return it->second.UncheckedGet<int>();
    if (it->second.IsHolding<size_t>()) return int64_t(it->second.UncheckedGet<size_t>());
    return -1;
}

struct Frame {
    std::vector<float> rgba;
    int64_t batchedSpheres = -1;
};

Frame Render(UsdImagingGLEngine& engine, UsdStageRefPtr const& stage)
{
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
    HdRenderBuffer* buffer = engine.GetAovRenderBuffer(HdAovTokens->color);
    if (!buffer || buffer->GetFormat() != HdFormatFloat32Vec4 || buffer->GetWidth() != unsigned(kWidth) ||
        buffer->GetHeight() != unsigned(kHeight))
        throw std::runtime_error("missing or invalid colour AOV");
    buffer->Resolve();
    Frame frame;
    auto const* data = static_cast<float const*>(buffer->Map());
    frame.rgba.assign(data, data + size_t(kWidth) * kHeight * 4);
    buffer->Unmap();
    frame.batchedSpheres = Stat(engine.GetRenderStats(), "sphereBatchEntryCount");
    return frame;
}

double LargestDifference(std::vector<float> const& a, std::vector<float> const& b)
{
    if (a.size() != b.size()) return 1e9;
    double largest = 0;
    for (size_t i = 0; i < a.size(); ++i) largest = std::max(largest, std::abs(double(a[i]) - double(b[i])));
    return largest;
}

} // namespace

int main()
{
    try {
        UsdStageRefPtr stage = BuildStage();
        auto engine = MakeEngine();
        struct Step {
            const char* what;
            int64_t batched;  // spheres in batches after the step
        };
        const Step steps[] = {
            {"initial: no material reads object space", 3},
            {"a batched sphere's material gains an object-space node", 2},
            {"a batched sphere is bound to the object-space material", 1},
        };
        for (size_t s = 0; s < std::size(steps); ++s) {
            if (s == 1) ReadObjectSpace(stage, "Probe");
            if (s == 2) Bind(stage, "B", "Probe");
            const Frame updated = Render(*engine, stage);
            auto freshEngine = MakeEngine();
            const Frame fresh = Render(*freshEngine, stage);
            const std::string name = "step " + std::to_string(s) + " (" + steps[s].what + ")";
            const double difference = LargestDifference(updated.rgba, fresh.rgba);
            std::cout << name << ": largest difference from a fresh engine " << difference << ", batched spheres "
                      << updated.batchedSpheres << " (fresh engine " << fresh.batchedSpheres << ")\n";
            check(difference <= 1e-5, name + ": the updated image differs from a fresh engine's");
            check(updated.batchedSpheres == steps[s].batched && fresh.batchedSpheres == steps[s].batched,
                  name + ": " + std::to_string(updated.batchedSpheres) + " spheres batched (fresh engine " +
                      std::to_string(fresh.batchedSpheres) + "), expected " + std::to_string(steps[s].batched));
        }
    } catch (std::exception const& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "Sphere batching object space checks passed\n";
    return 0;
}
