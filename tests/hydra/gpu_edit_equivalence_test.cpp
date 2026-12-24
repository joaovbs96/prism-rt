// A sequence of edits to a USD stage rendered by the Hydra delegate on one
// render device (cpu, vulkan or metal). After every update the delegate's
// image must equal, bit for bit, a new delegate's image of the same stage:
// - geometry edits of single meshes (points, topology, face counts), on a GPU
//   device built as edits of those prototypes alone (the other meshes keep
//   their geometry and acceleration structures);
// - transforms (the top level alone: no acceleration structure built),
//   visibility, and a transform with a geometry edit in one update;
// - a mesh added and removed;
// - a material added and bound, a mesh bound to a material that does not exist
//   yet and the material defined afterwards, and a rebind to an existing one;
// - edits that change only an instance's flags: a mesh bound to a cutout
//   material and back, and doubleSided of a mesh facing away (honoured);
// - a shadow catcher: marked and unmarked, moved, and objects and lights
//   moved, added and removed over it.
// On Metal's shader converter path both may differ by rounding.
// Each edit must also update a scene bank instead of rebuilding the scene.
//   prism_hydra_gpu_edit_equivalence <cpu|vulkan|metal>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/imageable.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/xformable.h>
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

constexpr int kWidth = 64, kHeight = 48, kSamples = 16, kMaxDepth = 6, kSeed = 7;

std::string g_device;
bool g_honorDoubleSided = false;
int failures = 0;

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

// A unit box standing on y = 0 (6 quads, outward winding), a ground quad, and
// a grid (more triangles than the boxes, several of one material).
const std::vector<GfVec3f> kBoxPoints{{-0.5f, 0, -0.5f}, {0.5f, 0, -0.5f}, {0.5f, 0, 0.5f}, {-0.5f, 0, 0.5f},
                                      {-0.5f, 1, -0.5f}, {0.5f, 1, -0.5f}, {0.5f, 1, 0.5f}, {-0.5f, 1, 0.5f}};
const std::vector<int> kBoxIndices{0, 1, 2, 3, 4, 7, 6, 5, 3, 2, 6, 7, 0, 4, 5, 1, 1, 5, 6, 2, 0, 3, 7, 4};
const std::vector<GfVec3f> kGroundPoints{{-5, 0, -4}, {5, 0, -4}, {5, 0, 4}, {-5, 0, 4}};
const std::vector<int> kGroundIndices{0, 3, 2, 1};

void Grid(int n, std::vector<GfVec3f>* points, std::vector<int>* indices)
{
    for (int z = 0; z <= n; ++z)
        for (int x = 0; x <= n; ++x) {
            const float u = float(x) / float(n), v = float(z) / float(n);
            points->push_back(GfVec3f(u - 0.5f, 0.3f * std::sin(6.0f * u) * std::cos(5.0f * v), v - 0.5f));
        }
    for (int z = 0; z < n; ++z)
        for (int x = 0; x < n; ++x) {
            const int a = z * (n + 1) + x;
            indices->insert(indices->end(), {a, a + n + 1, a + n + 2, a + 1});
        }
}

SdfPath BoxPath(int i) { return SdfPath("/World/Box" + std::to_string(i)); }
SdfPath LookPath(std::string const& name) { return SdfPath("/World/Looks/" + name); }

UsdGeomMesh DefineMesh(UsdStageRefPtr const& stage, SdfPath const& path, std::vector<GfVec3f> const& points,
                       std::vector<int> const& indices)
{
    UsdGeomMesh mesh = UsdGeomMesh::Define(stage, path);
    mesh.CreatePointsAttr(VtValue(VtVec3fArray(points.begin(), points.end())));
    mesh.CreateFaceVertexCountsAttr(VtValue(VtIntArray(indices.size() / 4, 4)));
    mesh.CreateFaceVertexIndicesAttr(VtValue(VtIntArray(indices.begin(), indices.end())));
    mesh.CreateSubdivisionSchemeAttr(VtValue(UsdGeomTokens->none));
    UsdShadeMaterialBindingAPI::Apply(mesh.GetPrim());
    return mesh;
}

