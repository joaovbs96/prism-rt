// Previews that stay on the graphics card in three programs that keep Hydra's own tasks, with HgiGL or HgiMetal
// and no window. docs/hydra_internals.md shows parts of them.
// prism_hydra_stock_presentation_test <part> <scene> <camera> <cache folder>
#if !defined(__APPLE__)
#include "../gl_context.h"
#endif
#include "hgi_objects.h"

#include <pxr/base/gf/camera.h>
#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/range1d.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/tf/errorMark.h>
#include <pxr/base/tf/setenv.h>
#include <pxr/base/tf/stringUtils.h>
#if !defined(__APPLE__)
#include <pxr/imaging/garch/glApi.h>
#endif
#include <pxr/imaging/hd/driver.h>
#include <pxr/imaging/hd/engine.h>
#include <pxr/imaging/hd/pluginRenderDelegateUniqueHandle.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/rendererPluginRegistry.h>
#include <pxr/imaging/hd/selection.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdx/aovInputTask.h>
#include <pxr/imaging/hdx/colorCorrectionTask.h>
#include <pxr/imaging/hdx/pickTask.h>
#include <pxr/imaging/hdx/renderTask.h>
#include <pxr/imaging/hdx/selectionTracker.h>
#include <pxr/imaging/hdx/taskController.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/imaging/hgi/blitCmds.h>
#include <pxr/imaging/hgi/blitCmdsOps.h>
#include <pxr/imaging/hgi/graphicsCmds.h>
#include <pxr/imaging/hgi/graphicsCmdsDesc.h>
#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/tokens.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/gprim.h>
#include <pxr/usdImaging/usdImaging/sceneIndices.h>
#include <pxr/usdImaging/usdImaging/stageSceneIndex.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <malloc.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#elif defined(_WIN32)
#include <psapi.h>
#endif

PXR_NAMESPACE_USING_DIRECTIVE

#if defined(__APPLE__)
extern "C" void* objc_autoreleasePoolPush(void);
extern "C" void objc_autoreleasePoolPop(void* pool);
#endif

namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

#if defined(__APPLE__)
const std::string kDevice = "metal";
constexpr bool kMetal = true;

// HgiMetal has no context that a thread could lack. `accept`: as for the graphics cards of the others.
class GlContext {
public:
    explicit GlContext(std::function<bool(unsigned char const*)> const& accept) : m_card(accept(nullptr)) {}
    bool Current(bool) { return m_card; }

private:
    bool m_card;
};
bool LoadGraphics() { return true; }
void ForgetGraphicsErrors() {}
// What the test itself asks of HgiMetal outside of a frame goes with it.
struct Pool {
    void* const pool = objc_autoreleasePoolPush();
    ~Pool() { objc_autoreleasePoolPop(pool); }
};
#else
const std::string kDevice = "vulkan";
constexpr bool kMetal = false;

bool LoadGraphics() { return GarchGLApiLoad(); }
void ForgetGraphicsErrors()
{
    while (glGetError() != GL_NO_ERROR) {}
}
struct Pool {
    ~Pool() {}
};
#endif

constexpr int kSkipped = 77;
const TfToken kPrism("HdPrismRendererPlugin");
const TfToken kPresentation("prism:hydra:gpuPresentation");
bool g_featureOff = false; // the part "off": the setting stays off whatever the parts ask for
constexpr float kLargest = 1e-3f; // difference of a picture on the card from the host's, relative above 1

void Require(bool condition, std::string const& message)
{
    if (!condition) throw std::runtime_error(message);
}
// The longest wait for something on the card.
Clock::time_point Limit(Clock::duration wait) { return Clock::now() + (g_featureOff ? std::min<Clock::duration>(wait, 4s) : wait); }
struct Skip : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Picture {
    int width = 0, height = 0, channels = 0;
    std::vector<float> values; // rows from the bottom
};

float Largest(Picture const& a, Picture const& b)
{
    if (a.values.empty() || a.width != b.width || a.height != b.height || a.channels != b.channels) return INFINITY;
    float largest = 0;
    for (size_t i = 0; i < a.values.size(); ++i) {
        const float difference = std::abs(a.values[i] - b.values[i]) / std::max(1.0f, std::abs(b.values[i]));
        if (!(difference <= largest)) largest = difference;
    }
    return largest;
}
int Different(Picture const& a, Picture const& b)
{
    int pixels = 0;
    for (size_t i = 0; i + 3 < a.values.size(); i += 4)
        pixels += !std::equal(&a.values[i], &a.values[i] + 3, &b.values[i],
                              [](float x, float y) { return std::abs(x - y) <= kLargest * std::max(1.0f, std::abs(y)); });
    return pixels;
}

Picture ReadTexture(Hgi& hgi, HgiTextureHandle const& texture)
{
    if (!texture) return {};
    HgiTextureDesc const& description = texture->GetDescriptor();
    Picture picture{description.dimensions[0], description.dimensions[1], int(HgiGetComponentCount(description.format)), {}};
    if (HgiGetComponentBaseFormat(description.format) != HgiFormatFloat32) return {};
    picture.values.resize(size_t(picture.width) * size_t(picture.height) * size_t(picture.channels));
    HgiTextureGpuToCpuOp copy;
    copy.gpuSourceTexture = texture;
    copy.cpuDestinationBuffer = picture.values.data();
    copy.destinationBufferByteSize = picture.values.size() * sizeof(float);
    const Pool pool;
    HgiBlitCmdsUniquePtr commands = hgi.CreateBlitCmds();
    commands->CopyTextureGpuToCpu(copy);
    hgi.SubmitCmds(commands.get(), HgiSubmitWaitTypeWaitUntilCompleted);
    return picture;
}

// A program that draws over all of the colour and the depth.
void DrawOver(Hgi& hgi, HgiTextureHandle const& colour, HgiTextureHandle const& depth)
{
    Require(colour && depth, "no textures to draw over");
    HgiGraphicsCmdsDesc description;
    HgiAttachmentDesc attachment;
    attachment.loadOp = HgiAttachmentLoadOpClear;
    attachment.storeOp = HgiAttachmentStoreOpStore;
    attachment.format = colour->GetDescriptor().format;
    attachment.usage = colour->GetDescriptor().usage;
    attachment.clearValue = GfVec4f(3, 4, 5, 1);
    description.colorAttachmentDescs = {attachment};
    description.colorTextures = {colour};
    attachment.format = depth->GetDescriptor().format;
    attachment.usage = depth->GetDescriptor().usage;
    attachment.clearValue = GfVec4f(0.25f, 0, 0, 0);
    description.depthAttachmentDesc = attachment;
    description.depthTexture = depth;
    HgiGraphicsCmdsUniquePtr commands = hgi.CreateGraphicsCmds(description);
    commands->SetViewport(GfVec4i(0, 0, colour->GetDescriptor().dimensions[0], colour->GetDescriptor().dimensions[1]));
    hgi.SubmitCmds(commands.get());
}

struct Scene {
    UsdStageRefPtr stage;
    GfFrustum frustum;
    GfMatrix4d camera;
    SdfPathVector prims;
};

// Any of the three programs.
class Host {
public:
    virtual ~Host() = default;
    virtual void Draw() = 0;
    // The same, with a stop when the picture is chosen and nothing is drawn over it yet.
    virtual void Draw(std::function<void()> const&) { throw std::runtime_error("this program does not stop in a draw"); }
    virtual void SetView(GfMatrix4d const& view, GfMatrix4d const& projection) = 0;
    virtual void SetSize(int width, int height) = 0;
    virtual void SetOutput(TfToken const& name) = 0;
    virtual void Set(TfToken const& name, VtValue const& value) = 0;
    virtual VtDictionary Stats() const = 0;
    virtual Hgi& GetHgi() = 0;
    // The textures that the program shows; the depth's may be missing.
    virtual HgiTextureHandle Texture(TfToken const& name) = 0;
    virtual HdRenderBuffer* Buffer(TfToken const& name) = 0;
    virtual bool Converged() = 0;
    virtual void Select(SdfPathVector const&) { throw std::runtime_error("this program selects nothing"); }
    virtual SdfPath Pick(GfFrustum const&) { throw std::runtime_error("this program picks nothing"); }
    virtual void SetColorCorrection(TfToken const&) {}
};

