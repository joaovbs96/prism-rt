// A host that switches AOVs keeps the prepared scene (task_delegate.cpp, PrimsRemoved), and shows
// the images of a fresh host. Removed geometry, materials and lights still prepare it again.
//   argv: engine (UsdImagingGLEngine) | classic (HdRenderIndex with HdxTaskController)
#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/engine.h>
#include <pxr/imaging/hd/meshSchema.h>
#include <pxr/imaging/hd/pluginRenderDelegateUniqueHandle.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/rendererPlugin.h>
#include <pxr/imaging/hd/rendererPluginRegistry.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/retainedSceneIndex.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdx/renderTask.h>
#include <pxr/imaging/hdx/taskController.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImaging/sceneIndices.h>
#include <pxr/usdImaging/usdImaging/stageSceneIndex.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

constexpr int kSize = 32;
const SdfPath kCamera("/World/Camera");
const TfToken kSt("primvars:st");

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

char const* const kScene = R"(#usda 1.0
def Xform "World"
{
    def Camera "Camera"
    {
        float focalLength = 20
        float2 clippingRange = (0.1, 100)
        double3 xformOp:translate = (0, 0, 4)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
    def Camera "Unused"
    {
    }
    def Xform "Rig"
    {
        def Camera "Camera"
        {
            def Mesh "Quad"
            {
                point3f[] points = [(-0.9, -0.9, 0.1), (-0.5, -0.9, 0.1), (-0.5, -0.5, 0.1), (-0.9, -0.5, 0.1)]
                int[] faceVertexCounts = [4]
                int[] faceVertexIndices = [0, 1, 2, 3]
                uniform token subdivisionScheme = "none"
            }
        }
    }
    def Mesh "Left"
    {
        point3f[] points = [(-0.9, -0.9, 0), (-0.1, -0.9, 0.3), (-0.1, 0.9, 0.3), (-0.9, 0.9, 0)]
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (interpolation = "vertex")
        uniform token subdivisionScheme = "none"
    }
    def Mesh "Right" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        point3f[] points = [(0.1, -0.9, 0), (0.9, -0.9, 0), (0.9, 0.9, 0), (0.1, 0.9, 0)]
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (interpolation = "vertex")
        uniform token subdivisionScheme = "none"
        rel material:binding = </World/Looks/Red>
    }
    def Scope "Looks"
    {
        def Material "Red"
        {
            token outputs:surface.connect = </World/Looks/Red/Surface.outputs:surface>
            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0.8, 0.1, 0.1)
                token outputs:surface
            }
        }
    }
    def DistantLight "Sun"
    {
        float inputs:intensity = 2
    }
    def DomeLight "Dome"
    {
        float inputs:intensity = 0.5
    }
}
def Scope "Render"
{
    def RenderSettings "Settings"
    {
        uniform int2 resolution = (32, 32)
    }
}
)";

// What both hosts set.
void ApplySettings(std::function<void(TfToken const&, VtValue const&)> const& set)
{
    set(TfToken("prism:device:type"), VtValue(TfToken("cpu")));
    set(TfToken("prism:sampling:samples"), VtValue(8));
    set(TfToken("prism:sampling:adaptiveThreshold"), VtValue(0.0f));
    set(TfToken("prism:denoise:enabled"), VtValue(false));
}

class Host {
public:
    virtual ~Host() = default;
    virtual void SetAovs(TfTokenVector const& aovs) = 0;
    virtual void Execute() = 0;
    virtual bool Converged() const = 0;
    virtual HdRenderBuffer* Buffer(TfToken const& aov) const = 0;
    virtual VtDictionary Stats() const = 0;