UsdShadeMaterial DefineMaterialAt(UsdStageRefPtr const& stage, SdfPath const& path, GfVec3f const& color,
                                  float roughness)
{
    UsdShadeMaterial material = UsdShadeMaterial::Define(stage, path);
    UsdShadeShader shader = UsdShadeShader::Define(stage, path.AppendChild(TfToken("Surface")));
    shader.CreateIdAttr(VtValue(TfToken("UsdPreviewSurface")));
    shader.CreateInput(TfToken("diffuseColor"), SdfValueTypeNames->Color3f).Set(color);
    shader.CreateInput(TfToken("roughness"), SdfValueTypeNames->Float).Set(roughness);
    material.CreateSurfaceOutput().ConnectToSource(shader.CreateOutput(TfToken("surface"), SdfValueTypeNames->Token));
    return material;
}

UsdShadeMaterial DefineMaterial(UsdStageRefPtr const& stage, std::string const& name, GfVec3f const& color,
                                float roughness)
{
    return DefineMaterialAt(stage, LookPath(name), color, roughness);
}

void Place(UsdPrim const& prim, double x, double z, double yaw)
{
    GfMatrix4d rotate, translate;
    rotate.SetRotate(GfRotation(GfVec3d(0, 1, 0), yaw));
    translate.SetTranslate(GfVec3d(x, 0, z));
    UsdGeomXformable xformable(prim);
    xformable.ClearXformOpOrder();
    xformable.AddTransformOp().Set(rotate * translate);
}