// A program with UsdImagingGLEngine.
class EngineHost final : public Host {
public:
    explicit EngineHost(Scene const& scene, bool interactive = true) : m_scene(scene)
    {
        // [docs: engine]
        UsdImagingGLEngine::Parameters parameters;
        parameters.rendererPluginId = TfToken("HdPrismRendererPlugin");
        m_engine = std::make_unique<UsdImagingGLEngine>(parameters);
        // [docs: end]
        Require(m_engine->GetCurrentRendererId() == kPrism, "no PrismRT");
        m_engine->SetEnablePresentation(false);
        m_engine->SetRendererAovs({HdAovTokens->color});
        if (!interactive) m_engine->SetRendererSetting(HdRenderSettingsTokens->enableInteractive, VtValue(false));
        m_params.enableSceneMaterials = true;
        // From the first draw on: HdxSelectionTracker finds no selection of a scene index otherwise.
        m_params.highlight = true;
        m_params.enableSceneLights = true;
        m_engine->SetSelectionColor(GfVec4f(1, 1, 0, 0.5f));
    }
    void Draw() override { m_engine->Render(m_scene.stage->GetPseudoRoot(), m_params); }
    void SetView(GfMatrix4d const& view, GfMatrix4d const& projection) override { m_engine->SetCameraState(view, projection); }
    void SetSize(int width, int height) override { m_engine->SetRenderViewport(GfVec4d(0, 0, width, height)); }
    void SetOutput(TfToken const& name) override { m_engine->SetRendererAov(name); }
    void Set(TfToken const& name, VtValue const& value) override { m_engine->SetRendererSetting(name, value); }
    VtDictionary Stats() const override { return m_engine->GetRenderStats(); }
    Hgi& GetHgi() override { return *m_engine->GetHgi(); }
    HgiTextureHandle Texture(TfToken const& name) override { return m_engine->GetAovTexture(name); }
    HdRenderBuffer* Buffer(TfToken const& name) override { return m_engine->GetAovRenderBuffer(name); }
    bool Converged() override { return m_engine->IsConverged(); }
    void Select(SdfPathVector const& paths) override
    {
        m_engine->SetSelected(paths);
    }
    SdfPath Pick(GfFrustum const& pixel) override
    {
        GfVec3d point, normal;
        SdfPath prim;
        m_engine->TestIntersection(pixel.ComputeViewMatrix(), pixel.ComputeProjectionMatrix(),
                                   m_scene.stage->GetPseudoRoot(), m_params, &point, &normal, &prim);
        return prim;
    }
    void SetColorCorrection(TfToken const& mode) override { m_params.colorCorrectionMode = mode; }

private:
    Scene const& m_scene;
    std::unique_ptr<UsdImagingGLEngine> m_engine;
    UsdImagingGLRenderParams m_params;
};

// A program with its own render index: with HdxTaskController's tasks, or drawing itself.
class IndexHost final : public Host {
public:
    enum class Draws { Tasks, Itself, ItselfFromMap };
    IndexHost(Scene const& scene, Draws draws) : m_draws(draws)
    {
        // [docs: render index]
        // The driver has to live as long as the render index, and the Hgi longer.
        m_hgi = Hgi::CreatePlatformDefaultHgi(); // HgiGL, on macOS HgiMetal
        m_driver = {HgiTokens->renderDriver, VtValue(m_hgi.get())};
        m_delegate = HdRendererPluginRegistry::GetInstance().CreateRenderDelegate(TfToken("HdPrismRendererPlugin"));
        m_index.reset(HdRenderIndex::New(m_delegate.Get(), {&m_driver}));
        // [docs: end]
        if (draws == Draws::ItselfFromMap) {
            m_index.reset();
            m_delegate = HdRendererPluginRegistry::GetInstance().CreateRenderDelegate(kPrism);
            m_index.reset(HdRenderIndex::New(m_delegate.Get(), {}));
        }
        Require(m_index != nullptr, "no render index");
        auto const scenes = UsdImagingCreateSceneIndices(UsdImagingCreateSceneIndicesInfo());
        m_stage = scenes.stageSceneIndex;
        m_index->InsertSceneIndex(scenes.finalSceneIndex, SdfPath::AbsoluteRootPath());
        m_stage->SetStage(scene.stage);
        m_stage->SetTime(UsdTimeCode::Default());
        // Without a graphics API the controller makes the render tasks only.
        m_controller = std::make_unique<HdxTaskController>(m_index.get(), SdfPath("/Tasks"), draws == Draws::Tasks);
        m_controller->SetRenderOutputs({HdAovTokens->color});
        m_controller->SetRenderTags({HdRenderTagTokens->geometry, HdRenderTagTokens->render});
        m_controller->SetEnablePresentation(false);
        m_controller->SetEnableSelection(true);
        m_controller->SetSelectionColor(GfVec4f(1, 1, 0, 0.5f));
        IndexHost::Select({});
    }
    ~IndexHost() override
    {
        for (auto* texture : {&m_uploadedColour, &m_uploadedDepth, &m_colour, &m_depth})
            if (*texture) m_hgi->DestroyTexture(texture);
        m_controller.reset();
        m_index.reset();
        m_stage.Reset();
        m_delegate = HdPluginRenderDelegateUniqueHandle();
    }
    void Draw() override
    {
        m_stage->ApplyPendingUpdates();
        HdTaskSharedPtrVector tasks = m_controller->GetRenderingTasks();
        if (m_draws == Draws::Tasks) {
            m_engine.Execute(m_index.get(), &tasks);
            return;
        }
        m_hgi->StartFrame();
        m_engine.Execute(m_index.get(), &tasks);
        if (m_draws == Draws::Itself) Show();
        else MapAll();
        m_hgi->EndFrame();
    }
    void Draw(std::function<void()> const& chosen) override
    {
        m_stage->ApplyPendingUpdates();
        const HdTaskSharedPtrVector tasks = m_controller->GetRenderingTasks();
        auto const input = std::find_if(tasks.begin(), tasks.end(), [](HdTaskSharedPtr const& task) {
            return std::dynamic_pointer_cast<HdxAovInputTask>(task) != nullptr;
        });
        Require(input != tasks.end(), "no task takes the picture");
        HdTaskSharedPtrVector first(tasks.begin(), input + 1), rest(input + 1, tasks.end());
        m_engine.Execute(m_index.get(), &first);
        chosen();
        m_engine.Execute(m_index.get(), &rest);
    }
    void SetView(GfMatrix4d const& view, GfMatrix4d const& projection) override
    {
        m_controller->SetFreeCameraMatrices(view, projection);
    }
    void SetSize(int width, int height) override
    {
        m_controller->SetRenderBufferSize(GfVec2i(width, height));
        m_controller->SetRenderViewport(GfVec4d(0, 0, width, height));
    }
    void SetOutput(TfToken const& name) override
    {
        m_output = name;
        m_controller->SetRenderOutputs({name});
        m_controller->SetViewportRenderOutput(name);
    }
    void Set(TfToken const& name, VtValue const& value) override { m_delegate->SetRenderSetting(name, value); }
    VtDictionary Stats() const override { return m_delegate->GetRenderStats(); }
    Hgi& GetHgi() override { return *m_hgi; }
    HgiTextureHandle Texture(TfToken const& name) override
    {
        if (m_draws != Draws::Tasks) return name == HdAovTokens->depth ? m_depth : m_colour;
        VtValue texture;
        m_engine.GetTaskContextData(name, &texture);
        return texture.GetWithDefault<HgiTextureHandle>();
    }
    HdRenderBuffer* Buffer(TfToken const& name) override { return m_controller->GetRenderOutput(name); }
    HdRenderDelegate* Delegate() const { return m_delegate.Get(); }
    bool Converged() override
    {
        for (HdTaskSharedPtr const& task : m_controller->GetRenderingTasks())
            if (auto const render = std::dynamic_pointer_cast<HdxRenderTask>(task); render && !render->IsConverged())
                return false;
        return true;
    }
    void Select(SdfPathVector const& paths) override
    {
        auto selection = std::make_shared<HdSelection>();
        for (SdfPath const& path : paths) selection->AddRprim(HdSelection::HighlightModeSelect, path);
        m_tracker->SetSelection(selection);
        m_engine.SetTaskContextData(HdxTokens->selectionState, VtValue(m_tracker));
    }
    SdfPath Pick(GfFrustum const& pixel) override
    {
        HdxPickHitVector hits;
        HdxPickTaskContextParams params;
        params.resolution = GfVec2i(1, 1);
        params.pickTarget = HdxPickTokens->pickPrimsAndInstances;
        params.resolveMode = HdxPickTokens->resolveNearestToCenter;
        params.viewMatrix = pixel.ComputeViewMatrix();
        params.projectionMatrix = pixel.ComputeProjectionMatrix();
        params.collection = HdRprimCollection(HdTokens->geometry, HdReprSelector(HdReprTokens->smoothHull));
        params.outHits = &hits;
        m_engine.SetTaskContextData(HdxPickTokens->pickParams, VtValue(params));
        HdTaskSharedPtrVector tasks = m_controller->GetPickingTasks();
        m_engine.Execute(m_index.get(), &tasks);
        return hits.empty() ? SdfPath() : hits.front().objectId;
    }
    void SetColorCorrection(TfToken const& mode) override
    {
        HdxColorCorrectionTaskParams params;
        params.colorCorrectionMode = mode;
        m_controller->SetColorCorrectionParams(params);
    }

private:
    // [docs: own drawing]
    // After each Execute, on the thread that draws, with OpenGL in its context.
    void Show()
    {
        HdRenderBuffer* const colour = m_controller->GetRenderOutput(m_output);
        HdRenderBuffer* const depth = m_controller->GetRenderOutput(HdAovTokens->depth);
        colour->Resolve();
        if (depth) depth->Resolve();
        const VtValue colourTexture = colour->GetResource(/*multiSampled=*/false);
        const VtValue depthTexture = depth ? depth->GetResource(false) : VtValue();
        if (colourTexture.IsHolding<HgiTextureHandle>()) {
            // A preview on the graphics card. The textures are this program's to read, and to draw over,
            // until the next GetResource.
            Present(colourTexture.UncheckedGet<HgiTextureHandle>(), depthTexture.GetWithDefault<HgiTextureHandle>());
            return;
        }
        // Everything else, as without prism:hydra:gpuPresentation.
        Upload(colour, HgiFormatFloat32Vec4, HgiTextureUsageBitsColorTarget, &m_uploadedColour);
        if (depth) Upload(depth, HgiFormatFloat32, HgiTextureUsageBitsDepthTarget, &m_uploadedDepth);
        Present(m_uploadedColour, m_uploadedDepth);
    }
    // [docs: end]
    // The program's own drawing: here it copies what it is given.
    void Present(HgiTextureHandle const& colour, HgiTextureHandle const& depth)
    {
        Keep(colour, HgiTextureUsageBitsColorTarget, &m_colour);
        if (depth) Keep(depth, HgiTextureUsageBitsDepthTarget, &m_depth);
    }
    void MapAll()
    {
        Upload(m_controller->GetRenderOutput(m_output), HgiFormatFloat32Vec4, HgiTextureUsageBitsColorTarget,
               &m_uploadedColour);
        Keep(m_uploadedColour, HgiTextureUsageBitsColorTarget, &m_colour);
    }
    void Keep(HgiTextureHandle const& from, HgiTextureUsageBits usage, HgiTextureHandle* to)
    {
        const Picture picture = ReadTexture(*m_hgi, from);
        Make(from->GetDescriptor().dimensions, from->GetDescriptor().format, usage, picture.values.data(),
             picture.values.size() * sizeof(float), to);
    }
    void Upload(HdRenderBuffer* buffer, HgiFormat format, HgiTextureUsageBits usage, HgiTextureHandle* texture)
    {
        const void* const pixels = buffer->Map();
        const GfVec3i size(int(buffer->GetWidth()), int(buffer->GetHeight()), 1);
        if (pixels) Make(size, format, usage, pixels, size_t(size[0]) * size[1] * HgiGetDataSizeOfFormat(format), texture);
        buffer->Unmap();
    }
    void Make(GfVec3i const& size, HgiFormat format, HgiTextureUsageBits usage, void const* pixels, size_t bytes,
              HgiTextureHandle* texture)
    {
        if (*texture) m_hgi->DestroyTexture(texture);
        HgiTextureDesc description;
        description.dimensions = size;
        description.format = format;
        description.usage = usage | HgiTextureUsageBitsShaderRead;
        description.initialData = pixels;
        description.pixelsByteSize = bytes;
        *texture = m_hgi->CreateTexture(description);
    }