    void Render()
    {
        const auto start = std::chrono::steady_clock::now();
        do {
            Execute();
            if (std::chrono::steady_clock::now() - start > std::chrono::minutes(5))
                throw std::runtime_error("the render did not converge");
            if (!Converged()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } while (!Converged());
    }
    std::vector<uint8_t> Read(TfToken const& aov) const
    {
        HdRenderBuffer* buffer = Buffer(aov);
        if (!buffer) throw std::runtime_error("no AOV " + aov.GetString());
        buffer->Resolve();
        auto const* data = static_cast<uint8_t const*>(buffer->Map());
        std::vector<uint8_t> bytes;
        if (data) bytes.assign(data, data + size_t(kSize) * kSize * HdDataSizeOfFormat(buffer->GetFormat()));
        buffer->Unmap();
        if (bytes.empty()) throw std::runtime_error("no pixels in " + aov.GetString());
        return bytes;
    }
    int64_t Stat(char const* name) const
    {
        const VtDictionary stats = Stats();
        auto const found = stats.find(name);
        if (found == stats.end() || !found->second.IsHolding<int64_t>())
            throw std::runtime_error(std::string("no statistic ") + name);
        return found->second.UncheckedGet<int64_t>();
    }
};

// Its HdxTaskControllerSceneIndex removes the AOVs by their scope.
class EngineHost final : public Host {
public:
    EngineHost(UsdStageRefPtr const& stage, TfTokenVector const& aovs) : m_stage(stage)
    {
        UsdImagingGLEngine::Parameters parameters;
        parameters.gpuEnabled = false;
        parameters.rendererPluginId = TfToken("HdPrismRendererPlugin");
        m_engine = std::make_unique<UsdImagingGLEngine>(parameters);
        if (m_engine->GetCurrentRendererId() != parameters.rendererPluginId)
            throw std::runtime_error("PrismRT plugin not loaded; check PXR_PLUGINPATH_NAME and DLL paths");
        m_engine->SetCameraPath(kCamera);
        m_engine->SetRenderViewport(GfVec4d(0, 0, kSize, kSize));
        ApplySettings([&](TfToken const& key, VtValue const& value) { m_engine->SetRendererSetting(key, value); });
        m_engine->SetEnablePresentation(false);
        SetAovs(aovs);
    }
    void SetAovs(TfTokenVector const& aovs) override
    {
        if (!m_engine->SetRendererAovs(aovs)) throw std::runtime_error("the engine refused the AOVs");
    }
    void Execute() override
    {
        UsdImagingGLRenderParams params;
        params.enableSceneMaterials = true;
        params.enableSceneLights = true;
        m_engine->Render(m_stage->GetPseudoRoot(), params);
    }
    bool Converged() const override { return m_engine->IsConverged(); }
    HdRenderBuffer* Buffer(TfToken const& aov) const override { return m_engine->GetAovRenderBuffer(aov); }
    VtDictionary Stats() const override { return m_engine->GetRenderStats(); }

private:
    UsdStageRefPtr m_stage;
    std::unique_ptr<UsdImagingGLEngine> m_engine;
};

// Its HdxTaskController removes the AOVs one by one.
class ClassicHost final : public Host {
public:
    ClassicHost(UsdStageRefPtr const& stage, TfTokenVector const& aovs)
    {
        m_delegate = HdRendererPluginRegistry::GetInstance().CreateRenderDelegate(TfToken("HdPrismRendererPlugin"));
        if (!m_delegate) throw std::runtime_error("PrismRT plugin not loaded; check PXR_PLUGINPATH_NAME and DLL paths");
        ApplySettings([&](TfToken const& key, VtValue const& value) { m_delegate->SetRenderSetting(key, value); });
        m_index.reset(HdRenderIndex::New(m_delegate.Get(), {}));
        UsdImagingCreateSceneIndicesInfo info;
        auto const scenes = UsdImagingCreateSceneIndices(info);
        m_scene = scenes.stageSceneIndex;
        m_index->InsertSceneIndex(scenes.finalSceneIndex, SdfPath::AbsoluteRootPath());
        m_scene->SetStage(stage);
        m_scene->SetTime(UsdTimeCode::Default());
        NewController(aovs);
    }
    // Also replaces the one before, which removes its AOVs, task and camera.
    void NewController(TfTokenVector const& aovs)
    {
        m_controller.reset();
        m_controller = std::make_unique<HdxTaskController>(m_index.get(), SdfPath("/HostTasks"), false);
        SetAovs(aovs);
        m_controller->SetRenderTags({HdRenderTagTokens->geometry, HdRenderTagTokens->render});
        m_controller->SetRenderBufferSize(GfVec2i(kSize, kSize));
        m_controller->SetRenderViewport(GfVec4d(0, 0, kSize, kSize));
        m_controller->SetCameraPath(kCamera);
        m_controller->SetEnablePresentation(false);
    }
    ~ClassicHost() override
    {
        m_delegate->Stop();
        m_controller.reset();
        m_index.reset();
    }
    HdRetainedSceneIndexRefPtr AddSceneIndex()
    {
        auto const scene = HdRetainedSceneIndex::New();
        m_index->InsertSceneIndex(scene, SdfPath::AbsoluteRootPath());
        return scene;
    }
    void SetAovs(TfTokenVector const& aovs) override { m_controller->SetRenderOutputs(aovs); }
    void Execute() override
    {
        m_scene->ApplyPendingUpdates();
        auto tasks = m_controller->GetRenderingTasks();
        m_engine.Execute(m_index.get(), &tasks);
    }
    bool Converged() const override
    {
        for (auto const& task : m_controller->GetRenderingTasks())
            if (auto const render = std::dynamic_pointer_cast<HdxRenderTask>(task); render && !render->IsConverged())
                return false;
        return true;
    }
    HdRenderBuffer* Buffer(TfToken const& aov) const override { return m_controller->GetRenderOutput(aov); }
    VtDictionary Stats() const override { return m_delegate->GetRenderStats(); }

private:
    HdPluginRenderDelegateUniqueHandle m_delegate;
    std::unique_ptr<HdRenderIndex> m_index;
    UsdImagingStageSceneIndexRefPtr m_scene;
    std::unique_ptr<HdxTaskController> m_controller;
    HdEngine m_engine;
};

// The scenes prepared so far: of a new generation, whole or from the previous one.
struct Work {
    int64_t generation, builds, updates;
    explicit Work(Host const& host)
        : generation(host.Stat("preparationGeneration")), builds(host.Stat("snapshotBuilds")),
          updates(host.Stat("reusedSnapshotBuilds")) {}
    bool operator==(Work const&) const = default;
    std::string text() const
    {
        return "generation " + std::to_string(generation) + ", " + std::to_string(builds) + " built, " +
               std::to_string(updates) + " updated";
    }
};

UsdStageRefPtr OpenScene()
{
    SdfLayerRefPtr const layer = SdfLayer::CreateAnonymous(".usda");
    if (!layer->ImportFromString(kScene)) throw std::runtime_error("cannot read the scene");
    return UsdStage::Open(layer);
}

void TestSwitches(std::string const& kind)
{
    UsdStageRefPtr const stage = OpenScene();
    auto make = [&](TfTokenVector const& aovs) -> std::unique_ptr<Host> {
        if (kind == "engine") return std::make_unique<EngineHost>(stage, aovs);
        return std::make_unique<ClassicHost>(stage, aovs);
    };
    // The AOVs as a host shows them that starts with them.
    auto fresh = [&](TfTokenVector const& aovs) {
        auto host = make(aovs);
        host->Render();
        std::vector<std::vector<uint8_t>> images;
        for (TfToken const& aov : aovs) images.push_back(host->Read(aov));
        return images;
    };
    auto const host = make({HdAovTokens->color});
    host->Render();
    auto show = [&](TfTokenVector const& aovs, std::string const& what) {
        host->SetAovs(aovs);
        host->Render();
        auto const expected = fresh(aovs);
        for (size_t i = 0; i < aovs.size(); ++i)
            check(host->Read(aovs[i]) == expected[i], what + ": " + aovs[i].GetString() + " differs from a fresh host's");
    };

    TfTokenVector const color{HdAovTokens->color};
    std::vector<TfTokenVector> const views{{HdAovTokens->normal}, {kSt}, color,
        {HdAovTokens->color, HdAovTokens->normal, HdAovTokens->depth}, {HdAovTokens->normal}, color};
    Work work(*host);
    for (TfTokenVector const& aovs : views) {
        show(aovs, "a switch to " + aovs.front().GetString());
        check(Work(*host) == work, "a switch to " + aovs.front().GetString() + " prepared the scene again: " +
                                       work.text() + ", then " + Work(*host).text());
        work = Work(*host);
    }

    // Prims that the scene does not hold.
    for (char const* path : {"/World/Unused", "/Render/Settings"}) {
        stage->RemovePrim(SdfPath(path));
        host->Render();
        check(Work(*host) == work, std::string("the removal of ") + path + " prepared the scene again");
        work = Work(*host);
    }

    // Prims that it holds, also below one that it does not and in the same frame as a switch.
    std::vector<std::pair<char const*, TfTokenVector>> const edits{
        {"/World/Rig/Camera", color}, {"/World/Looks", color}, {"/World/Left", {HdAovTokens->normal}},
        {"/World/Sun", color}};
    for (auto const& [path, aovs] : edits) {
        stage->RemovePrim(SdfPath(path));
        show(aovs, std::string("the removal of ") + path);
        check(Work(*host).generation > work.generation, std::string("the removal of ") + path + " prepared no scene");
        work = Work(*host);
    }
}

HdContainerDataSourceHandle Quad()
{
    using Ints = HdRetainedTypedSampledDataSource<VtIntArray>;
    auto const topology = HdMeshTopologySchema::Builder()
        .SetFaceVertexCounts(Ints::New({4})).SetFaceVertexIndices(Ints::New({0, 1, 2, 3})).Build();
    auto const points = HdPrimvarSchema::Builder()
        .SetPrimvarValue(HdRetainedTypedSampledDataSource<VtVec3fArray>::New(
            {{-0.5f, -0.5f, 0.5f}, {0.5f, -0.5f, 0.5f}, {0.5f, 0.5f, 0.5f}, {-0.5f, 0.5f, 0.5f}}))
        .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->vertex)).Build();
    return HdRetainedContainerDataSource::New(
        HdMeshSchemaTokens->mesh, HdMeshSchema::Builder().SetTopology(topology).Build(),
        HdPrimvarsSchemaTokens->primvars, HdRetainedContainerDataSource::New(HdPrimvarsSchemaTokens->points, points));
}