UsdStageRefPtr BuildStage()
{
    UsdStageRefPtr stage = UsdStage::CreateInMemory();
    UsdGeomSetStageUpAxis(stage, UsdGeomTokens->y);
    stage->DefinePrim(SdfPath("/World"), TfToken("Xform"));
    UsdGeomCamera camera = UsdGeomCamera::Define(stage, SdfPath("/World/Camera"));
    GfMatrix4d view;
    view.SetLookAt(GfVec3d(0, 3.5, 7.5), GfVec3d(0, 0.4, 0), GfVec3d(0, 1, 0));
    camera.AddTransformOp().Set(view.GetInverse());
    camera.GetFocalLengthAttr().Set(18.0f);
    camera.GetClippingRangeAttr().Set(GfVec2f(0.1f, 100.0f));
    UsdShadeMaterial red = DefineMaterial(stage, "Red", GfVec3f(0.8f, 0.2f, 0.15f), 0.6f);
    UsdShadeMaterial green = DefineMaterial(stage, "Green", GfVec3f(0.2f, 0.7f, 0.3f), 0.3f);
    UsdShadeMaterial grey = DefineMaterial(stage, "Grey", GfVec3f(0.6f), 0.8f);
    UsdShadeMaterialBindingAPI(DefineMesh(stage, SdfPath("/World/Ground"), kGroundPoints, kGroundIndices).GetPrim())
        .Bind(grey);
    for (int i = 0; i < 4; ++i) {
        UsdGeomMesh box = DefineMesh(stage, BoxPath(i), kBoxPoints, kBoxIndices);
        Place(box.GetPrim(), -2.4 + 1.6 * i, 0.3 * (i % 2), 20.0 * i);
        UsdShadeMaterialBindingAPI(box.GetPrim()).Bind(i % 2 ? green : red);
    }
    std::vector<GfVec3f> gridPoints;
    std::vector<int> gridIndices;
    Grid(24, &gridPoints, &gridIndices);
    UsdGeomMesh grid = DefineMesh(stage, SdfPath("/World/Grid"), gridPoints, gridIndices);
    GfMatrix4d gridPlace;
    gridPlace.SetScale(GfVec3d(2.5, 1.0, 1.5));
    gridPlace.SetTranslateOnly(GfVec3d(0.0, 0.05, 2.2));
    grid.AddTransformOp().Set(gridPlace);
    UsdShadeMaterialBindingAPI(grid.GetPrim()).Bind(green);
    UsdLuxSphereLight light = UsdLuxSphereLight::Define(stage, SdfPath("/World/Light"));
    light.CreateRadiusAttr(VtValue(0.3f));
    UsdLuxLightAPI(light.GetPrim()).CreateIntensityAttr(VtValue(45.0f));
    GfMatrix4d lightPlace;
    lightPlace.SetTranslate(GfVec3d(0.5, 3.0, 1.0));
    UsdGeomXformable(light.GetPrim()).AddTransformOp().Set(lightPlace);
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
    set("prism:device:type", VtValue(TfToken(g_device)));
    set("prism:sampling:samples", VtValue(kSamples));
    set("prism:paths:maxDepth", VtValue(kMaxDepth));
    set("prism:sampling:seed", VtValue(kSeed));
    set("prism:sampling:adaptiveThreshold", VtValue(0.0f));
    set("prism:geometry:honorDoubleSided", VtValue(g_honorDoubleSided));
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

// A rebuilt scene (the bank to update was still held by a published frame)
// may order its work differently from a new delegate's: rounding only.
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
    double mean = 0.0;
    for (size_t i = 0; i < fresh.size(); i += 4) mean += fresh[i] + fresh[i + 1] + fresh[i + 2];
    const double nrmse = reference > 0.0 ? std::sqrt(squared / reference) : 0.0;
    if (mean > 0.0 && (differing == 0 || ((rebuilt || RoundsAfterEdits()) && nrmse <= 1e-5 && largest <= 1e-4))) {
        std::printf("ok: %s%s\n", edit.c_str(),
                    !differing ? "" : rebuilt ? " (rebuilt, rounding only)" : " (rounding only)");
        return;
    }
    std::printf("FAILED: %s: %zu values differ from a new delegate's (largest %.3g, NRMSE %.3g, mean %.3g)\n",
                edit.c_str(), differing, largest, nrmse, mean);
    ++failures;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::cerr << "usage: prism_hydra_gpu_edit_equivalence <cpu|vulkan|metal>\n";
        return 2;
    }
    g_device = argv[1];
    try {
        UsdStageRefPtr stage = BuildStage();
        auto engine = MakeEngine();
        std::vector<float> shown = Render(*engine, stage);
        // What a GPU device's acceleration structures must show for an edit:
        // a geometry edit of one mesh builds that mesh's structure and keeps
        // the others' (a silent full rebuild would still render the same);
        // a placement edit builds none.
        enum class Structures { Any, OneMeshBuilt, NoneBuilt };
        auto step = [&](std::string const& name, std::function<void()> const& edit,
                        Structures structures = Structures::Any, bool visible = false) {
            const VtDictionary before = engine->GetRenderStats();
            edit();
            const std::vector<float> updated = Render(*engine, stage);
            const VtDictionary after = engine->GetRenderStats();
            const double kept = Stat(after, "prismStructuresKept") - Stat(before, "prismStructuresKept");
            const double built = Stat(after, "prismStructuresBuilt") - Stat(before, "prismStructuresBuilt");
            const bool gpu = g_device != "cpu";
            if (gpu && structures == Structures::OneMeshBuilt && !(built >= 1.0 && kept >= 1.0)) {
                std::printf("FAILED: %s built %g and kept %g acceleration structures (expected the edited mesh's "
                            "built, the others kept)\n", name.c_str(), built, kept);
                ++failures;
            }
            if (gpu && structures == Structures::NoneBuilt && built != 0.0) {
                std::printf("FAILED: %s built %g acceleration structures (expected none)\n", name.c_str(), built);
                ++failures;
            }
            // A published frame may still hold the bank to update; the scene
            // is then rebuilt on purpose. Any other rebuild is a failure.
            const bool pinned = Stat(after, "pinnedSnapshotFallbacks") != Stat(before, "pinnedSnapshotFallbacks");
            const bool rebuilt = Stat(after, "snapshotBuilds") != Stat(before, "snapshotBuilds");
            if (rebuilt && !pinned) {
                std::printf("FAILED: %s rebuilt the whole scene instead of updating a bank\n", name.c_str());
                ++failures;
            }
            if (visible && updated == shown) {
                std::printf("FAILED: %s did not change the image\n", name.c_str());
                ++failures;
            }
            shown = updated;
            auto fresh = MakeEngine();
            Compare(name, updated, Render(*fresh, stage), rebuilt);
        };
        UsdGeomMesh box0(stage->GetPrimAtPath(BoxPath(0))), box1(stage->GetPrimAtPath(BoxPath(1))),
            box2(stage->GetPrimAtPath(BoxPath(2))), box3(stage->GetPrimAtPath(BoxPath(3)));
        step("points of one mesh", [&] {
            VtVec3fArray points(kBoxPoints.begin(), kBoxPoints.end());
            for (auto& p : points) p = GfVec3f(p[0] * 1.2f, p[1] * 0.7f, p[2]);
            box1.GetPointsAttr().Set(points);
        }, Structures::OneMeshBuilt);
        step("topology of one mesh", [&] {
            VtIntArray indices(kBoxIndices.begin(), kBoxIndices.end());
            std::rotate(indices.begin(), indices.begin() + 1, indices.begin() + 4);
            box2.GetFaceVertexIndicesAttr().Set(indices);
        }, Structures::OneMeshBuilt);
        // Splits the first quad into the two triangles it is already
        // triangulated into: the converted mesh equals the pooled one, so the
        // prototype and its acceleration structure are kept.
        step("face counts of one mesh", [&] {
            VtIntArray counts(6, 4), indices(kBoxIndices.begin(), kBoxIndices.end());
            counts[0] = 3;
            counts.insert(counts.begin() + 1, 3);
            indices.insert(indices.begin() + 3, {kBoxIndices[0], kBoxIndices[2]});
            box3.GetFaceVertexCountsAttr().Set(counts);
            box3.GetFaceVertexIndicesAttr().Set(indices);
        }, Structures::NoneBuilt);
        step("transform", [&] { Place(box0.GetPrim(), -2.0, -0.4, 35.0); }, Structures::NoneBuilt);
        step("transform again", [&] { Place(box0.GetPrim(), -1.8, -0.2, 50.0); }, Structures::NoneBuilt);
        step("transform and points in one update", [&] {
            Place(box2.GetPrim(), 0.9, 0.5, 10.0);
            VtVec3fArray points(kBoxPoints.begin(), kBoxPoints.end());
            for (auto& p : points) p = GfVec3f(p[0] * 0.8f, p[1] * 1.3f, p[2] * 0.8f);
            box1.GetPointsAttr().Set(points);
        });
        step("hide a mesh", [&] { UsdGeomImageable(box1.GetPrim()).MakeInvisible(); });
        step("show it again", [&] { UsdGeomImageable(box1.GetPrim()).MakeVisible(); });
        const SdfPath added("/World/Added");
        step("add a mesh", [&] {
            UsdGeomMesh mesh = DefineMesh(stage, added, kBoxPoints, kBoxIndices);
            Place(mesh.GetPrim(), 1.5, 1.4, 45.0);
            UsdShadeMaterialBindingAPI(mesh.GetPrim())
                .Bind(UsdShadeMaterial(stage->GetPrimAtPath(LookPath("Red"))));
        });
        step("add a material and bind it", [&] {
            UsdShadeMaterial blue = DefineMaterial(stage, "Blue", GfVec3f(0.2f, 0.3f, 0.9f), 0.4f);
            UsdShadeMaterialBindingAPI(box2.GetPrim()).Bind(blue);
        });
        step("bind a material that does not exist yet", [&] {
            UsdShadeMaterialBindingAPI(box3.GetPrim()).GetDirectBindingRel().SetTargets({LookPath("Later")});
        });
        step("define that material", [&] { DefineMaterial(stage, "Later", GfVec3f(0.9f, 0.8f, 0.1f), 0.2f); });
        step("add a material in a new scope and bind it", [&] {
            UsdShadeMaterial teal =
                DefineMaterialAt(stage, SdfPath("/NewLooks/Teal"), GfVec3f(0.1f, 0.6f, 0.6f), 0.5f);
            UsdShadeMaterialBindingAPI(box1.GetPrim()).Bind(teal);
        });
        step("bind another existing material", [&] {
            UsdShadeMaterialBindingAPI(box0.GetPrim()).Bind(UsdShadeMaterial(stage->GetPrimAtPath(LookPath("Blue"))));
        });
        step("remove the added mesh", [&] { stage->RemovePrim(added); });
        // Opaque or not, culled or not: the instance keeps its geometry and
        // its transform, only the flags of its record change.
        UsdShadeMaterial cutout = DefineMaterial(stage, "Cutout", GfVec3f(0.8f), 0.5f);
        UsdShadeShader cutoutSurface(stage->GetPrimAtPath(LookPath("Cutout").AppendChild(TfToken("Surface"))));
        cutoutSurface.CreateInput(TfToken("opacity"), SdfValueTypeNames->Float).Set(0.2f);
        cutoutSurface.CreateInput(TfToken("opacityThreshold"), SdfValueTypeNames->Float).Set(0.5f);
        step("bind a cutout material", [&] { UsdShadeMaterialBindingAPI(box0.GetPrim()).Bind(cutout); },
             Structures::Any, true);
        step("bind an opaque material again", [&] {
            UsdShadeMaterialBindingAPI(box0.GetPrim()).Bind(UsdShadeMaterial(stage->GetPrimAtPath(LookPath("Red"))));
        }, Structures::Any, true);
        const UsdPrim ground = stage->GetPrimAtPath(SdfPath("/World/Ground"));
        auto mark = [](UsdPrim const& prim, bool catcher) {
            UsdGeomPrimvarsAPI(prim).CreatePrimvar(TfToken("prism:shadowCatcher"), SdfValueTypeNames->Bool,
                                                   UsdGeomTokens->constant).Set(catcher);
        };
        auto placeLight = [&](UsdPrim const& light, GfVec3d const& position, float intensity) {
            UsdLuxLightAPI(light).CreateIntensityAttr(VtValue(intensity));
            UsdGeomXformable xformable(light);
            xformable.ClearXformOpOrder();
            xformable.AddTransformOp().Set(GfMatrix4d(1).SetTranslate(position));
        };
        // A box throws its shadow on the ground, where a stale mask of its instance
        // shows. The move between two marks builds the masks anew.
        step("mark a box as a shadow catcher", [&] { mark(box3.GetPrim(), true); }, Structures::NoneBuilt, true);
        step("unmark it", [&] { mark(box3.GetPrim(), false); }, Structures::NoneBuilt, true);
        step("mark the ground", [&] { mark(ground, true); }, Structures::NoneBuilt, true);
        step("mark the box too", [&] { mark(box3.GetPrim(), true); }, Structures::NoneBuilt, true);
        step("move an object over it", [&] { Place(box0.GetPrim(), -1.2, 0.8, 10.0); }, Structures::NoneBuilt, true);
        step("unmark the box alone", [&] { mark(box3.GetPrim(), false); }, Structures::NoneBuilt, true);
        step("move the shadow catcher", [&] {
            UsdGeomXformable(ground).AddTranslateOp().Set(GfVec3d(0, -0.5, 0));
        }, Structures::NoneBuilt, true);
        step("add an object over it", [&] {
            Place(DefineMesh(stage, added, kBoxPoints, kBoxIndices).GetPrim(), 1.5, 1.4, 45.0);
        }, Structures::Any, true);
        step("move and change its light", [&] {
            placeLight(stage->GetPrimAtPath(SdfPath("/World/Light")), GfVec3d(-1.5, 2.5, 1.5), 60.0f);
        }, Structures::NoneBuilt, true);
        step("add a light", [&] {
            UsdLuxSphereLight light = UsdLuxSphereLight::Define(stage, SdfPath("/World/Light2"));
            light.CreateRadiusAttr(VtValue(0.2f));
            placeLight(light.GetPrim(), GfVec3d(2.0, 3.0, 0.5), 40.0f);
        }, Structures::Any, true);
        step("remove the object over it", [&] { stage->RemovePrim(added); }, Structures::Any, true);
        step("unmark the shadow catcher", [&] { mark(ground, false); }, Structures::NoneBuilt, true);
        // A card above the boxes that shows the camera its back, without a
        // material: back faces of one that may transmit are never culled.
        UsdGeomMesh card = DefineMesh(stage, SdfPath("/World/Card"),
                                      {{-1, 1.3f, -1}, {1, 1.3f, -1}, {1, 2.3f, -1}, {-1, 2.3f, -1}}, {0, 3, 2, 1});
        g_honorDoubleSided = true;
        engine = MakeEngine();
        shown = Render(*engine, stage);
        step("make a mesh doubleSided", [&] { card.CreateDoubleSidedAttr().Set(true); }, Structures::Any, true);
        step("make it single-sided again", [&] { card.CreateDoubleSidedAttr().Set(false); }, Structures::Any, true);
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