    const Draws m_draws;
    HgiUniquePtr m_hgi;
    HdDriver m_driver;
    HdPluginRenderDelegateUniqueHandle m_delegate;
    std::unique_ptr<HdRenderIndex> m_index;
    UsdImagingStageSceneIndexRefPtr m_stage;
    std::unique_ptr<HdxTaskController> m_controller;
    HdEngine m_engine;
    HdxSelectionTrackerSharedPtr m_tracker = std::make_shared<HdxSelectionTracker>();
    TfToken m_output = HdAovTokens->color;
    HgiTextureHandle m_uploadedColour, m_uploadedDepth, m_colour, m_depth;
};

// One of them, with a camera that turns.
class View {
public:
    View(Scene const& scene, std::string const& kind, bool onCard, std::string const& device = kDevice)
        : m_scene(scene), m_kind(kind)
    {
        if (kind == "engine") m_host = std::make_unique<EngineHost>(scene);
        else if (kind == "native") {
            // PrismRT's own tasks, chosen when the engine makes its tasks.
            TfSetenv("PRISM_HYDRA_NATIVE_TASKS", "1");
            m_host = std::make_unique<EngineHost>(scene);
            TfSetenv("PRISM_HYDRA_NATIVE_TASKS", "0");
        } else if (kind == "batch") m_host = std::make_unique<EngineHost>(scene, false);
        else m_host = std::make_unique<IndexHost>(scene, kind == "controller" ? IndexHost::Draws::Tasks
                                                  : kind == "map"             ? IndexHost::Draws::ItselfFromMap
                                                                              : IndexHost::Draws::Itself);
        auto set = [&](char const* name, VtValue const& value) { m_host->Set(TfToken(name), value); };
        set("prism:device:type", VtValue(TfToken(device)));
        set("prism:sampling:samples", VtValue(4));
        set("prism:sampling:seed", VtValue(1));
        set("prism:sampling:adaptiveThreshold", VtValue(0.0f));
        set("prism:denoise:enabled", VtValue(false));
        set("prism:preview:adaptive", VtValue(false));
        set("prism:preview:maxDimension", VtValue(200));
        set("prism:hydra:nativeTasks", VtValue(kind == "native"));
        Set(kPresentation, onCard);
        Resize(480, 360);
        Turn(0);
    }
    Host& operator*() { return *m_host; }
    Host* operator->() { return m_host.get(); }
    void Set(TfToken const& name, bool value)
    {
        if (name == kPresentation) m_onCard = value;
        m_host->Set(name, VtValue(value && !(g_featureOff && name == kPresentation)));
    }
    void Resize(int width, int height)
    {
        m_width = width;
        m_height = height;
        m_host->SetSize(width, height);
    }
    void Turn(double degrees)
    {
        m_view = (GfMatrix4d().SetRotate(GfRotation(GfVec3d::YAxis(), degrees)) * m_scene.camera).GetInverse();
        m_host->SetView(m_view, m_scene.frustum.ComputeProjectionMatrix());
    }
    // Draws another view before its preview is there, and waits for that at the end of the draw or, with
    // `inside`, in its middle. False when the draw had the preview, or none came.
    bool DrawBehind(double degrees, bool inside)
    {
        const int64_t copies = Copies(), previews = Number("presentationCardPreviews");
        auto wait = [&] {
            const auto limit = Clock::now() + 1s;
            while (Number("presentationCardPreviews") == previews && Clock::now() < limit)
                std::this_thread::sleep_for(1ms);
        };
        Turn(degrees);
        if (inside) m_host->Draw(wait);
        else m_host->Draw(), wait();
        return Copies() == copies && Number("presentationCardPreviews") > previews;
    }
    // Draws the next view of the move.
    void Move()
    {
        Turn(4.0 * std::sin(0.2 * ++m_step));
        m_host->Draw();
    }
    static std::string Text(VtDictionary const& stats, char const* name)
    {
        auto const found = stats.find(name);
        return found == stats.end() ? std::string() : TfStringify(found->second);
    }
    static int64_t Number(VtDictionary const& stats, char const* name)
    {
        return stats.count(name) ? std::atoll(Text(stats, name).c_str()) : -1;
    }
    std::string Text(char const* name) const { return Text(m_host->Stats(), name); }
    int64_t Number(char const* name) const { return Number(m_host->Stats(), name); }
    int64_t Textures() const { return Number("presentationTextures"); }
    int64_t Copies() const { return Number("presentationCardCopies"); }
    int64_t Reads() const { return Number("presentationCardReads"); }
    // The empty answers because the card had not finished an earlier copy: the host reads such a preview.
    int64_t Busy() const { return Busy(m_host->Stats()); }
    static int64_t Busy(VtDictionary const& stats)
    {
        auto const answers = stats.find("presentationNoTextures");
        if (answers == stats.end() || !answers->second.IsHolding<VtDictionary>()) return 0;
        VtDictionary const& reasons = answers->second.UncheckedGet<VtDictionary>();
        auto const found = reasons.find("the card is busy");
        return found == reasons.end() ? 0 : std::atoll(TfStringify(found->second).c_str());
    }
    // The last preview stayed on the card, or could not because the card was late with the ones before.
    bool OnCard() const { return OnCard(m_host->Stats()); }
    static bool OnCard(VtDictionary const& stats)
    {
        return Text(stats, "presentationPath") == "gpu" ||
            Text(stats, "presentationFallbackReason") == "every picture is still in use";
    }
    std::string Path() const
    {
        return m_kind + ": " + Text("presentationPath") + " (" + Text("presentationFallbackReason") + "), " +
            Text("presentationCardPreviews") + " kept, " + Text("presentationCardCopies") + " copied, " +
            Text("presentationTextures") + " textures given, " + Text("presentationCardReads") + " read, none for " +
            Text("presentationNoTextures") + ", on " + Text("prismDevice");
    }
    // The picture on show is of the camera that was set last.
    bool Current() const
    {
        const std::string current = Text("displayedFrameCurrent");
        return (current == "1" || current == "true") && Text("prismGpuPreview") != "1";
    }
    // Moves until `count` more previews were copied on the card.
    void MoveOnCard(int count)
    {
        const int64_t before = Copies();
        const auto limit = Limit(4min);
        while (Copies() < before + count) {
            Require(Clock::now() < limit, "no preview on the card: " + Path());
            Move();
        }
    }
    // As many draws in a move. A preview may leave the card only when that is late: in views so large that
    // they have two pictures now and then, in others hardly ever. The first draws find the program's host
    // reads of before.
    void StayOnCard(int draws, std::string const& what, std::function<void()> const& eachDraw = {})
    {
        MoveOnCard(3);
        const int64_t reads = Reads(), copies = Copies(), busy = Busy();
        const size_t few = int64_t(m_width) * m_height > 2560 * 1440 ? 2 + size_t(draws) / 5 : 2;
        // By the camera of the preview: more than one draw can show it.
        std::set<int64_t> late;
        int64_t lastBusy = busy;
        for (int i = 0; i < draws; ++i) {
            Move();
            const VtDictionary stats = m_host->Stats();
            Require(OnCard(stats), what + ": a preview left the card: " + Path());
            if (Text(stats, "presentationPath") != "gpu" || Busy(stats) > lastBusy)
                late.insert(Number(stats, "displayedCameraRevision"));
            lastBusy = Busy(stats);
            if (eachDraw) eachDraw();
            std::this_thread::sleep_for(4ms);
        }
        Require(late.size() <= few, what + ": the card is late with " + std::to_string(late.size()) + " previews: " + Path());
        Require(Reads() - reads <= Busy() - busy, what + ": previews were read back: " + Path());
        Require(Copies() >= copies + draws / 8, what + ": few previews were shown: " + Path());
    }
    // Draws one view until its preview is on show, from the card with the setting on; the render waits as
    // long as it can be told to, or until Finish.
    static constexpr auto kRest = 2000ms;
    Picture Rest(double degrees, TfToken const& texture = HdAovTokens->color, bool colour = true)
    {
        m_host->Set(TfToken("prism:preview:refinementDelayMs"), VtValue(int(kRest.count())));
        int64_t given = 0;
        for (int attempt = 0; attempt < 3; ++attempt) {
            const int64_t busy = Busy();
            // A preview, also when this view is on show already.
            Turn(degrees + 1);
            m_host->Draw();
            Turn(degrees);
            const auto start = m_rested = Clock::now();
            while (Clock::now() - start < 250ms || !Current()) {
                Require(Clock::now() - start < 3min, "no picture of the view: " + Path());
                m_host->Draw();
                std::this_thread::sleep_for(2ms);
            }
            // It may have come after the last draw.
            given = Textures();
            m_host->Draw();
            // A picture that the card was late with is not asked for again: another preview.
            if (Busy() == busy) break;
        }
        if (m_onCard && colour)
            Require(Text("presentationPath") == "gpu" && (m_kind == "native" || Textures() > given),
                    "no preview on the card at rest: " + Path());
        return ReadTexture(m_host->GetHgi(), m_host->Texture(texture));
    }
    // Until then the preview of the last Rest is on show, before the render goes on.
    Clock::time_point RestEnds() const { return m_rested + kRest * 3 / 4; }
    Picture Shown(TfToken const& texture = HdAovTokens->color)
    {
        return ReadTexture(m_host->GetHgi(), m_host->Texture(texture));
    }
    Picture Finish()
    {
        m_host->Set(TfToken("prism:preview:refinementDelayMs"), VtValue(30));
        Turn(0);
        const auto limit = Clock::now() + 5min;
        do {
            m_host->Draw();
            Require(Clock::now() < limit, "the render did not converge");
            std::this_thread::sleep_for(2ms);
        } while (!m_host->Converged() || Text("devicePreparing") == "1" || Text("prismGpuPreview") == "1");
        m_host->Draw();
        return Shown();
    }
    // The prim under a pixel of the view that is drawn.
    SdfPath PickAt(int x, int y)
    {
        GfFrustum frustum = m_scene.frustum;
        const GfMatrix4d camera = m_view.GetInverse();
        frustum.SetPositionAndRotationFromMatrix(camera);
        return m_host->Pick(frustum.ComputeNarrowedFrustum(
            GfVec2d((2.0 * x + 1) / m_width - 1, (2.0 * y + 1) / m_height - 1), GfVec2d(1.0 / m_width, 1.0 / m_height)));
    }
    int Width() const { return m_width; }
    int Height() const { return m_height; }

private:
    Scene const& m_scene;
    std::string m_kind;
    std::unique_ptr<Host> m_host;
    GfMatrix4d m_view{1.0};
    int m_width = 0, m_height = 0, m_step = 0;
    bool m_onCard = false;
    Clock::time_point m_rested;
};