// A replaced task controller, and prims removed by one notice.
void TestNotices()
{
    TfTokenVector const color{HdAovTokens->color};
    UsdStageRefPtr const stage = OpenScene();
    ClassicHost host(stage, color);
    host.Render();
    auto const image = host.Read(HdAovTokens->color);
    Work work(host);
    host.NewController(color);
    host.Render();
    check(Work(host) == work, "a new task controller prepared the scene again");
    check(host.Read(HdAovTokens->color) == image, "a new task controller changes the image");

    auto const extra = host.AddSceneIndex();
    struct Case {
        SdfPathVector removed;
        bool scene;
    };
    const SdfPath group("/Extra"), cameras("/Extra/Cameras"), quad("/Extra/Quad");
    for (Case const& test : {Case{{cameras}, false}, Case{{cameras, quad}, true}, Case{{group}, true}}) {
        std::string const what = "the removal of " + test.removed.front().GetString() + " and " +
                                 std::to_string(test.removed.size() - 1) + " more";
        extra->AddPrims({{group, TfToken(), nullptr}, {cameras, TfToken(), nullptr},
                         {cameras.AppendChild(TfToken("A")), HdPrimTypeTokens->camera, nullptr},
                         {quad, HdPrimTypeTokens->mesh, Quad()}});
        host.Render();
        check(host.Read(HdAovTokens->color) != image, "the mesh to remove does not show");
        work = Work(host);
        extra->RemovePrims(HdSceneIndexObserver::RemovedPrimEntries(test.removed.begin(), test.removed.end()));
        host.Render();
        check((Work(host).generation > work.generation) == test.scene, what + " prepares the scene again or not");
        check((host.Read(HdAovTokens->color) == image) == test.scene, what + " shows the wrong image");
    }
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::cerr << "usage: prism_hydra_aov_switch_test <engine|classic>\n";
        return 2;
    }
    try {
        const std::string kind = argv[1];
        if (kind != "engine" && kind != "classic") throw std::runtime_error("the host is engine or classic");
        TestSwitches(kind);
        if (kind == "classic") TestNotices();
    } catch (std::exception const& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    if (failures) return 1;
    std::cout << "AOV switches (" << argv[1] << "): all checks passed\n";
    return 0;
}
