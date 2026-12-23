// Edits of a UsdVol volume rendered by the Hydra delegate on one device: the
// field's grid, its file, the volume's transform, visibility and removal, a
// volume defined after the scene, and the volume depth setting; and of the
// objects beside it, which keep the volume: moved, added and removed. Each edit
// must change the image, and the delegate's image must equal a new delegate's
// of the same stage and settings. Renders of volumes on the Metal shader
// converter path do not repeat bit for bit, edited or not: there single pixels
// may differ.
//   prism_hydra_volume_edit <cpu|vulkan|metal> <volume_cloud.usda> <other.vdb>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/imageable.h>
#include <pxr/usd/usdGeom/xformable.h>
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

constexpr int kWidth = 48, kHeight = 48, kSamples = 16;

std::string g_device;
int g_volumeDepth = 1024;
int failures = 0;

double Stat(VtDictionary const& stats, const char* name)
{
    auto found = stats.find(name);
    return found == stats.end() ? 0.0 : VtValue::Cast<double>(found->second).GetWithDefault<double>(0.0);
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
    set("prism:sampling:seed", VtValue(7));
    set("prism:sampling:adaptiveThreshold", VtValue(0.0f));
    set("prism:paths:maxVolumeDepth", VtValue(g_volumeDepth));
    set("prism:denoise:enabled", VtValue(false));
    // The CPU preview renders while the GPU prepares: the image would be of either device.
    set("prism:device:gpuPreparationPreview", VtValue(false));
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

// The largest difference and the normalized RMSE of two images.
std::pair<double, double> Difference(std::vector<float> const& a, std::vector<float> const& b)
{
    double squared = 0.0, reference = 0.0, largest = 0.0;
    for (size_t i = 0; i < a.size(); ++i) {
        const double d = double(a[i]) - double(b[i]);
        squared += d * d;
        reference += double(b[i]) * double(b[i]);
        largest = std::max(largest, std::abs(d));
    }
    return {largest, reference > 0.0 ? std::sqrt(squared / reference) : 0.0};
}

size_t DifferingPixels(std::vector<float> const& a, std::vector<float> const& b)
{
    size_t count = 0;
    for (size_t i = 0; i < a.size(); i += 4) count += !std::equal(&a[i], &a[i] + 4, &b[i]);
    return count;
}

// Whether two renders of one scene on this device are the same image.
bool Repeats()
{
#ifdef PRISM_TEST_METAL
    if (g_device == "metal") return prism::device::metal::UsesSpirvCrossPath();
#endif
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 4) {
        std::cerr << "usage: prism_hydra_volume_edit <cpu|vulkan|metal> <volume_cloud.usda> <other.vdb>\n";
        return 2;
    }
    g_device = argv[1];
    try {
        UsdStageRefPtr stage = UsdStage::Open(argv[2]);
        if (!stage) throw std::runtime_error(std::string("cannot open ") + argv[2]);
        stage->SetEditTarget(stage->GetSessionLayer());
        const SdfPath cloud("/World/Group/Cloud"), density("/World/Group/Cloud/density");
        auto engine = MakeEngine();
        std::vector<float> previous = Render(*engine, stage);
        auto step = [&](std::string const& name, std::function<void()> const& edit) {
            edit();
            const std::vector<float> updated = Render(*engine, stage);
            auto freshEngine = MakeEngine();
            const std::vector<float> fresh = Render(*freshEngine, stage);
            const auto [largest, error] = Difference(updated, fresh);
            const double change = Difference(updated, previous).second;
            const size_t pixels = DifferingPixels(updated, fresh);
            const bool equal = (error <= 1e-5 && largest <= 1e-4) ||
                (!Repeats() && pixels <= size_t(kWidth) * kHeight / 100);
            std::printf("%s: %s: against a new delegate %.3g (largest %.3g, %zu pixels); changed by %.3g\n",
                        equal && change > 0.01 ? "ok" : "FAILED", name.c_str(), error, largest, pixels, change);
            if (!equal || !(change > 0.01)) ++failures;
            previous = updated;
        };
        auto field = [&](const char* name) { return stage->GetPrimAtPath(density).GetAttribute(TfToken(name)); };
        auto place = [&](SdfPath const& path, GfVec3d const& translate, double scale, double yaw) {
            GfMatrix4d s, r, t;
            s.SetScale(scale);
            r.SetRotate(GfRotation(GfVec3d(0, 1, 0), yaw));
            t.SetTranslate(translate);
            UsdGeomXformable xformable(stage->GetPrimAtPath(path));
            xformable.ClearXformOpOrder();
            xformable.AddTransformOp(UsdGeomXformOp::PrecisionDouble, TfToken("edit")).Set(s * r * t);
        };
        const SdfPath ball("/World/Ball"), cube("/World/Group/Cube");
        step("the ball beside it moves", [&] { place(ball, GfVec3d(-0.2, -0.7, 1.2), 1.0, 0.0); });
        step("the ball moves again", [&] { place(ball, GfVec3d(0.9, 0.8, 0.9), 1.3, 0.0); });
        step("a cube is added beside it", [&] {
            stage->DefinePrim(cube, TfToken("Cube"));
            place(cube, GfVec3d(-0.9, 0.7, 0.6), 0.3, 25.0);
        });
        step("the cube moves", [&] { place(cube, GfVec3d(-0.6, -0.5, 0.9), 0.3, 10.0); });
        VtValue file;
        field("filePath").Get(&file);
        step("a thinner grid", [&] { field("fieldName").Set(TfToken("density_thin")); });
        step("the volume's transform", [&] { place(cloud, GfVec3d(0.5, -0.3, 0.2), 1.4, 30.0); });
        step("the cube moves after it", [&] { place(cube, GfVec3d(0.2, 0.9, 0.8), 0.35, 40.0); });
        step("its parent's transform", [&] { place(cloud.GetParentPath(), GfVec3d(-0.4, 0.3, 0.0), 0.8, 0.0); });
        step("the first grid again", [&] { field("fieldName").Set(TfToken("density")); });
        for (int depth : {1, 1024})
            step("the volume depth " + std::to_string(depth), [&] {
                g_volumeDepth = depth;
                engine->SetRendererSetting(TfToken("prism:paths:maxVolumeDepth"), VtValue(depth));
            });
        step("another file", [&] { field("filePath").Set(SdfAssetPath(argv[3])); });
        step("grid, file and transform in one update", [&] {
            field("filePath").Set(file);
            field("fieldName").Set(TfToken("density_thin"));
            place(cloud, GfVec3d(0.0), 1.8, 0.0);
        });
        step("the cube is removed", [&] { stage->RemovePrim(cube); });
        step("hidden", [&] { UsdGeomImageable(stage->GetPrimAtPath(cloud)).MakeInvisible(); });
        step("shown", [&] { UsdGeomImageable(stage->GetPrimAtPath(cloud)).MakeVisible(); });
        step("deactivated", [&] { stage->GetPrimAtPath(cloud).SetActive(false); });
        step("a new volume", [&] {
            const SdfPath added("/World/Added"), addedField("/World/Added/density");
            UsdPrim prim = stage->DefinePrim(added, TfToken("Volume"));
            UsdPrim asset = stage->DefinePrim(addedField, TfToken("OpenVDBAsset"));
            asset.GetAttribute(TfToken("filePath")).Set(SdfAssetPath(argv[3]));
            asset.GetAttribute(TfToken("fieldName")).Set(TfToken("density"));
            prim.CreateRelationship(TfToken("field:density"), false).SetTargets({addedField});
            place(added, GfVec3d(0.4, 0.4, 0.0), 0.6, 20.0);
        });
    } catch (std::exception const& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
    if (failures) {
        std::printf("%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("every volume edit equals a new delegate's render\n");
    return 0;
}