using Hosts = std::vector<std::string>;

void Same(Picture const& card, Picture const& host, std::string const& what)
{
    const float largest = Largest(card, host);
    if (largest > kLargest && card.channels == 4 && card.values.size() == host.values.size())
        for (size_t i = 0, shown = 0; i < card.values.size() && shown < 12; i += 4)
            if (std::abs(card.values[i + 1] - host.values[i + 1]) > kLargest) {
                ++shown;
                std::cout << "  pixel " << i / 4 % size_t(card.width) << ' ' << i / 4 / size_t(card.width) << ": ";
                for (size_t c = 0; c < 4; ++c) std::cout << card.values[i + c] << ' ';
                std::cout << "through host memory: ";
                for (size_t c = 0; c < 4; ++c) std::cout << host.values[i + c] << ' ';
                std::cout << '\n';
            }
    Require(largest <= kLargest, what + " differs by " + std::to_string(largest) + " from the one through host memory, in " +
                (card.channels == 4 ? std::to_string(Different(card, host)) : std::string("some")) + " pixels");
}

// ---- parts -------------------------------------------------------------------------------------------

// Each program shows the pictures of one that keeps no preview on the card, and gets them there.
void Pictures(Scene const& scene, std::string const& kind)
{
    View card(scene, kind, true), host(scene, kind, false);
    card.StayOnCard(60, "a move");
    host.Finish();
    Require(host.Textures() == 0 && host.Copies() == 0, "textures were given with the setting off: " + host.Path());
    for (char const* correction : {"disabled", "sRGB"}) {
        card->SetColorCorrection(TfToken(correction));
        host->SetColorCorrection(TfToken(correction));
        for (double degrees : {-3.0, 2.0, 5.0}) {
            const int64_t given = card.Textures(), reads = card.Reads(), busy = card.Busy();
            const Picture shown = card.Rest(degrees);
            Require(card.Textures() > given && card.Reads() - reads <= card.Busy() - busy,
                    "a view at rest left the card: " + card.Path());
            const std::string what = std::string("a preview (") + correction + ")";
            Same(shown, host.Rest(degrees), what);
            Same(card.Shown(HdAovTokens->depth), host.Shown(HdAovTokens->depth), what + ": its depth");
            if (kind == "own") break;
        }
        Same(card.Finish(), host.Finish(), "the finished picture");
        if (kind == "own") break;
    }
    std::cout << card.Path() << '\n';
}

