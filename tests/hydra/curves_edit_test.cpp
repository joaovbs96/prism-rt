// Edits of BasisCurves in an open session, rendered by the Hydra delegate on
// one render device (cpu, vulkan or metal): points, widths, topology, display
// colour, transform, visibility, material and binding edits, curves that
// become valid and invalid, and curves added, removed and retyped. A mesh
// that loses its material shows its display colours as the curves do. Each
// edit must change the image, unless its curves are hidden or stay without
// geometry, and the image must equal, bit for bit, a new delegate's image of
// the same stage. Edits must also update a scene bank instead of rebuilding
// the scene, except where curves gain or lose their geometry.
// On Metal's shader converter path both may differ by rounding.
//   prism_hydra_curves_edit <cpu|vulkan|metal>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/basisCurves.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdLux/lightAPI.h>
#include <pxr/usd/usdLux/sphereLight.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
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

constexpr int kWidth = 64, kHeight = 48, kSamples = 16, kMaxDepth = 4, kSeed = 7;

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
    if (v.IsHolding<bool>()) return v.UncheckedGet<bool>() ? 1.0 : 0.0;
    if (v.IsHolding<int>()) return v.UncheckedGet<int>();
    if (v.IsHolding<int64_t>()) return double(v.UncheckedGet<int64_t>());
    if (v.IsHolding<uint64_t>()) return double(v.UncheckedGet<uint64_t>());
    return 0.0;
}

SdfPath World(std::string const& name) { return SdfPath("/World/" + name); }

// `count` strands of `vertices` points side by side, from y 0 to 1, that lean
// along x.
VtVec3fArray Strands(int count, int vertices, float lean)
{
    VtVec3fArray points;
    for (int i = 0; i < count; ++i)
        for (int k = 0; k < vertices; ++k) {
            const float t = float(k) / float(vertices - 1);
            points.push_back(GfVec3f(0.25f * (float(i) - 0.5f * float(count - 1)) + lean * t * t, t,
                                     0.1f * std::sin(5.0f * t + float(i))));
        }
    return points;
}

UsdGeomBasisCurves DefineCurves(UsdStageRefPtr const& stage, std::string const& name, double x, int count,
                                int vertices)
{
    UsdGeomBasisCurves curves = UsdGeomBasisCurves::Define(stage, World(name));
    curves.CreateTypeAttr(VtValue(UsdGeomTokens->cubic));
    curves.CreateBasisAttr(VtValue(UsdGeomTokens->bspline));
    curves.CreateWrapAttr(VtValue(UsdGeomTokens->pinned));
    curves.CreateCurveVertexCountsAttr(VtValue(VtIntArray(size_t(count), vertices)));
    curves.CreatePointsAttr(VtValue(Strands(count, vertices, 0.1f)));
    curves.CreateWidthsAttr(VtValue(VtFloatArray{0.12f}));
    curves.SetWidthsInterpolation(UsdGeomTokens->constant);
    curves.AddTranslateOp().Set(GfVec3d(x, 0, 0));
    UsdShadeMaterialBindingAPI::Apply(curves.GetPrim());
    return curves;
}

UsdShadeMaterial DefineMaterial(UsdStageRefPtr const& stage, std::string const& name, GfVec3f const& color)
{
    const SdfPath path = World("Looks").AppendChild(TfToken(name));
    UsdShadeMaterial material = UsdShadeMaterial::Define(stage, path);
    UsdShadeShader shader = UsdShadeShader::Define(stage, path.AppendChild(TfToken("Surface")));
    shader.CreateIdAttr(VtValue(TfToken("UsdPreviewSurface")));
    shader.CreateInput(TfToken("diffuseColor"), SdfValueTypeNames->Color3f).Set(color);
    material.CreateSurfaceOutput().ConnectToSource(shader.CreateOutput(TfToken("surface"), SdfValueTypeNames->Token));
    return material;
}

