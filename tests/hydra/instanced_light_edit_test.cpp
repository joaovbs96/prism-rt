// Edits of instancers whose prototypes hold lights and of linked lights, rendered by the Hydra
// delegate on one render device (cpu, vulkan or metal). Every edit must change
// the image, update a scene bank instead of rebuilding the scene, and give, bit
// for bit, a new delegate's image of the same stage.
//   prism_hydra_instanced_light_edits <cpu|vulkan|metal>
#include <pxr/base/vt/dictionary.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/namespaceEdit.h>
#include <pxr/usd/usd/collectionAPI.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/imageable.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/xformCommonAPI.h>
#include <pxr/usd/usdLux/lightAPI.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include <chrono>
#include <cstdio>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

constexpr int kWidth = 64, kHeight = 48, kSamples = 16;

std::string g_device;
int failures = 0;

const char* const kStage = R"usda(#usda 1.0
(
    metersPerUnit = 1
    upAxis = "Y"
)

def Xform "World"
{
    def Camera "Camera"
    {
        float focalLength = 18
        float2 clippingRange = (0.1, 100)
        double3 xformOp:translate = (0, 4, 7.5)
        float3 xformOp:rotateXYZ = (-28, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateXYZ"]
    }

    def Mesh "Floor"
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-5, 0, 4), (5, 0, 4), (5, 0, -4), (-5, 0, -4)]
        color3f[] primvars:displayColor = [(0.7, 0.7, 0.7)]
        uniform token subdivisionScheme = "none"
    }

    def Mesh "Sign"
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-0.6, 0.1, 3), (0.6, 0.1, 3), (0.6, 0.6, 2.8), (-0.6, 0.6, 2.8)]
        uniform token subdivisionScheme = "none"
    }

    def DistantLight "Key" (
        prepend apiSchemas = ["CollectionAPI:lightLink"]
    )
    {
        float inputs:angle = 2
        float inputs:intensity = 2
        bool inputs:normalize = 1
        float3 xformOp:rotateXYZ = (-50, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:rotateXYZ"]
        uniform bool collection:lightLink:includeRoot = 0
        rel collection:lightLink:includes = [</World/PostB>, </World/Sign>, </World/Street/Lamps>]
    }

    def Xform "Street"
    {
        def PointInstancer "Lamps"
        {
            int64[] ids = [1, 2, 3]
            point3f[] positions = [(-2, 1, 0), (0, 1, 1), (2, 1, 0)]
            int[] protoIndices = [0, 0, 0]
            rel prototypes = </World/Street/Lamps/Lamp>

            def Xform "Lamp"
            {
                def Mesh "Shade"
                {
                    int[] faceVertexCounts = [4]
                    int[] faceVertexIndices = [0, 1, 2, 3]
                    point3f[] points = [(-0.3, -0.3, 0.3), (0.3, -0.3, 0.3), (0.3, -0.3, -0.3), (-0.3, -0.3, -0.3)]
                    uniform token subdivisionScheme = "none"
                }

                def SphereLight "Bulb" (
                    prepend apiSchemas = ["CollectionAPI:lightLink"]
                )
                {
                    float inputs:radius = 0.1
                    float inputs:intensity = 40
                    rel collection:lightLink:excludes = </World/Street/Lamps/Lamp/Shade>
                }
            }
        }
    }

    def PointInstancer "Outer"
    {
        point3f[] positions = [(-2.5, 0, -2), (2.5, 0, -2)]
        int[] protoIndices = [0, 0]
        rel prototypes = </World/Outer/Pair>

        def PointInstancer "Pair"
        {
            point3f[] positions = [(-0.6, 1, 0), (0.6, 1, 0)]
            int[] protoIndices = [0, 0]
            rel prototypes = </World/Outer/Pair/Disk>

            def DiskLight "Disk"
            {
                float inputs:radius = 0.2
                float inputs:intensity = 15
                color3f inputs:color = (1, 0.5, 0.2)
                float3 xformOp:rotateXYZ = (-90, 0, 0)
                uniform token[] xformOpOrder = ["xformOp:rotateXYZ"]
            }
        }
    }

    def Xform "PostA" (
        instanceable = true
        prepend references = </Post>
    )
    {
        double3 xformOp:translate = (-4, 1, 2)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Xform "PostB" (
        instanceable = true
        prepend references = </Post>
    )
    {
        double3 xformOp:translate = (3, 1, 2)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}

class Xform "Post"
{
    def Mesh "Plate"
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-0.4, -0.7, 0.4), (0.4, -0.7, 0.4), (0.4, -0.7, -0.4), (-0.4, -0.7, -0.4)]
        uniform token subdivisionScheme = "none"
    }

    def RectLight "Panel"
    {
        float inputs:width = 0.4
        float inputs:height = 0.4
        float inputs:intensity = 15
        color3f inputs:color = (0.3, 0.6, 1)
        float3 xformOp:rotateXYZ = (-90, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:rotateXYZ"]
    }
}
)usda";