// The program's tasks draw over what they were given: a picture shown again is the same.
void ShownAgain(Scene const& scene, std::string const& kind)
{
    const bool native = kind == "native";
    View card(scene, kind, true), host(scene, kind, false);
    card.MoveOnCard(5);
    for (bool selected : {false, true}) {
        // The highlight of PrismRT's own task leaves the card.
        if (selected && native) break;
        for (View* view : {&card, &host}) (*view)->Select(selected ? SdfPathVector{scene.prims.front()} : SdfPathVector());
        const Picture first = card.Rest(3.0);
        const Picture depth = card.Shown(HdAovTokens->depth);
        const int64_t given = card.Textures(), copies = card.Copies();
        // Until the render may go on: a slow machine draws fewer.
        int draws = 0;
        for (; draws < 100 && Clock::now() < card.RestEnds(); ++draws) {
            DrawOver(card->GetHgi(), card->Texture(HdAovTokens->color), card->Texture(HdAovTokens->depth));
            if (draws == 0) {
                Require(card.Shown().values[0] == 3 && card.Shown(HdAovTokens->depth).values[0] == 0.25f,
                        "nothing was drawn over the textures");
            }
            card->Draw();
        }
        Require(card.Copies() == copies, "an unchanged picture was copied again");
        Require(draws >= 5, "too few draws before the render goes on: " + std::to_string(draws));
        Require(native ? card.Number("nativeTaskRuns") > draws && given == 0
                       : card.Textures() == given + draws,
                "a picture shown again has no texture: " + card.Path());
        Require(Largest(card.Shown(), first) == 0, "a picture shown again changes");
        Require(Largest(card.Shown(HdAovTokens->depth), depth) == 0, "the depth of a picture shown again changes");
        Same(first, host.Rest(3.0), selected ? "a preview with a highlight" : "a preview");
        Same(depth, host.Shown(HdAovTokens->depth), "its depth");
    }
}

// The prims under some pixels of the view that is drawn.
SdfPathVector Picks(View& view, std::vector<GfVec2i> const& pixels)
{
    SdfPathVector prims;
    for (GfVec2i const& pixel : pixels) prims.push_back(view.PickAt(pixel[0], pixel[1]));
    return prims;
}

// A pick when the render thread is one preview ahead of the viewport finds what the viewport shows.
void PickBehind(View& card, View& host)
{
    std::vector<GfVec2i> grid, pixels;
    for (int y = 15; y < host.Height(); y += 30)
        for (int x = 15; x < host.Width(); x += 30) grid.emplace_back(x, y);
    (void)host.Rest(2.0);
    const SdfPathVector first = Picks(host, grid);
    (void)host.Rest(12.0);
    const SdfPathVector second = Picks(host, grid);
    // A few pixels in which the two views differ.
    SdfPathVector shown;
    for (size_t i = 0; i < grid.size() && pixels.size() < 8; ++i)
        if (first[i] != second[i]) pixels.push_back(grid[i]), shown.push_back(first[i]);
    Require(pixels.size() == 8, "the picks of the two views hardly differ");
    // Again before passes take the preview's place: they have other ids at the edges.
    (void)host.Rest(2.0);
    shown = Picks(host, pixels);
    Require(Clock::now() < host.RestEnds(), "this computer is too slow for the picks");
    int slow = 0;
    for (int attempt = 0; attempt < 50; ++attempt) {
        (void)card.Rest(2.0);
        const auto start = Clock::now();
        if (!card.DrawBehind(12.0, false)) continue;
        const SdfPathVector picked = Picks(card, pixels);
        if (Clock::now() - start > View::kRest * 3 / 4) { // passes may have taken its place
            ++slow;
            continue;
        }
        Require(picked == shown, "a pick finds a preview that is not on show yet");
        std::cout << "a pick behind the render thread, at attempt " << attempt + 1 << '\n';
        return;
    }
    throw std::runtime_error((slow ? "this computer is too slow for the picks, " + std::to_string(slow) + " of 50 times: "
                                   : std::string("no preview came after a draw: ")) + card.Path());
}

// The highlight in a move lies on the prim as the picture on show has it, not as a newer preview has.
void HighlightInAMove(View& card, View& host, std::string const& kind, SdfPath const& prim)
{
    card->Select({prim});
    host->Select({prim});
    const Picture before = host.Rest(2.0), after = host.Rest(12.0);
    Require(Different(before, after) > 1000, "the two views do not differ");
    if (kind == "controller") {
        for (int attempt = 0; attempt < 50; ++attempt) {
            (void)card.Rest(2.0);
            if (!card.DrawBehind(12.0, true)) continue;
            Same(card.Shown(), before, "the highlight with a newer preview there");
            std::cout << "a highlight behind the render thread, at attempt " << attempt + 1 << '\n';
            return;
        }
        throw std::runtime_error("no preview came in the middle of a draw: " + card.Path());
    }
    // The engine's draws cannot be stopped: whichever view it shows, all of it is of that view.
    (void)card.Rest(2.0);
    const auto limit = Limit(3min);
    int behind = 0;
    for (int i = 0; i < 50; ++i) {
        const Picture &wanted = i % 2 ? before : after, &last = i % 2 ? after : before;
        card.Turn(i % 2 ? 2.0 : 12.0);
        // Until it was on show once.
        for (;;) {
            Require(Clock::now() < limit, "a view was not shown in the move: " + card.Path());
            card->Draw();
            const Picture picture = card.Shown();
            if (Largest(picture, wanted) <= kLargest) break;
            if (Largest(picture, last) > kLargest)
                Same(picture, Different(picture, wanted) < Different(picture, last) ? wanted : last, "a highlight in a move");
            ++behind;
        }
    }
    std::cout << "highlights in a move: 50 views, " << behind << " draws of the one before\n";
}

// Hydra's own selection and picks while the view moves: on the card, without a read, and the same.
void Selection(Scene const& scene, std::string const& kind)
{
    View card(scene, kind, true), host(scene, kind, false);
    SdfPathVector const prims = scene.prims;
    card.StayOnCard(10, "a move without a selection");
    // The first preview after a selection has its highlight.
    for (int round = 0; round < 4; ++round) {
        // A draw may find a pass on show, and read the preview that comes before the task maps: another move.
        for (int attempt = 0;; ++attempt) {
            Require(attempt < 20, "no preview at a new selection: " + card.Path());
            card.MoveOnCard(2);
            card->Select({prims[size_t(round) % prims.size()]});
            const int64_t reads = card.Reads(), given = card.Textures();
            card.Move();
            const bool preview = card.Textures() > given;
            Require(!preview || (card.Reads() == reads && card.OnCard()),
                    "a new selection reads a preview: " + card.Path());
            card->Select({});
            if (preview) break;
        }
    }
    int highlighted = 0;
    for (SdfPath const& prim : prims) {
        card->Select({});
        host->Select({});
        const Picture plain = host.Rest(2.0);
        card->Select({prim});
        host->Select({prim});
        card.StayOnCard(20, "a move with a selection");
        const Picture shown = card.Rest(2.0), expected = host.Rest(2.0);
        Same(shown, expected, "the highlight of " + prim.GetString());
        highlighted += Different(expected, plain);
        // Right after a move, not only at rest.
        card.Move();
        Require(card.OnCard(), "the highlight left the card: " + card.Path());
    }
    std::cout << highlighted << " highlighted pixels\n";
    // As many as the prims have, without those behind others.
    Require(highlighted > 100000, "too little was highlighted: " + std::to_string(highlighted) + " pixels");
    // Resized while it moves, up to a size with two pictures only.
    for (auto [width, height] : {std::pair{301, 203}, {800, 450}, {3840, 2160}, {480, 360}}) {
        card.Resize(width, height);
        card.StayOnCard(width > 2000 ? 40 : 15, "a selection in a view of " + std::to_string(width) + " pixels");
    }
    // A pick at every draw, as a program does under the pointer.
    int found = 0;
    card.StayOnCard(40, "a pick at every draw", [&] { found += !card.PickAt(card.Width() / 2, card.Height() / 3).IsEmpty(); });
    Require(found == 40, "picks found nothing: " + std::to_string(found) + " of 40");
    // At rest they select what those of the other program select.
    card->Select({});
    host->Select({});
    (void)card.Rest(2.0);
    (void)host.Rest(2.0);
    int wrong = 0, prim = 0;
    const int64_t reads = card.Reads();
    for (int y = 20; y < card.Height(); y += 40)
        for (int x = 20; x < card.Width(); x += 40) {
            const SdfPath here = card.PickAt(x, y);
            prim += !here.IsEmpty();
            wrong += here != host.PickAt(x, y);
        }
    Require(card.Reads() == reads, "picks at rest read a preview");
    Require(prim > 50 && wrong == 0, std::to_string(wrong) + " picks select another prim, " + std::to_string(prim) + " any");
    PickBehind(card, host);
    HighlightInAMove(card, host, kind, prims.front());
    std::cout << card.Path() << '\n';
}