UsdStageRefPtr BuildStage()
{
    UsdStageRefPtr stage = UsdStage::CreateInMemory();
    UsdGeomSetStageUpAxis(stage, UsdGeomTokens->y);
    stage->DefinePrim(SdfPath("/World"), TfToken("Xform"));
    UsdGeomCamera camera = UsdGeomCamera::Define(stage, World("Camera"));
    camera.AddTranslateOp().Set(GfVec3d(0, 0.7, 5));
    camera.GetFocalLengthAttr().Set(18.0f);
    camera.GetClippingRangeAttr().Set(GfVec2f(0.1f, 100.0f));
    UsdGeomMesh ground = UsdGeomMesh::Define(stage, World("Ground"));
    ground.CreatePointsAttr(VtValue(VtVec3fArray{{-5, 0, -4}, {5, 0, -4}, {5, 0, 4}, {-5, 0, 4}}));
    ground.CreateFaceVertexCountsAttr(VtValue(VtIntArray{4}));
    ground.CreateFaceVertexIndicesAttr(VtValue(VtIntArray{0, 3, 2, 1}));
    ground.CreateSubdivisionSchemeAttr(VtValue(UsdGeomTokens->none));
    ground.CreateDisplayColorPrimvar(UsdGeomTokens->vertex)
        .Set(VtVec3fArray{{0.7f, 0.2f, 0.2f}, {0.2f, 0.7f, 0.2f}, {0.2f, 0.2f, 0.7f}, {0.7f, 0.7f, 0.2f}});
    UsdShadeMaterial grey = DefineMaterial(stage, "Grey", GfVec3f(0.5f));
    UsdShadeMaterialBindingAPI::Apply(ground.GetPrim()).Bind(grey);
    UsdLuxSphereLight light = UsdLuxSphereLight::Define(stage, World("Light"));
    light.CreateRadiusAttr(VtValue(0.3f));
    UsdLuxLightAPI(light.GetPrim()).CreateIntensityAttr(VtValue(45.0f));
    UsdGeomXformable(light.GetPrim()).AddTranslateOp().Set(GfVec3d(0.5, 3.0, 2.5));
    // A double-sided mesh whose material has a back-surface variant (an emissive gltf_pbr).
    UsdGeomMesh sign = UsdGeomMesh::Define(stage, World("Sign"));
    sign.CreatePointsAttr(VtValue(VtVec3fArray{{-0.3f, 0, 0}, {0.3f, 0, 0}, {0.3f, 0.4f, 0}, {-0.3f, 0.4f, 0}}));
    sign.CreateFaceVertexCountsAttr(VtValue(VtIntArray{4}));
    sign.CreateFaceVertexIndicesAttr(VtValue(VtIntArray{0, 1, 2, 3}));
    sign.CreateSubdivisionSchemeAttr(VtValue(UsdGeomTokens->none));
    sign.CreateDoubleSidedAttr(VtValue(true));
    sign.AddTranslateOp().Set(GfVec3d(0, 1.4, -0.5));
    UsdShadeMaterial glow = UsdShadeMaterial::Define(stage, World("Looks/Glow"));
    UsdShadeShader surface = UsdShadeShader::Define(stage, World("Looks/Glow/Surface"));
    surface.CreateIdAttr(VtValue(TfToken("ND_gltf_pbr_surfaceshader")));
    surface.CreateInput(TfToken("emissive"), SdfValueTypeNames->Color3f).Set(GfVec3f(0.1f, 0.3f, 0.2f));
    glow.CreateSurfaceOutput(TfToken("mtlx"))
        .ConnectToSource(surface.CreateOutput(TfToken("out"), SdfValueTypeNames->Token));
    UsdShadeMaterialBindingAPI::Apply(sign.GetPrim()).Bind(glow);
    // Bound strands, and strands with a colour each under their binding.
    UsdShadeMaterial red = DefineMaterial(stage, "Red", GfVec3f(0.8f, 0.2f, 0.15f));
    UsdShadeMaterialBindingAPI(DefineCurves(stage, "Strands", -1.6, 5, 4).GetPrim()).Bind(red);
    UsdGeomBasisCurves tuft = DefineCurves(stage, "Tuft", 0.0, 4, 4);
    tuft.CreateDisplayColorPrimvar(UsdGeomTokens->uniform)
        .Set(VtVec3fArray{{0.9f, 0.1f, 0.1f}, {0.1f, 0.9f, 0.1f}, {0.1f, 0.1f, 0.9f}, {0.9f, 0.9f, 0.1f}});
    UsdShadeMaterialBindingAPI(tuft.GetPrim()).Bind(grey);
    // Curves that are skipped: counts that do not match the points, and none.
    DefineCurves(stage, "Broken", 1.2, 2, 4).GetCurveVertexCountsAttr().Set(VtIntArray{4, 5});
    UsdGeomBasisCurves empty = DefineCurves(stage, "Empty", 2.0, 2, 4);
    empty.GetCurveVertexCountsAttr().Set(VtIntArray());
    empty.GetPointsAttr().Set(VtVec3fArray());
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
    engine->SetCameraPath(World("Camera"));
    engine->SetRenderViewport(GfVec4d(0, 0, kWidth, kHeight));
    auto set = [&](const char* name, VtValue value) { engine->SetRendererSetting(TfToken(name), value); };
    set("prism:device:type", VtValue(TfToken(g_device)));
    set("prism:sampling:samples", VtValue(kSamples));
    set("prism:paths:maxDepth", VtValue(kMaxDepth));
    set("prism:sampling:seed", VtValue(kSeed));
    set("prism:sampling:adaptiveThreshold", VtValue(0.0f));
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

// A rebuilt scene may order its work differently from a new delegate's:
// rounding only.
void Compare(std::string const& edit, std::vector<float> const& updated, std::vector<float> const& fresh, bool rebuilt)
{
    double squared = 0.0, reference = 0.0, largest = 0.0;
    size_t differing = 0;
    for (size_t i = 0; i < fresh.size(); ++i) {
        const double d = double(updated[i]) - double(fresh[i]);
        squared += d * d;
        reference += double(fresh[i]) * double(fresh[i]);
        largest = std::max(largest, std::abs(d));
        differing += updated[i] != fresh[i];
    }
    const double nrmse = reference > 0.0 ? std::sqrt(squared / reference) : 0.0;
    if (reference > 0.0 && (differing == 0 || ((rebuilt || RoundsAfterEdits()) && nrmse <= 1e-5 && largest <= 1e-4))) {
        std::printf("ok: %s%s\n", edit.c_str(),
                    !differing ? "" : rebuilt ? " (rebuilt, rounding only)" : " (rounding only)");
        return;
    }
    char values[128];
    std::snprintf(values, sizeof(values), "%zu values differ from a new delegate's (largest %.3g, NRMSE %.3g)",
                  differing, largest, nrmse);
    Fail(edit + ": " + values);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::cerr << "usage: prism_hydra_curves_edit <cpu|vulkan|metal>\n";
        return 2;
    }
    g_device = argv[1];
    try {
        UsdStageRefPtr stage = BuildStage();
        auto engine = MakeEngine();
        std::vector<float> shown = Render(*engine, stage);
        enum class Update { Any, InPlace, Unseen };
        auto step = [&](std::string const& name, std::function<void()> const& edit, Update update = Update::Any) {
            const VtDictionary before = engine->GetRenderStats();
            edit();
            std::vector<float> updated = Render(*engine, stage);
            const VtDictionary after = engine->GetRenderStats();
            // A published frame may still hold the bank to update; the scene
            // is then rebuilt on purpose.
            const bool pinned = Stat(after, "pinnedSnapshotFallbacks") != Stat(before, "pinnedSnapshotFallbacks");
            const bool rebuilt = Stat(after, "snapshotBuilds") != Stat(before, "snapshotBuilds");
            if (update != Update::Any && rebuilt && !pinned)
                Fail(name + " rebuilt the whole scene instead of updating a bank");
            if (update == Update::Unseen && !rebuilt && updated != shown) Fail(name + " changed the image");
            if (update != Update::Unseen && updated == shown) Fail(name + " did not change the image");
            auto fresh = MakeEngine();
            Compare(name, updated, Render(*fresh, stage), rebuilt);
            shown = std::move(updated);
        };
        UsdGeomBasisCurves strands(stage->GetPrimAtPath(World("Strands"))), tuft(stage->GetPrimAtPath(World("Tuft"))),
            broken(stage->GetPrimAtPath(World("Broken"))), empty(stage->GetPrimAtPath(World("Empty")));
        UsdGeomMesh sign(stage->GetPrimAtPath(World("Sign")));
        UsdShadeMaterial grey(stage->GetPrimAtPath(World("Looks/Grey")));
        step("points", [&] { strands.GetPointsAttr().Set(Strands(5, 4, 0.4f)); }, Update::InPlace);
        step("widths", [&] { strands.GetWidthsAttr().Set(VtFloatArray{0.06f}); }, Update::InPlace);
        step("widths of another interpolation", [&] {
            VtFloatArray widths(20);
            for (size_t i = 0; i < widths.size(); ++i) widths[i] = 0.16f - 0.05f * float(i % 4);
            strands.GetWidthsAttr().Set(widths);
            strands.SetWidthsInterpolation(UsdGeomTokens->vertex);
        }, Update::InPlace);
        step("topology", [&] {
            strands.GetCurveVertexCountsAttr().Set(VtIntArray{5, 5, 5, 5});
            strands.GetBasisAttr().Set(UsdGeomTokens->catmullRom);
        }, Update::InPlace);
        if (const double captured = Stat(engine->GetRenderStats(), "capturedPrims"); captured != 1.0)
            Fail("topology captured " + std::to_string(int(captured)) + " prims instead of the edited one");
        step("transform", [&] { strands.GetTranslateOp().Set(GfVec3d(-1.8, 0.2, 0.3)); }, Update::InPlace);
        step("hide", [&] { strands.MakeInvisible(); }, Update::InPlace);
        step("points of hidden curves", [&] { strands.GetPointsAttr().Set(Strands(4, 5, 0.1f)); }, Update::Unseen);
        step("show", [&] { strands.MakeVisible(); }, Update::InPlace);
        step("points and transform in one update", [&] {
            strands.GetPointsAttr().Set(Strands(4, 5, -0.2f));
            strands.GetTranslateOp().Set(GfVec3d(-1.5, 0, 0));
        }, Update::InPlace);
        step("material", [&] {
            UsdShadeShader(stage->GetPrimAtPath(World("Looks/Red/Surface"))).GetInput(TfToken("diffuseColor"))
                .Set(GfVec3f(0.1f, 0.6f, 0.7f));
        }, Update::InPlace);
        step("another material", [&] { UsdShadeMaterialBindingAPI(strands.GetPrim()).Bind(grey); }, Update::InPlace);
        step("no material: the colours of the strands", [&] {
            UsdShadeMaterialBindingAPI(tuft.GetPrim()).UnbindDirectBinding();
        }, Update::InPlace);
        step("display colour", [&] {
            tuft.GetDisplayColorPrimvar().Set(
                VtVec3fArray{{0.1f, 0.8f, 0.8f}, {0.8f, 0.1f, 0.8f}, {0.8f, 0.8f, 0.8f}, {0.8f, 0.4f, 0.1f}});
        }, Update::InPlace);
        step("one strand moves", [&] {
            VtVec3fArray points = Strands(4, 4, 0.1f);
            for (size_t k = 4; k < 8; ++k) points[k][0] += 0.1f;
            tuft.GetPointsAttr().Set(points);
        }, Update::InPlace);
        step("one strand fewer", [&] {
            VtVec3fArray points = Strands(4, 4, 0.1f);
            points.erase(points.begin() + 4, points.begin() + 8);
            tuft.GetPointsAttr().Set(points);
            tuft.GetCurveVertexCountsAttr().Set(VtIntArray(3, 4));
            tuft.GetDisplayColorPrimvar().Set(
                VtVec3fArray{{0.1f, 0.8f, 0.8f}, {0.8f, 0.8f, 0.8f}, {0.8f, 0.4f, 0.1f}});
        }, Update::InPlace);
        step("a material again", [&] { UsdShadeMaterialBindingAPI(tuft.GetPrim()).Bind(grey); }, Update::InPlace);
        step("no material on the mesh: the colours of its points", [&] {
            UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(World("Ground"))).UnbindDirectBinding();
        }, Update::InPlace);
        step("curves that stay without geometry", [&] {
            broken.GetPointsAttr().Set(Strands(2, 4, 0.2f));
            empty.GetCurveVertexCountsAttr().Set(VtIntArray{1});
            empty.GetPointsAttr().Set(VtVec3fArray{GfVec3f(0.0f)});
        }, Update::Unseen);
        // The rebuild's second bank must resolve the edited material as well: the next edit finds it.
        step("curves that become valid, and the material of a double-sided mesh", [&] {
            broken.GetCurveVertexCountsAttr().Set(VtIntArray{4, 4});
            UsdShadeShader(stage->GetPrimAtPath(World("Looks/Glow/Surface"))).GetInput(TfToken("emissive"))
                .Set(GfVec3f(0.3f, 0.1f, 0.2f));
        });
        step("a transform after it", [&] { sign.GetTranslateOp().Set(GfVec3d(0.2, 1.4, -0.5)); }, Update::InPlace);
        step("curves that get points", [&] {
            empty.GetPointsAttr().Set(Strands(2, 4, 0.0f));
            empty.GetCurveVertexCountsAttr().Set(VtIntArray{4, 4});
        });
        step("curves that become invalid", [&] { broken.GetPointsAttr().Set(Strands(1, 4, 0.0f)); });
        step("valid points for them", [&] { broken.GetPointsAttr().Set(Strands(2, 4, 0.3f)); });
        step("add curves", [&] { DefineCurves(stage, "Added", -0.8, 2, 4); });
        step("remove curves", [&] { stage->RemovePrim(World("Added")); });
        // The acceleration setting rebuilds the curves with other boxes. Their shape
        // is the same: only rounding changes. The CPU divides for fast as for balanced.
        for (const char* name : {"compact", "fast", "balanced"}) {
            const TfToken key("prism:geometry:curveAcceleration");
            const VtValue value{TfToken(name)};
            engine->SetRendererSetting(key, value);
            std::vector<float> updated = Render(*engine, stage);
            size_t apart = 0;
            for (size_t i = 0; i < updated.size(); ++i) apart += std::abs(updated[i] - shown[i]) > 1e-3f;
            if ((updated == shown) != (g_device == "cpu" && std::string_view(name) == "balanced"))
                Fail(std::string(name) + " built the wrong boxes");
            if (apart > updated.size() / 200)
                Fail(std::string(name) + " changed " + std::to_string(apart) + " values of the image");
            auto fresh = MakeEngine();
            fresh->SetRendererSetting(key, value);
            Compare(std::string(name) + " curves", updated, Render(*fresh, stage), true);
            shown = std::move(updated);
        }
        step("curves that become a camera", [&] { stage->DefinePrim(World("Tuft"), TfToken("Camera")); });
        step("and curves again", [&] { stage->DefinePrim(World("Tuft"), TfToken("BasisCurves")); });
    } catch (std::exception const& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
    if (failures) {
        std::printf("%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("every update equals a new delegate's render\n");
    return 0;
}