double Stat(VtDictionary const& stats, const char* name)
{
    auto found = stats.find(name);
    if (found == stats.end()) return 0.0;
    const VtValue number = VtValue::Cast<double>(found->second);
    return number.IsHolding<double>() ? number.UncheckedGet<double>() : 0.0;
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
    set("prism:paths:maxDepth", VtValue(3));
    set("prism:sampling:seed", VtValue(7));
    set("prism:sampling:adaptiveThreshold", VtValue(0.0f));
    set("prism:denoise:enabled", VtValue(false));
    engine->SetEnablePresentation(false);
    engine->SetRendererAovs({HdAovTokens->color});
    return engine;
}

// The colour (RGBA) once the edited scene has converged.
std::vector<float> Render(UsdImagingGLEngine& engine, UsdStageRefPtr const& stage)
{
    UsdImagingGLRenderParams params;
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

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::cerr << "usage: prism_hydra_instanced_light_edits <cpu|vulkan|metal>\n";
        return 2;
    }
    g_device = argv[1];
    try {
        UsdStageRefPtr stage = UsdStage::CreateInMemory();
        if (!stage->GetRootLayer()->ImportFromString(kStage)) throw std::runtime_error("invalid test stage");
        auto engine = MakeEngine();
        std::vector<float> previous = Render(*engine, stage);
        // `mayRebuild`: prims are added or removed, or link collections change (the categories of all prims).
        auto step = [&](const char* name, std::function<void()> const& edit, bool mayRebuild = false) {
            const VtDictionary before = engine->GetRenderStats();
            edit();
            std::vector<float> updated = Render(*engine, stage);
            const VtDictionary after = engine->GetRenderStats();
            // A published frame may still hold the bank to update: the scene is then rebuilt on purpose.
            const bool pinned = Stat(after, "pinnedSnapshotFallbacks") != Stat(before, "pinnedSnapshotFallbacks");
            const bool rebuilt = Stat(after, "snapshotBuilds") != Stat(before, "snapshotBuilds");
            const std::vector<float> fresh = Render(*MakeEngine(), stage);
            size_t moved = 0, differing = 0;
            for (size_t i = 0; i < fresh.size(); ++i) {
                moved += updated[i] != previous[i];
                differing += updated[i] != fresh[i];
            }
            previous = std::move(updated);
            if (moved != 0 && differing == 0 && (!rebuilt || pinned || mayRebuild)) {
                std::printf("ok: %s\n", name);
                return;
            }
            std::printf("FAILED: %s: %zu values changed, %zu differ from a new delegate's%s\n", name, moved, differing,
                        rebuilt && !pinned ? ", the whole scene was rebuilt" : "");
            ++failures;
        };
        auto prim = [&](const char* path) { return stage->GetPrimAtPath(SdfPath(path)); };
        auto move = [&](const char* path, GfVec3d const& to) { UsdGeomXformCommonAPI(prim(path)).SetTranslate(to); };
        auto dim = [&](const char* path, float intensity) {
            UsdLuxLightAPI(prim(path)).GetIntensityAttr().Set(intensity);
        };
        const UsdGeomPointInstancer lamps(prim("/World/Street/Lamps"));
        const UsdGeomPointInstancer outer(prim("/World/Outer")), pair(prim("/World/Outer/Pair"));

        step("move the instancer", [&] { move("/World/Street/Lamps", GfVec3d(0.5, 0.3, 0)); });
        step("move its parent", [&] { move("/World/Street", GfVec3d(0, 0, -1)); });
        step("move one instance", [&] {
            lamps.GetPositionsAttr().Set(VtVec3fArray{{-2, 1, 0}, {0, 1.4f, 1.5f}, {2, 1, 0}});
        });
        step("hide one instance", [&] { lamps.GetInvisibleIdsAttr().Set(VtInt64Array{2}); });
        step("show it again", [&] { lamps.GetInvisibleIdsAttr().Set(VtInt64Array{}); });
        step("add an instance", [&] {
            lamps.GetIdsAttr().Set(VtInt64Array{1, 2, 3, 4});
            lamps.GetProtoIndicesAttr().Set(VtIntArray{0, 0, 0, 0});
            lamps.GetPositionsAttr().Set(VtVec3fArray{{-2, 1, 0}, {0, 1.4f, 1.5f}, {2, 1, 0}, {1, 0.6f, 2.5f}});
        });
        step("hide the instancer", [&] { UsdGeomImageable(lamps).MakeInvisible(); });
        step("move it while it is hidden and show it", [&] {
            move("/World/Street/Lamps", GfVec3d(-0.5, 0, 0));
            UsdGeomImageable(lamps).MakeVisible();
        });
        step("change the light", [&] { dim("/World/Street/Lamps/Lamp/Bulb", 20.0f); });
        step("move the light in its prototype", [&] { move("/World/Street/Lamps/Lamp/Bulb", GfVec3d(0, 0.5, 0)); });
        step("dim the light and hide an instance", [&] {
            dim("/World/Street/Lamps/Lamp/Bulb", 25.0f);
            lamps.GetInvisibleIdsAttr().Set(VtInt64Array{1});
        });
        step("dim it again and show the instance", [&] {
            dim("/World/Street/Lamps/Lamp/Bulb", 15.0f);
            lamps.GetInvisibleIdsAttr().Set(VtInt64Array{});
        });
        step("light its shade too", [&] {
            UsdLuxLightAPI(prim("/World/Street/Lamps/Lamp/Bulb")).GetLightLinkCollectionAPI().GetExcludesRel().SetTargets({});
        }, true);
        step("move an outer instancer", [&] { move("/World/Outer", GfVec3d(0, 0.4, 0.5)); });
        step("move an outer instance", [&] {
            outer.GetPositionsAttr().Set(VtVec3fArray{{-2.5f, 0, -2}, {1.5f, 0, -1}});
        });
        step("move an inner instance", [&] { pair.GetPositionsAttr().Set(VtVec3fArray{{-1, 1, 0}, {0.6f, 1.3f, 0}}); });
        step("move a native instance", [&] { move("/World/PostA", GfVec3d(-3, 0.8, 2.5)); });
        step("hide a native instance", [&] { UsdGeomImageable(prim("/World/PostB")).MakeInvisible(); });
        step("show it again", [&] { UsdGeomImageable(prim("/World/PostB")).MakeVisible(); });
        // The key light links to one of the native instances. The delegate updates two scenes in turn:
        // once both miss the instances, a shown one gets the geometry id the other one had.
        step("hide both native instances", [&] {
            UsdGeomImageable(prim("/World/PostA")).MakeInvisible();
            UsdGeomImageable(prim("/World/PostB")).MakeInvisible();
        });
        step("dim a linked light while they are hidden", [&] { dim("/World/Key", 3.0f); });
        step("dim a linked light and show one instance", [&] {
            dim("/World/Key", 1.5f);
            UsdGeomImageable(prim("/World/PostB")).MakeVisible();
        });
        step("dim it again and swap the instances", [&] {
            dim("/World/Key", 2.5f);
            UsdGeomImageable(prim("/World/PostA")).MakeVisible();
            UsdGeomImageable(prim("/World/PostB")).MakeInvisible();
        });
        step("dim it again and show both", [&] {
            dim("/World/Key", 1.0f);
            UsdGeomImageable(prim("/World/PostB")).MakeVisible();
        });
        step("dim a light and change another light's links", [&] {
            dim("/World/Street/Lamps/Lamp/Bulb", 18.0f);
            UsdLuxLightAPI(prim("/World/Key")).GetLightLinkCollectionAPI().GetIncludesRel().SetTargets(
                {SdfPath("/World/PostB"), SdfPath("/World/Floor")});
        }, true);
        step("change the native prototype's light", [&] { dim("/Post/Panel", 30.0f); });
        step("add a native instance", [&] {
            UsdPrim post = stage->DefinePrim(SdfPath("/World/PostC"), TfToken("Xform"));
            UsdGeomXformCommonAPI(post).SetTranslate(GfVec3d(0, 1, 3));
            post.GetReferences().AddInternalReference(SdfPath("/Post"));
            post.SetInstanceable(true);
        }, true);
        step("remove it", [&] { stage->RemovePrim(SdfPath("/World/PostC")); }, true);
        step("dim a linked light and rename its instance", [&] {
            dim("/World/Key", 2.0f);
            SdfBatchNamespaceEdit rename;
            rename.Add(SdfPath("/World/PostB"), SdfPath("/World/PostD"));
            if (!stage->GetRootLayer()->Apply(rename)) throw std::runtime_error("cannot rename the instance");
        }, true);
    } catch (std::exception const& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
    if (failures) {
        std::printf("%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("the lights follow every edit\n");
    return 0;
}