// Other outputs than the colour, before and after it.
void Outputs(Scene const& scene, std::string const& kind)
{
    View card(scene, kind, true), host(scene, kind, false);
    for (char const* name : {"depth", "primId", "color", "depth", "color", "primId"}) {
        const TfToken output(name);
        card.MoveOnCard(output == HdAovTokens->color ? 1 : 0);
        card->SetOutput(output);
        host->SetOutput(output);
        for (int i = 0; i < 5; ++i) card.Move(), host.Move();
        const Picture shown = card.Rest(2.0, HdAovTokens->color, output == HdAovTokens->color);
        const Picture expected = host.Rest(2.0);
        Require(shown.width == expected.width && !shown.values.empty() == !expected.values.empty(),
                std::string("the output ") + name + " has another texture");
        if (!expected.values.empty()) Same(shown, expected, std::string("the output ") + name);
        if (output != HdAovTokens->color) {
            card->SetOutput(HdAovTokens->color);
            host->SetOutput(HdAovTokens->color);
            card.StayOnCard(10, std::string("the colour after ") + name);
        }
    }
    // The textures of the last draw hold until the next one, whatever became of the buffers.
    for (int round = 0; round < 3; ++round) {
        card.MoveOnCard(2);
        const Picture before = card.Shown();
        if (round == 0) card.Resize(640, 360);
        if (round == 1) card->SetOutput(HdAovTokens->depth);
        if (round == 2) card.Set(kPresentation, false);
        Require(Largest(card.Shown(), before) == 0, "the shown texture changes before the next draw");
        card->Draw();
        card->SetOutput(HdAovTokens->color);
        card.Set(kPresentation, true);
        card.StayOnCard(5, "a move after the change");
    }
}

// Views of all sizes, two at a time, the setting switched, and PrismRT's own tasks beside.
void Changes(Scene const& scene, std::string const& kind)
{
    View card(scene, kind, true);
    const Picture finished = View(scene, kind, false).Finish();
    for (auto [width, height] : {std::pair{301, 203}, {64, 64}, {3840, 2160}, {150, 480}, {480, 360}}) {
        card.Resize(width, height);
        card.StayOnCard(10, "a view of " + std::to_string(width) + " pixels");
    }
    for (int round = 0; round < 3; ++round) {
        card.Set(kPresentation, false);
        for (int i = 0; i < 5; ++i) card.Move();
        const int64_t given = card.Textures();
        for (int i = 0; i < 10; ++i) card.Move();
        Require(card.Textures() == given && card.Text("presentationPath") == "host",
                "textures with the setting off: " + card.Path());
        card.Set(kPresentation, true);
        card.StayOnCard(10, "the setting on again");
    }
    Same(card.Finish(), finished, "the finished picture after the changes");
    {
        View second(scene, kind, true), native(scene, "native", true);
        second.Resize(320, 200);
        for (int i = 0; i < 4; ++i) {
            card.MoveOnCard(3);
            second.MoveOnCard(3);
            native.MoveOnCard(3);
        }
        Require(native.Number("nativeTaskRuns") > 0 && native.Textures() == 0 && second.Textures() > 0, "PrismRT's own tasks took textures: " + native.Path());
        Same(card.Finish(), finished, "the finished picture beside other views");
        second.Resize(480, 360);
        Same(second.Finish(), finished, "the finished picture of the second view");
        Same(native.Finish(), finished, "the finished picture of PrismRT's own tasks");
    }
    // A host that reads every colour is better served by host memory, and gets the card again.
    for (int i = 0; i < 40; ++i) {
        card.Move();
        std::this_thread::sleep_for(5ms);
        card->Buffer(HdAovTokens->color)->Map();
        card->Buffer(HdAovTokens->color)->Unmap();
    }
    Require(card.Text("presentationFallbackReason") == "the host reads the previews",
            "a program that reads every preview keeps them on the card: " + card.Path());
    card.StayOnCard(20, "a move after the reads");
    Same(card.Finish(), finished, "the finished picture after the reads");
}

// Programs that are no viewport, or cannot take textures now.
void Others(Scene const& scene, GlContext& context)
{
    const Picture finished = View(scene, "engine", false).Finish();
    {
        View map(scene, "map", true);
        const uint64_t objects = HgiObjectsMade(&map->GetHgi(), [&] { for (int i = 0; i < 3; ++i) map.Move(); });
        for (int i = 0; i < 60; ++i) map.Move();
        Require(map.Copies() == 0 && map.Textures() == 0 && map.Number("presentationCardPreviews") == 0 &&
                    map.Text("presentationNoTextures") == TfStringify(VtDictionary()),
                "a program that maps is treated as one that asks for textures: " + map.Path());
        const uint64_t later = HgiObjectsMade(&map->GetHgi(), [&] { for (int i = 0; i < 3; ++i) map.Move(); });
        Require(later == objects, "objects were made in the Hgi of a program that maps");
    }
    {
        View batch(scene, "batch", true);
        Same(batch.Finish(), finished, "the picture of a program that writes files");
        Require(batch.Textures() == 0, "a program that writes files gets previews: " + batch.Path());
    }
    for (std::string const kind : {"engine", "controller", "own"}) {
        View card(scene, kind, true);
        card.MoveOnCard(5);
        if (kMetal) continue; // and ends in the middle of a move
        // Another thread's context, or none, is no failure: nothing is given until it is back.
        GlContext other([](unsigned char const*) { return true; });
        Require(other.Current(true), "no second context");
        const int64_t given = card.Textures();
        for (int i = 0; i < 3; ++i) (void)card->Buffer(HdAovTokens->color)->GetResource(false);
        Require(card.Textures() == given, "textures in another context: " + card.Path());
        other.Current(false);
        for (int i = 0; i < 3; ++i) (void)card->Buffer(HdAovTokens->color)->GetResource(false);
        Require(card.Textures() == given, "textures without a context: " + card.Path());
        Require(context.Current(true), "the context is gone");
        card.StayOnCard(10, "the context is back");
        // The program ends in the middle of a move, twice without its context.
    }
    {
        // Another Hgi than the textures were made with is refused, and the first one goes on.
        View card(scene, "controller", true);
        card.MoveOnCard(3);
        HgiUniquePtr const other = Hgi::CreatePlatformDefaultHgi();
        HdDriver driver{HgiTokens->renderDriver, VtValue(other.get())};
        TfErrorMark mark;
        dynamic_cast<IndexHost&>(*card).Delegate()->SetDrivers({&driver});
        Require(!mark.IsClean(), "another Hgi was taken");
        mark.Clear();
        card.StayOnCard(10, "a move after another Hgi");
    }
    for (int round = 0; round < 6; ++round) {
        auto card = std::make_unique<View>(scene, round % 2 ? "controller" : "engine", true);
        card->MoveOnCard(2 + round);
        if (round >= 4) context.Current(false);
        card.reset();
        context.Current(true);
        ForgetGraphicsErrors();
    }
}

// The depth that Map gives.
Picture MappedDepth(View& view)
{
    HdRenderBuffer* const buffer = view->Buffer(HdAovTokens->depth);
    Require(buffer && buffer->GetFormat() == HdFormatFloat32, "no float depth");
    Picture picture{int(buffer->GetWidth()), int(buffer->GetHeight()), 1, {}};
    if (auto const* const values = static_cast<const float*>(buffer->Map()))
        picture.values.assign(values, values + size_t(picture.width) * size_t(picture.height));
    buffer->Unmap();
    return picture;
}

// Share of the pixels whose depth changes by more than a sample's place in the pixel explains.
double Jump(Picture const& a, Picture const& b)
{
    Require(!a.values.empty() && a.values.size() == b.values.size(), "no depth to compare");
    size_t changed = 0;
    for (size_t i = 0; i < a.values.size(); ++i) changed += !(std::abs(a.values[i] - b.values[i]) <= 0.002f);
    return double(changed) / double(a.values.size());
}

// The finished picture comes through host memory, uploaded by the program: its depth goes on from the last
// preview's on the card.
void Settled(Scene const& scene, std::string const& kind)
{
    View card(scene, kind, true), host(scene, kind, false);
    card.MoveOnCard(5);
    // The preview of the view that then finishes, and as large.
    for (View* view : {&card, &host}) (*view)->Set(TfToken("prism:preview:maxDimension"), VtValue(480));
    const int64_t copies = card.Copies();
    (void)card.Rest(0);
    const Picture preview = card.Shown(HdAovTokens->depth), previewMapped = MappedDepth(card);
    Require(card.Copies() > copies && card.Text("presentationPath") == "gpu",
            "the last preview left the card: " + card.Path());
    (void)host.Rest(0);
    const Picture hostPreview = host.Shown(HdAovTokens->depth);
    (void)host.Finish();
    const Picture hostFinished = host.Shown(HdAovTokens->depth);
    (void)card.Finish();
    const Picture finished = card.Shown(HdAovTokens->depth);
    const double jump = Jump(preview, finished), hostJump = Jump(hostPreview, hostFinished);
    const auto [least, most] = std::minmax_element(finished.values.begin(), finished.values.end());
    std::cout << "depth " << *least << " to " << *most << ", changes in " << 100 * jump
              << " % of the pixels, through host memory in " << 100 * hostJump << " %\n";
    Require(*most - *least > 0.05f, "the depth is flat");
    Require(preview.values == previewMapped.values || !kMetal, "the preview's depth is not the one that Map gives");
    Require(finished.values == MappedDepth(card).values || !kMetal, "the finished depth is not the one that Map gives");
    Same(finished, hostFinished, "the finished depth");
    Require(jump <= hostJump + 0.001, "the depth jumps when the picture finishes");
}

// A copy that goes wrong is found before it shows, and the previews go on through host memory.
void Faults(Scene const& scene, std::string const& kind)
{
    const Picture finished = View(scene, kind, false).Finish();
    for (std::string const fault : {"colour", "depth", "stale", "late"}) {
        View card(scene, kind, true);
        TfSetenv("PRISM_TEST_GPU_PRESENTATION_FAULT", fault);
        const std::string reason = fault == "late" ? "late" : fault == "stale" ? "the depth" : "the " + fault;
        const auto limit = Limit(2min);
        while (card.Text("presentationFallbackReason").find(reason) == std::string::npos) {
            Require(Clock::now() < limit, "the fault '" + fault + "' was not found: " + card.Path());
            card.Move();
        }
        const int64_t given = card.Textures();
        Require(fault == "stale" ? given >= 1 : given == 0, "textures with the fault '" + fault + "': " + card.Path());
        for (int i = 0; i < 10; ++i) card.Move();
        Require(card.Textures() == given, "textures after the fault '" + fault + "': " + card.Path());
        TfSetenv("PRISM_TEST_GPU_PRESENTATION_FAULT", "");
        Same(card.Finish(), finished, "the finished picture after the fault '" + fault + "'");
        card.Set(kPresentation, false);
        card.Move();
        card.Set(kPresentation, true);
        card.StayOnCard(5, "the setting on again after a fault");
    }
}

// Windows chooses the card of a context: another try would give the same one.
void SkipOtherCard([[maybe_unused]] View const& view)
{
#if defined(_WIN32)
    if (view.Text("presentationFallbackReason").find("graphics device") != std::string::npos)
        throw Skip("OpenGL runs on another graphics card than the render: " + view.Path());
#endif
}

// The device is lost in the middle of a move (PRISM_GPU_SIMULATE_DEVICE_LOST).
void Lost(Scene const& scene)
{
    View card(scene, "engine", true, "auto");
    const auto limit = Clock::now() + 3min;
    while (card.Text("prismDevice").find("GPU device lost") == std::string::npos) {
        Require(Clock::now() < limit, "the device was not lost: " + card.Path());
        card.Move();
        SkipOtherCard(card);
    }
    Require(card.Textures() > 0, "the device was lost before the first texture: " + card.Path());
    for (int i = 0; i < 20; ++i) card.Move();
    const int64_t given = card.Textures();
    for (int i = 0; i < 20; ++i) card.Move();
    Require(card.Textures() == given && card.Text("presentationPath") == "host", "textures of a lost device: " + card.Path());
    Require(!card.Finish().values.empty(), "no picture without the device");
}

// Negative where it is not measured.
double ResidentMiB()
{
#if defined(__linux__)
    malloc_trim(0);
    long total = 0, resident = 0;
    if (std::FILE* file = std::fopen("/proc/self/statm", "r")) {
        if (std::fscanf(file, "%ld %ld", &total, &resident) != 2) resident = 0;
        std::fclose(file);
    }
    return double(resident) * double(sysconf(_SC_PAGESIZE)) / (1 << 20);
#elif defined(__APPLE__)
    // With what Metal holds, which is the same memory.
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS) return -1;
    return double(info.phys_footprint) / (1 << 20);
#elif defined(_WIN32)
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                              sizeof(counters))) return -1;
    return double(counters.PrivateUsage) / (1 << 20);
#else
    return -1;
#endif
}

// The card's free memory; negative of drivers that do not tell.
int FreeCardMiB()
{
#if defined(__APPLE__)
    return -1;
#else
    GLint kilobytes = -1024;
    glGetIntegerv(0x9049 /* GL_GPU_MEMORY_INFO_CURRENT_AVAILABLE_VIDMEM_NVX */, &kilobytes);
    while (glGetError() != GL_NO_ERROR) kilobytes = -1024;
    return kilobytes / 1024;
#endif
}

// Some thousand draws with a selection and picks, and moves that stop: the memory and the Hgi objects,
// against the same through host memory.
struct Used {
    // MiB, the least of the second half of the rounds above the least of the first
    double host = 0;
    int card = 0;
    uint64_t objects = 0; // the most in 400 draws
};

Used Work(View& view, SdfPath const& selected)
{
    constexpr int kWarmUp = 3, kRounds = 8;
    // The first draw loads the scene, without which nothing can be selected.
    (void)view.Finish();
    const Picture plain = view.Rest(2.0);
    view->Select({selected});
    Require(Different(view.Rest(2.0), plain) > 1000, "nothing was highlighted");
    Used used;
    double least[2] = {INFINITY, INFINITY};
    int free = 0, most[2] = {INT_MIN, INT_MIN};
    for (int round = 0; round < kWarmUp + kRounds; ++round) {
        if (round == kWarmUp) {
            free = FreeCardMiB();
        }
        // A draw that is late on a busy machine ends no move.
        view->Set(TfToken("prism:preview:refinementDelayMs"), VtValue(2000));
        for (int i = 0; i < 20; ++i) view.Move();
        const uint64_t objects = HgiObjectsMade(&view->GetHgi(), [&] {
            for (int i = 0; i < 400; ++i) {
                view.Move();
                if (i % 10 == 0) (void)view.PickAt(100, 100);
            }
        });
        // The draws after a move free the textures.
        (void)view.Finish();
        for (int i = 0; i < 12; ++i) view->Draw();
        if (round < kWarmUp) continue;
        used.objects = std::max(used.objects, objects);
        // Storage that comes and goes between two rounds is no growth.
        const double resident = ResidentMiB();
        double& half = least[round - kWarmUp >= kRounds / 2];
        half = std::min(half, resident);
        const int left = FreeCardMiB(), more = free - left;
        most[round - kWarmUp >= kRounds / 2] = std::max(most[round - kWarmUp >= kRounds / 2], left);
        std::cout << "  " << (round - kWarmUp + 1) * 400 << " draws: resident "
                  << (resident < 0 ? "not measured" : std::to_string(resident) + " MiB") << ", more on the card "
                  << (free < 0 ? "not measured" : std::to_string(more) + " MiB") << ", " << objects
                  << " Hgi objects\n";
    }
    used.host = least[1] - least[0];
    used.card = most[0] - most[1];
    return used;
}

void Memory(Scene const& scene, std::string const& kind)
{
    Used card, host;
    {
        View view(scene, kind, true);
        view.MoveOnCard(3);
        card = Work(view, scene.prims.front());
        std::cout << view.Path() << '\n';
        // One for each move that ended: the first tiles of the picture lie over its last preview.
        Require(view.Reads() <= 12, "previews were read back");
    }
    {
        View view(scene, kind, false);
        host = Work(view, scene.prims.front());
        std::cout << view.Path() << std::endl;
    }
#if defined(__linux__)
    constexpr double kOwnStorage = 8;
#else
    constexpr double kOwnStorage = 32;
#endif
    // The two halves are some 1,700 draws apart. Outside of Linux the drivers' own storage counts, which comes
    // and goes: on macOS by more than 8 MiB in some runs without growth over eight times as many draws.
    Require(card.host < std::max(host.host, 0.0) + kOwnStorage && card.card < 8,
            "the memory grows by " + std::to_string(card.host) + " MiB, through host memory by " +
                std::to_string(host.host) + ", on the card by " + std::to_string(card.card));
    Require(card.objects <= host.objects + 40, "each draw makes Hgi objects");
    if (ResidentMiB() < 0) throw Skip("the host memory is not measured on this system; the rest passed");
}

// A program that asks outside of a frame of its Hgi, thousands of times.
void Unframed(Scene const& scene)
{
    constexpr int kWarmUp = 1000, kAnswers = 7000, kOfOnePicture = 250;
    View card(scene, "own", true);
    card.MoveOnCard(5);
    HdRenderBuffer* const colour = card->Buffer(HdAovTokens->color);
    HdRenderBuffer* const depth = card->Buffer(HdAovTokens->depth);
    double least[2] = {INFINITY, INFINITY}; // MiB, of the two halves
    const auto limit = Limit(10min);
    for (int answers = 0, round = 0;; ++round) {
        Require(Clock::now() < limit, "pictures at rest have few textures: " + card.Path());
        (void)card.Rest(round % 2 ? 2.0 : 3.0);
        // Now the card has finished what was asked of it before, which holds memory until then.
        if (answers >= kWarmUp) {
            double& half = least[answers >= (kWarmUp + kAnswers) / 2];
            half = std::min(half, ResidentMiB());
        }
        if (answers >= kAnswers) break;
        // Until the render goes on, which takes the preview away.
        for (int i = 0; i < kOfOnePicture; ++i, ++answers) {
            colour->Resolve();
            depth->Resolve();
            if (!colour->GetResource(false).IsHolding<HgiTextureHandle>()) break;
            Require(depth->GetResource(false).IsHolding<HgiTextureHandle>(), "a picture without its depth: " + card.Path());
        }
    }
    const double grown = least[1] - least[0];
    std::cout << kAnswers - kWarmUp << " pictures outside of a frame: " << grown << " MiB\n";
    // The driver keeps some hundred MiB at times. Textures that stay would be thousands, and so
    // would Metal's own objects without an autorelease pool round each answer.
    Require(grown < 512, "each picture outside of a frame leaves memory behind");
}

Scene Load(std::string const& file, std::string const& camera)
{
    Scene scene;
    scene.stage = UsdStage::Open(file);
    Require(bool(scene.stage), "cannot open the scene");
    const GfCamera view = UsdGeomCamera(scene.stage->GetPrimAtPath(SdfPath(camera))).GetCamera(UsdTimeCode::EarliestTime());
    scene.camera = view.GetTransform();
    scene.frustum = view.GetFrustum();
    // The scene's own range is so wide that every depth is 1.
    scene.frustum.SetNearFar(GfRange1d(100, 3000));
    for (UsdPrim const& prim : scene.stage->Traverse())
        if (prim.IsA<UsdGeomGprim>()) scene.prims.push_back(prim.GetPath());
    Require(!scene.prims.empty(), "nothing to select");
    return scene;
}

void Run(std::string const& part, Scene const& scene, GlContext& context);

// Every part that wants previews on the card fails without them.
void Off(Scene const& scene, GlContext& context)
{
    for (char const* part : {"pictures:engine", "pictures:controller", "pictures:own", "again:engine",
                             "again:controller", "again:native", "selection:engine", "selection:controller",
                             "outputs:engine", "outputs:controller", "changes:engine", "changes:controller", "others",
                             "faults:engine", "faults:own", "memory:engine", "memory:controller",
                             "settled:engine", "settled:controller", "settled:native", "unframed"}) {
        g_featureOff = true;
        std::string error;
        try {
            Run(part, scene, context);
        } catch (std::exception const& e) {
            error = e.what();
        }
        g_featureOff = false;
        TfSetenv("PRISM_TEST_GPU_PRESENTATION_FAULT", "");
        std::cout << part << " with the setting off: " << (error.empty() ? "passed" : error) << std::endl;
        Require(error.find("no preview on the card") == 0 || error.find("the fault") == 0,
                std::string(part) + " does not notice that the setting is off");
    }
}

void Run(std::string const& part, Scene const& scene, GlContext& context)
{
    const size_t colon = part.find(':');
    const std::string name = part.substr(0, colon), kind = colon == std::string::npos ? "engine" : part.substr(colon + 1);
    if (name == "pictures") Pictures(scene, kind);
    else if (name == "again") ShownAgain(scene, kind);
    else if (name == "selection") Selection(scene, kind);
    else if (name == "outputs") Outputs(scene, kind);
    else if (name == "changes") Changes(scene, kind);
    else if (name == "others") Others(scene, context);
    else if (name == "faults") Faults(scene, kind);
    else if (name == "off") Off(scene, context);
    else if (name == "lost") Lost(scene);
    else if (name == "memory") Memory(scene, kind);
    else if (name == "settled") Settled(scene, kind);
    else if (name == "unframed") Unframed(scene);
    else throw std::runtime_error("no such part");
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 5) return 2;
    const std::string part = argv[1];
    try {
        TfSetenv("PRISM_CACHE_DIR", argv[4]);
        const Scene scene = Load(argv[2], argv[3]);
        // The graphics card that renders: the first whose OpenGL takes its previews.
        for (int card = 0;; ++card) {
            int seen = 0;
            GlContext context([&](unsigned char const*) { return seen++ == card; });
            if (!context.Current(true)) throw Skip("no OpenGL context on the graphics card that renders");
            if (!LoadGraphics()) throw std::runtime_error("no OpenGL functions");
            if (part != "lost") {
                View probe(scene, "engine", true);
                const auto limit = Clock::now() + 5min;
                while (probe.Copies() == 0 && probe.Text("presentationFallbackReason").find("graphics device") == std::string::npos) {
                    const std::string device = probe.Text("prismDevice");
                    if (device.find("llvmpipe") != std::string::npos || device.find("no Vulkan") != std::string::npos ||
                        device.find("no Metal") != std::string::npos)
                        throw Skip("no graphics card: " + device);
                    Require(Clock::now() < limit, "no preview on the card: " + probe.Path());
                    probe.Move();
                }
                if (probe.Copies() == 0) SkipOtherCard(probe);
                if (probe.Copies() == 0) continue;
            }
            Run(part, scene, context);
            std::cout << part << ": passed" << std::endl;
            return 0;
        }
    } catch (Skip const& skip) {
        std::cout << "skipped: " << skip.what() << '\n';
        return kSkipped;
    } catch (std::exception const& error) {
        std::cout << "FAILED: " << part << ": " << error.what() << std::endl;
        return 1;
    }
}
