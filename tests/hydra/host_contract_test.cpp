// hdPrism inside a third-party Hydra host (docs/hydra_internals.md, "Third-party hosts"). The host here is a plain Hydra 1 application: it creates the
// delegate by plugin id, builds its own HdRenderIndex fed by the UsdImaging
// scene indices, drives an HdxTaskController through HdEngine, and talks to
// the delegate only through HdRenderDelegate (SetRenderSetting, Stop) and
// HdRenderPass::IsConverged. Each mode checks one part of that contract:
//
//   alpha SCENE                   (0,0,0,0) clear, dome camera visibility off:
//                                 background alpha 0, premultiplied colour
//   settings-before-index SCENE   SetRenderSetting before the render index
//   converge-without-execute SCENE
//   repeated-execute SCENE        Execute cost; accumulation never restarts
//   preview-wait SCENE            Execute waits for the preview of a new camera
//   two-delegates SCENE           two live delegates render as one alone
//   create-destroy SCENE CYCLES [DEVICE]  create/render/stop/destroy; memory per cycle
//   working-spaces SCENE          two delegates, different working spaces
//   textures DIR                  no open handle on textures; same-path edits
//   texture-reload DIR TARGET SPELLING [DEVICE]  HdResourceRegistry::ReloadResource of one
//                                 texture (TARGET material|dome; SPELLING forward|resolved|
//                                 backslash|lowercase|none)
//   stop-latency SCENE CAMERA DEVICE WIDTH HEIGHT [REPEATS] [MEDIAN_MS] [MAX_MS]
//   teardown-compiling SCENE CAMERA MAX_MS [WAIT_MS]  teardown with a GPU compile in flight; exit beside it
//   exit-creating SCENE CAMERA             exit while an abandoned Vulkan device creation runs
//   teardown-creating SCENE CAMERA MAX_MS  teardown while the Vulkan device is being created
//   denoised-color SCENE          the colour AOV is the denoised colour with the
//                                 denoiser on (float and half), raw with it off;
//                                 off plus a bound 'denoised' AOV gives both;
//                                 the denoisedSamples statistic
//   tile-progress SCENE           Map() during a pass shows its finished tiles;
//                                 the converged image is unchanged by mapping
//   image-revision SCENE          the imageRevision statistic changes with the mapped
//                                 AOVs, whatever changes them; a host that skips
//                                 Executes by it ends with the final image
//   scene-index-tasks SCENE       the scene-index path (HdRendererPlugin::CreateRenderer
//                                 with HdxTaskControllerSceneIndex, as UsdImagingGLEngine):
//                                 tasks created with prism:hydra:nativeTasks off stay the
//                                 stock ones; "launcher" (PRISM_HYDRA_NATIVE_TASKS=1): Prism's
//                                 or the stock pick task, switched between frames
//   delegate-state                GetRenderSettingsVersion, IsPaused, IsStopped, the
//                                 version statistics and the imageRevision setting
//   scene-filter-plugins SCENE    the scene filters as scene index plugins of PrismRT:
//                                 their order, applied once by the host's render index
//                                 or by a delegate without a renderer name
//   scene-index-filters SCENE CAMERA  the scene-index path with and without the host
//                                 applying the renderer's plugins: once, same image
//   authored-backdrop SCENE       the backdrop from a RenderSettings prim: in the first
//                                 frame, edited, and in another stage after it, without an
//                                 error, with the images of a host that sets it
//   pick-selection SCENE HOST     Hydra's stock pick and selection tasks on PrismRT's id
//                                 AOVs (HOST classic or scene-index), nativeTasks off and on;
//                                 usdview's clicks on pixel edges
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#undef interface
#endif

#include <prism/renderer.h>

#include "hydra/implicit_mesh_scene_index.h"
#include "hydra/preview_wait_policy.h"
#include "recording_hgi.h"

#include <pxr/pxr.h>
#include <pxr/base/gf/camera.h>
#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/diagnosticMgr.h>
#include <pxr/base/gf/half.h>
#include <pxr/imaging/hd/engine.h>
#include <pxr/imaging/hd/legacyRenderControlInterface.h>
#include <pxr/imaging/hd/mergingSceneIndex.h>
#include <pxr/imaging/hd/pluginRendererUniqueHandle.h>
#include <pxr/imaging/hd/renderer.h>
#include <pxr/imaging/hd/rendererCreateArgsSchema.h>
#include <pxr/imaging/hd/rendererPlugin.h>
#include <pxr/imaging/hd/rendererPluginHandle.h>
#include <pxr/imaging/hdx/pickTask.h>
#include <pxr/imaging/hdx/selectionTracker.h>
#include <pxr/imaging/hd/selection.h>
#include <pxr/imaging/hd/retainedSceneIndex.h>
#include <pxr/imaging/hd/legacyTaskSchema.h>
#include <pxr/imaging/hd/legacyTaskFactory.h>
#include <pxr/imaging/hd/task.h>
#include <pxr/usdImaging/usdImaging/selectionSceneIndex.h>
#include <pxr/imaging/hdx/taskControllerSceneIndex.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/sphere.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/imaging/hd/filteringSceneIndex.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/pluginRenderDelegateUniqueHandle.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/rendererPluginRegistry.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdx/renderTask.h>
#include <pxr/imaging/hdx/taskController.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hdsi/implicitSurfaceSceneIndex.h>
#include <pxr/imaging/hdsi/lightLinkingSceneIndex.h>
#include <pxr/imaging/hdsi/extComputationPrimvarPruningSceneIndex.h>
#include <pxr/imaging/hdsi/renderSettingsFilteringSceneIndex.h>
#include <pxr/imaging/hdsi/sceneGlobalsSceneIndex.h>
#include <pxr/imaging/hd/resourceRegistry.h>
#include <pxr/imaging/hd/sceneIndexPluginRegistry.h>
#include <pxr/usd/ar/resolver.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImaging/sceneIndices.h>
#include <pxr/usdImaging/usdImaging/stageSceneIndex.h>
#include <OpenImageIO/imagebuf.h>
#include <OpenImageIO/imagebufalgo.h>
#include <tbb/global_control.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <sstream>
#include <thread>
#include <tuple>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {
using Clock = std::chrono::steady_clock;
double Milliseconds(Clock::duration d)
{ return std::chrono::duration<double, std::milli>(d).count(); }

void Require(bool condition, std::string const &reason)
{ if (!condition) throw std::runtime_error(reason); }

void SetEnvironment(char const *name, std::string const &value)
{
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

// PRISM_TEST_RANDOM_SHADER_SALT: shaders from now on are ones no cache (nor
// the driver's) has seen, so they compile for real.
void NewShaders()
{
    if (!std::getenv("PRISM_TEST_RANDOM_SHADER_SALT")) return;
    static uint64_t serial = 0;
    // A number (PRISM_SHADER_SALT is an unsigned define).
    SetEnvironment("PRISM_VULKAN_SHADER_SALT",
                   std::to_string((uint64_t(Clock::now().time_since_epoch().count()) + ++serial) % 1000000007u));
}

// Warnings the delegate issues (TF_WARN), counted per test.
class WarningCapture final : public TfDiagnosticMgr::Delegate {
public:
    WarningCapture() { TfDiagnosticMgr::GetInstance().AddDelegate(this); }
    ~WarningCapture() override { TfDiagnosticMgr::GetInstance().RemoveDelegate(this); }
    void IssueError(TfError const &error) override {
        std::lock_guard lock(_mutex);
        _errors.push_back(error.GetCommentary());
    }
    void IssueFatalError(TfCallContext const &, std::string const &) override {}
    void IssueStatus(TfStatus const &) override {}
    void IssueWarning(TfWarning const &warning) override {
        std::lock_guard lock(_mutex);
        _warnings.push_back(warning.GetCommentary());
    }
    std::vector<std::string> Warnings() const {
        std::lock_guard lock(_mutex);
        return _warnings;
    }
    // Errors, coding errors among them.
    std::vector<std::string> Errors() const {
        std::lock_guard lock(_mutex);
        return _errors;
    }
private:
    mutable std::mutex _mutex;
    std::vector<std::string> _warnings, _errors;
};

// A pass-through scene index the host uses to re-sync a prim (what a host's
// own scene index does when it decides a prim changed).
class Resync final : public HdSingleInputFilteringSceneIndexBase {
public:
    static TfRefPtr<Resync> New(HdSceneIndexBaseRefPtr const &input)
    { return TfCreateRefPtr(new Resync(input)); }
    HdSceneIndexPrim GetPrim(SdfPath const &path) const override
    { return _GetInputSceneIndex()->GetPrim(path); }
    SdfPathVector GetChildPrimPaths(SdfPath const &path) const override
    { return _GetInputSceneIndex()->GetChildPrimPaths(path); }
    void Dirty(SdfPath const &path, HdDataSourceLocatorSet const &locators)
    { _SendPrimsDirtied({{path, locators}}); }
protected:
    void _PrimsAdded(HdSceneIndexBase const &, HdSceneIndexObserver::AddedPrimEntries const &e) override
    { _SendPrimsAdded(e); }
    void _PrimsRemoved(HdSceneIndexBase const &, HdSceneIndexObserver::RemovedPrimEntries const &e) override
    { _SendPrimsRemoved(e); }
    void _PrimsDirtied(HdSceneIndexBase const &, HdSceneIndexObserver::DirtiedPrimEntries const &e) override
    { _SendPrimsDirtied(e); }
    void _PrimsRenamed(HdSceneIndexBase const &, HdSceneIndexObserver::RenamedPrimEntries const &e) override
    { _SendPrimsRenamed(e); }
private:
    explicit Resync(HdSceneIndexBaseRefPtr const &input)
        : HdSingleInputFilteringSceneIndexBase(input) {}
};

struct Options {
    std::string device = "cpu";
    int width = 64, height = 64, spp = 16;
    SdfPath camera;              // empty: a free camera at (0,0,cameraZ)
    double cameraZ = 4.0;
    std::string workingSpace;    // empty: the default
    bool settingsBeforeIndex = false;
    std::string backgroundPreparation;   // empty: the default
    // The host applies the plugin's scene filters itself (filters mode).
    bool hostFilters = false;
    SdfPath renderSettings;      // the active RenderSettings prim; empty: none
    // prism:denoise:enabled, a bound 'denoised' AOV and the colour's format
    // (denoised-color mode).
    bool denoise = false;
    bool bindDenoised = false;
    HdFormat colorFormat = HdFormatFloat32Vec4;
};

int64_t StatInt(VtDictionary const &stats, char const *name)
{
    auto it = stats.find(name);
    if (it == stats.end()) return -1;
    if (it->second.IsHolding<int64_t>()) return it->second.UncheckedGet<int64_t>();
    if (it->second.IsHolding<int>()) return it->second.UncheckedGet<int>();
    return -1;
}
bool StatBool(VtDictionary const &stats, char const *name)
{
    auto it = stats.find(name);
    return it != stats.end() && it->second.IsHolding<bool>() && it->second.UncheckedGet<bool>();
}
std::string StatString(VtDictionary const &stats, char const *name)
{
    auto it = stats.find(name);
    return it != stats.end() && it->second.IsHolding<std::string>() ? it->second.UncheckedGet<std::string>() : "";
}
double StatDouble(VtDictionary const &stats, char const *name)
{
    auto it = stats.find(name);
    if (it == stats.end()) return -1;
    if (it->second.IsHolding<double>()) return it->second.UncheckedGet<double>();
    if (it->second.IsHolding<float>()) return it->second.UncheckedGet<float>();
    return -1;
}

// The scene filters of src/hydra/scene_filters.cpp, as a host would build
// them itself (without the backdrop, which is off by default).
HdSceneIndexBaseRefPtr HostFilters(HdSceneIndexBaseRefPtr const &input)
{
    const auto toMesh = HdRetainedTypedSampledDataSource<TfToken>::New(
        HdsiImplicitSurfaceSceneIndexTokens->toMesh);
    auto meshes = HdsiImplicitSurfaceSceneIndex::New(input, HdRetainedContainerDataSource::New(
        HdPrimTypeTokens->cube, toMesh, HdPrimTypeTokens->cone, toMesh,
        HdPrimTypeTokens->cylinder, toMesh, HdPrimTypeTokens->capsule, toMesh,
        HdPrimTypeTokens->plane, toMesh));
    auto converted = PrismImplicitMeshSceneIndex::New(meshes, input);
    auto computed = HdSiExtComputationPrimvarPruningSceneIndex::New(converted);
    auto linked = HdsiLightLinkingSceneIndex::New(computed, nullptr);
    VtArray<TfToken> prefixes{TfToken("prism:")};
    return HdsiRenderSettingsFilteringSceneIndex::New(linked, HdRetainedContainerDataSource::New(
        HdsiRenderSettingsFilteringSceneIndexTokens->namespacePrefixes,
        HdRetainedTypedSampledDataSource<VtArray<TfToken>>::New(prefixes)));
}

class Host {
public:
    Host(UsdStageRefPtr const &stage, Options const &options) : _options(options) {
        _delegate = HdRendererPluginRegistry::GetInstance().CreateRenderDelegate(
            TfToken("HdPrismRendererPlugin"));
        Require(bool(_delegate), "HdPrismRendererPlugin did not load (PXR_PLUGINPATH_NAME?)");
        Require(_delegate->IsStopSupported() && _delegate->IsPauseSupported(),
                "Delegate does not support Stop/Pause");
        if (options.settingsBeforeIndex) ApplySettings();
        _index.reset(HdRenderIndex::New(_delegate.Get(), {}));
        Require(bool(_index), "HdRenderIndex::New failed");
        UsdImagingCreateSceneIndicesInfo info;
        auto scenes = UsdImagingCreateSceneIndices(info);
        _stageScene = scenes.stageSceneIndex;
        HdSceneIndexBaseRefPtr scene = scenes.finalSceneIndex;
        if (!options.renderSettings.IsEmpty()) {
            auto globals = HdsiSceneGlobalsSceneIndex::New(scene);
            globals->SetActiveRenderSettingsPrimPath(options.renderSettings);
            scene = globals;
        }
        _resync = Resync::New(options.hostFilters ? HostFilters(scene) : scene);
        _index->InsertSceneIndex(_resync, SdfPath::AbsoluteRootPath());
        _stageScene->SetStage(stage);
        _stageScene->SetTime(UsdTimeCode::Default());
        if (!options.settingsBeforeIndex) ApplySettings();
        _controller = std::make_unique<HdxTaskController>(
            _index.get(), SdfPath("/HostTasks"), /*gpuEnabled=*/false);
        TfTokenVector outputs{HdAovTokens->color};
        if (options.bindDenoised) outputs.push_back(TfToken("denoised"));
        _controller->SetRenderOutputs(outputs);
        HdAovDescriptor color = _delegate->GetDefaultAovDescriptor(HdAovTokens->color);
        color.clearValue = VtValue(GfVec4f(0.0f));
        color.format = options.colorFormat;
        _controller->SetRenderOutputSettings(HdAovTokens->color, color);
        _controller->SetRenderTags({HdRenderTagTokens->geometry, HdRenderTagTokens->render});
        Resize(options.width, options.height);
        if (!options.camera.IsEmpty()) _controller->SetCameraPath(options.camera);
        _controller->SetEnablePresentation(false);
    }
    ~Host() { Teardown(); }
    void Teardown() {
        if (!_delegate) return;
        _delegate->Stop();
        _controller.reset();
        _index.reset();
        _resync.Reset();
        _stageScene.Reset();
        _delegate = HdPluginRenderDelegateUniqueHandle();
    }
    void ApplySettings() {
        Set("prism:device:type", VtValue(_options.device));
        Set("prism:sampling:samples", VtValue(_options.spp));
        Set("prism:sampling:seed", VtValue(0));
        Set("prism:sampling:adaptiveThreshold", VtValue(0.0f));
        Set("domeLightCameraVisibility", VtValue(false));
        // Raw colour unless a mode asks for it: with the denoiser on (the
        // default) the colour AOV is the denoised colour.
        Set("prism:denoise:enabled", VtValue(_options.denoise));
        if (!_options.workingSpace.empty())
            Set("prism:color:workingSpace", VtValue(_options.workingSpace));
        if (!_options.backgroundPreparation.empty())
            Set("prism:device:backgroundPreparation", VtValue(_options.backgroundPreparation));
    }
    void Set(char const *key, VtValue const &value)
    { _delegate->SetRenderSetting(TfToken(key), value); }
    VtValue Get(char const *key) const
    { return _delegate->GetRenderSetting(TfToken(key)); }
    void Resize(int width, int height) {
        _options.width = width;
        _options.height = height;
        _controller->SetRenderBufferSize(GfVec2i(width, height));
        _controller->SetRenderViewport(GfVec4d(0, 0, width, height));
        if (_options.camera.IsEmpty()) SetCameraZ(_options.cameraZ);
    }
    // The free camera, at (0,0,z).
    void SetCameraZ(double z) {
        _options.cameraZ = z;
        GfMatrix4d view(1.0);
        view.SetTranslate(GfVec3d(0, 0, -z));
        GfFrustum frustum;
        frustum.SetPerspective(45.0, double(_options.width) / _options.height, 0.1, 100.0);
        _controller->SetFreeCameraMatrices(view, frustum.ComputeProjectionMatrix());
    }
    void Execute() {
        _stageScene->ApplyPendingUpdates();
        auto tasks = _controller->GetRenderingTasks();
        _engine.Execute(_index.get(), &tasks);
    }
    // What a host polls: HdRenderPass::IsConverged, through the render task
    // that owns the pass.
    bool PassConverged() const {
        bool any = false, converged = true;
        for (auto const &task : _controller->GetRenderingTasks())
            if (auto render = std::dynamic_pointer_cast<HdxRenderTask>(task)) {
                any = true;
                converged = converged && render->IsConverged();
            }
        return any && converged;
    }
    void RenderToConvergence(std::chrono::seconds limit = std::chrono::seconds(300)) {
        const auto deadline = Clock::now() + limit;
        do {
            Execute();
            Require(Clock::now() < deadline, "Render did not converge in time");
            if (!PassConverged()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } while (!PassConverged());
        // A host stops polling here: the image must be complete.
        Require(StatInt(Stats(), "numCompletedSamples") == _options.spp,
                "IsConverged was true before the render finished:" + DescribeStats());
    }
    std::string DescribeStats() const;
    std::vector<float> Color() const {
        HdRenderBuffer *buffer = _controller->GetRenderOutput(HdAovTokens->color);
        Require(buffer, "No colour AOV");
        Require(buffer->GetFormat() == HdFormatFloat32Vec4,
                "Colour AOV format " + std::to_string(int(buffer->GetFormat())));
        Require(int(buffer->GetWidth()) == _options.width &&
                int(buffer->GetHeight()) == _options.height, "Colour AOV has the wrong size");
        auto const *pixels = static_cast<float const *>(buffer->Map());
        std::vector<float> result;
        if (pixels) result.assign(pixels, pixels + size_t(_options.width) * _options.height * 4);
        buffer->Unmap();
        Require(!result.empty(), "Colour AOV has no pixels");
        return result;
    }
    // Any AOV of 4 float or half components, as floats.
    std::vector<float> Rgba(TfToken const &name) const {
        HdRenderBuffer *buffer = _controller->GetRenderOutput(name);
        Require(buffer, "No " + name.GetString() + " AOV");
        const HdFormat format = buffer->GetFormat();
        Require(format == HdFormatFloat32Vec4 || format == HdFormatFloat16Vec4,
                name.GetString() + " AOV format " + std::to_string(int(format)));
        const size_t count = size_t(buffer->GetWidth()) * buffer->GetHeight() * 4;
        std::vector<float> result;
        if (void const *data = buffer->Map()) {
            if (format == HdFormatFloat32Vec4) {
                auto const *pixels = static_cast<float const *>(data);
                result.assign(pixels, pixels + count);
            } else {
                auto const *pixels = static_cast<GfHalf const *>(data);
                for (size_t i = 0; i < count; ++i) result.push_back(float(pixels[i]));
            }
        }
        buffer->Unmap();
        Require(!result.empty(), name.GetString() + " AOV has no pixels");
        return result;
    }
    // The bytes of any AOV; none without an image.
    std::vector<uint8_t> Bytes(TfToken const &name) const {
        HdRenderBuffer *buffer = _controller->GetRenderOutput(name);
        Require(buffer, "No " + name.GetString() + " AOV");
        std::vector<uint8_t> result;
        if (auto const *data = static_cast<uint8_t const *>(buffer->Map()))
            result.assign(data, data + size_t(buffer->GetWidth()) * buffer->GetHeight() *
                                           HdDataSizeOfFormat(buffer->GetFormat()));
        buffer->Unmap();
        return result;
    }
    // What a host's own tasks ask an AOV for before they map it.
    VtValue Texture(TfToken const &name) const {
        HdRenderBuffer *buffer = _controller->GetRenderOutput(name);
        Require(buffer, "No " + name.GetString() + " AOV");
        return buffer->GetResource(false);
    }
    VtDictionary Stats() const { return _delegate->GetRenderStats(); }
    HdRenderDelegate *Delegate() const { return _delegate.Get(); }
    // The scene the render index hands the delegate (SetTerminalSceneIndex).
    HdSceneIndexBaseRefPtr TerminalScene() const { return _index->GetTerminalSceneIndex(); }
    void Dirty(SdfPath const &path, HdDataSourceLocatorSet const &locators)
    { _resync->Dirty(path, locators); }
    // What a host that saw a file change calls: the render index's registry.
    void ReloadResource(TfToken const &type, std::string const &path)
    { _index->GetResourceRegistry()->ReloadResource(type, path); }
    void ReloadTexture(std::string const &path) { ReloadResource(HdResourceTypeTokens->texture, path); }
    Options const &GetOptions() const { return _options; }

private:
    Options _options;
    HdPluginRenderDelegateUniqueHandle _delegate;
    std::unique_ptr<HdRenderIndex> _index;
    UsdImagingStageSceneIndexRefPtr _stageScene;
    TfRefPtr<Resync> _resync;
    std::unique_ptr<HdxTaskController> _controller;
    HdEngine _engine;
};

UsdStageRefPtr Open(std::string const &path)
{
    auto stage = UsdStage::Open(path);
    Require(bool(stage), "Cannot open " + path);
    return stage;
}

struct Difference { double maxAbs = 0; size_t differing = 0; };
Difference Compare(std::vector<float> const &a, std::vector<float> const &b)
{
    Require(a.size() == b.size(), "Images differ in size");
    Difference d;
    for (size_t i = 0; i < a.size(); ++i) {
        const double diff = std::abs(double(a[i]) - double(b[i]));
        if (diff > 0) ++d.differing;
        d.maxAbs = std::max(d.maxAbs, diff);
    }
    return d;
}

// Committed private memory (0 where not measured: no memory bound there).
size_t PrivateBytes()
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX counters{};
    GetProcessMemoryInfo(GetCurrentProcess(),
        reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&counters), sizeof(counters));
    return counters.PrivateUsage;
#else
    return 0;
#endif
}

std::string Describe(VtDictionary const &stats)
{
    std::string text;
    for (char const *name : {"completedSamples", "preparationGeneration", "displayedGeneration",
                             "captureQueueRemaining", "capturedPrims", "snapshotBuilds"})
        text += std::string(" ") + name + "=" + std::to_string(StatInt(stats, name));
    auto pending = stats.find("preparationPending");
    if (pending != stats.end() && pending->second.IsHolding<bool>())
        text += std::string(" preparationPending=") +
            (pending->second.UncheckedGet<bool>() ? "true" : "false");
    return text;
}

std::string Host::DescribeStats() const { return Describe(Stats()); }

double Median(std::vector<double> values)
{
    if (values.empty()) return 0;
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}
double Percentile(std::vector<double> values, double p)
{
    if (values.empty()) return 0;
    std::sort(values.begin(), values.end());
    return values[std::min(values.size() - 1, size_t(p * (values.size() - 1) + 0.5))];
}

// 1. Background alpha 0 and premultiplied colour.
void Alpha(std::string const &scene)
{
    Options options; options.width = options.height = 64; options.spp = 32;
    Host host(Open(scene), options);
    host.RenderToConvergence();
    auto const color = host.Color();
    size_t background = 0, covered = 0, partial = 0;
    float coveredMax = 0;
    for (size_t i = 0; i < color.size(); i += 4)
        if (color[i + 3] == 1.0f)
            coveredMax = std::max({coveredMax, color[i], color[i + 1], color[i + 2]});
    Require(coveredMax > 0, "Covered pixels are black");
    for (size_t i = 0; i < color.size(); i += 4) {
        const float a = color[i + 3];
        if (a == 0.0f) {
            ++background;
            Require(color[i] == 0 && color[i + 1] == 0 && color[i + 2] == 0,
                    "A background pixel (alpha 0) carries colour");
        } else if (a == 1.0f) {
            ++covered;
        } else {
            ++partial;
            Require(a > 0 && a < 1, "Alpha out of [0,1]");
            // Premultiplied: colour scales with coverage. Straight alpha would
            // give an edge pixel the covered colour whatever its coverage.
            for (int c = 0; c < 3; ++c)
                Require(color[i + c] <= a * coveredMax * 1.5f + 1e-4f,
                        "Edge colour is not premultiplied by its alpha");
        }
    }
    // The corners are background (the scene keeps its geometry centred).
    for (size_t corner : {size_t(0), size_t(options.width - 1),
                          size_t(options.width) * (options.height - 1),
                          size_t(options.width) * options.height - 1})
        Require(color[corner * 4 + 3] == 0.0f, "A corner pixel has alpha above 0");
    std::cout << "alpha: background " << background << ", covered " << covered
              << ", partial " << partial << " pixels\n";
    Require(background > 0 && covered > 0 && partial > 0,
            "Expected background, covered and edge pixels");
}

// SetRenderSetting before the host has built its render index.
void SettingsBeforeIndex(std::string const &scene)
{
    Options before; before.width = before.height = 32; before.spp = 5;
    before.settingsBeforeIndex = true;
    Host host(Open(scene), before);
    const VtValue spp = host.Get("prism:sampling:samples");
    Require(spp.IsHolding<int>() && spp.UncheckedGet<int>() == 5,
            "prism:sampling:samples set before the render index was lost");
    const VtValue dome = host.Get("domeLightCameraVisibility");
    Require(dome.IsHolding<bool>() && !dome.UncheckedGet<bool>(),
            "domeLightCameraVisibility set before the render index was lost");
    host.RenderToConvergence();
    Require(StatInt(host.Stats(), "numCompletedSamples") == 5,
            "The render did not use the samples set before the render index");
    auto const early = host.Color();
    Options after = before; after.settingsBeforeIndex = false;
    Host reference(Open(scene), after);
    reference.RenderToConvergence();
    const auto d = Compare(early, reference.Color());
    Require(d.differing == 0, "Settings applied before the render index give another image");
    std::cout << "settings-before-index: honoured\n";
}

// 2. IsConverged turns true while nothing calls Execute. Hydra syncs the
// scene in Execute; the delegate continues capturing and publishing the
// converted scene on its own worker when Execute calls stop (docs/hydra_internals.md,
// "Third-party hosts"), so one Execute starts the render.
void PollToConvergence(Host &host, char const *what)
{
    const auto start = Clock::now();
    while (!host.PassConverged()) {
        Require(Clock::now() - start < std::chrono::seconds(120),
                std::string(what) + ": not converged after 120 s of polling:" + Describe(host.Stats()));
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

// Executes, then waits; executes again only when the delegate reports that
// nothing but an Execute can advance its preparation. The number of Execute
// calls until the render started.
bool WaitsForExecute(VtDictionary const &stats)
{
    auto it = stats.find("preparationWaitsForExecute");
    return it != stats.end() && it->second.IsHolding<bool>() && it->second.UncheckedGet<bool>();
}

int ExecutesToStart(Host &host)
{
    const auto deadline = Clock::now() + std::chrono::seconds(300);
    for (int executes = 1;; ++executes) {
        host.Execute();
        // Longer than the worker's quiet interval (100 ms).
        auto waitingSince = Clock::time_point{};
        for (;;) {
            if (StatInt(host.Stats(), "completedSamples") > 0 || host.PassConverged()) return executes;
            Require(Clock::now() < deadline, "The render did not start:" + Describe(host.Stats()));
            if (!WaitsForExecute(host.Stats())) waitingSince = {};
            else if (waitingSince == Clock::time_point{}) waitingSince = Clock::now();
            else if (Clock::now() - waitingSince > std::chrono::milliseconds(150)) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
}
void ConvergeWithoutExecute(std::string const &scene)
{
    Options options; options.width = options.height = 64; options.spp = 64;
    std::vector<float> reference;
    {
        Host host(Open(scene), options);
        host.RenderToConvergence();
        reference = host.Color();
    }
    // Defaults (prism:device:backgroundPreparation publish): Execute captures the
    // scene, the delegate's worker converts, publishes and starts the render
    // without reading the host's scene. A host that executes once, then
    // waits, starts after ExecutesToStart calls.
    {
        Host host(Open(scene), options);
        const int executes = ExecutesToStart(host);
        const auto start = Clock::now();
        PollToConvergence(host, "default background preparation");
        const double ms = Milliseconds(Clock::now() - start);
        Require(StatInt(host.Stats(), "numCompletedSamples") == options.spp,
                "Converged before reaching the sample count");
        const auto d = Compare(host.Color(), reference);
        std::cout << "converge-without-execute: defaults, " << executes
                  << " Execute call(s) to start, then converged after " << ms
                  << " ms of polling (background steps " << StatInt(host.Stats(), "backgroundPreparationSteps")
                  << ", render starts " << StatInt(host.Stats(), "backgroundRenderStarts")
                  << "); differing values vs Execute-driven render " << d.differing << "\n";
        Require(executes == 1, "The small fixture needs more than one Execute to start");
        Require(d.differing == 0, "A defaults render differs from the Execute-driven render");
    }
    // Defaults, an edit right after the first Execute: the host re-syncs a
    // prim and executes once more (Hydra delivers edits through Execute).
    {
        Host host(Open(scene), options);
        host.Execute();
        host.Dirty(SdfPath("/World/Triangle"), HdDataSourceLocatorSet{HdDataSourceLocator::EmptyLocator()});
        const int executes = ExecutesToStart(host);
        PollToConvergence(host, "defaults, edit after the first Execute");
        const auto d = Compare(host.Color(), reference);
        std::cout << "converge-without-execute: defaults, edit after the first Execute, " << executes + 1
                  << " Execute calls in all, differing values " << d.differing << "\n";
        Require(d.differing == 0, "An edit after the first Execute changed the image");
    }
    // prism:device:backgroundPreparation full (hosts that never edit their stage
    // concurrently): a single Execute, then polling only.
    Options full = options;
    full.backgroundPreparation = "full";
    {
        Host host(Open(scene), full);
        host.Execute();
        const auto start = Clock::now();
        PollToConvergence(host, "single Execute (full)");
        const double ms = Milliseconds(Clock::now() - start);
        Require(StatInt(host.Stats(), "numCompletedSamples") == options.spp,
                "Converged after a single Execute before reaching the sample count");
        const auto d = Compare(host.Color(), reference);
        std::cout << "converge-without-execute: full, a single Execute, then converged after " << ms
                  << " ms of polling (background steps " << StatInt(host.Stats(), "backgroundPreparationSteps")
                  << "); differing values " << d.differing << "\n";
        Require(d.differing == 0, "A single-Execute render differs from the Execute-driven render");
    }
    // Full: an edit while the delegate prepares on its own (a notice, no
    // Execute); polling still converges to the same image.
    {
        Host host(Open(scene), full);
        host.Execute();
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        host.Dirty(SdfPath("/World/Triangle"), HdDataSourceLocatorSet{HdDataSourceLocator::EmptyLocator()});
        PollToConvergence(host, "edit during background preparation");
        const auto d = Compare(host.Color(), reference);
        std::cout << "converge-without-execute: full, edit during background preparation, differing values "
                  << d.differing << "\n";
        Require(d.differing == 0, "An edit during background preparation changed the image");
    }
    // With prism:device:backgroundPreparation off, a host executes until the first
    // samples (the earlier contract), and the image is the same.
    Options driven = options;
    driven.backgroundPreparation = "off";
    Host host(Open(scene), driven);
    const auto deadline = Clock::now() + std::chrono::seconds(120);
    int executes = 0;
    while (StatInt(host.Stats(), "completedSamples") <= 0) {
        host.Execute();
        ++executes;
        Require(Clock::now() < deadline, "The render did not start:" + Describe(host.Stats()));
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const int64_t startedAt = StatInt(host.Stats(), "completedSamples");
    Require(startedAt < options.spp, "The render converged before polling began; raise spp");
    Require(!host.PassConverged(), "IsConverged was true while rendering");
    const auto start = Clock::now();
    while (!host.PassConverged()) {
        Require(Clock::now() - start < std::chrono::seconds(120),
                "IsConverged never turned true without Execute:" + Describe(host.Stats()));
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const double ms = Milliseconds(Clock::now() - start);
    Require(StatInt(host.Stats(), "numCompletedSamples") == options.spp,
            "Converged without Execute before reaching the sample count");
    const auto d = Compare(host.Color(), reference);
    std::cout << "converge-without-execute: " << executes << " Execute calls until samples "
              << startedAt << "/" << options.spp << ", then converged after " << ms
              << " ms of polling only; differing values vs Execute-driven render "
              << d.differing << " (max " << d.maxAbs << ")\n";
    Require(d.differing == 0, "Buffers differ from the Execute-driven render");
}

// 3. Execute cost and no restarts when nothing changed.
void RepeatedExecute(std::string const &scene)
{
    Options options; options.width = options.height = 128; options.spp = 256;
    Host host(Open(scene), options);
    std::vector<double> unconverged, converged;
    int64_t samples = -1, cameraRevision = -1, preparation = -1;
    int restarts = 0, frames = 0;
    bool wasConverged = false;
    const auto deadline = Clock::now() + std::chrono::seconds(300);
    auto check = [&] {
        const auto stats = host.Stats();
        const int64_t now = StatInt(stats, "completedSamples");
        if (now < samples) ++restarts;
        samples = now;
        const int64_t camera = StatInt(stats, "requestedCameraRevision");
        const int64_t generation = StatInt(stats, "preparationGeneration");
        if (StatInt(stats, "displayedGeneration") >= generation && generation >= 0) {
            if (preparation >= 0 && generation != preparation) ++restarts;
            if (cameraRevision >= 0 && camera != cameraRevision) ++restarts;
            preparation = generation;
            cameraRevision = camera;
        }
    };
    while (true) {
        const bool before = host.PassConverged();
        const auto t0 = Clock::now();
        host.Execute();
        const double ms = Milliseconds(Clock::now() - t0);
        ++frames;
        check();
        // The first calls prepare the scene; time steady-state frames only.
        if (samples > 0) (before ? converged : unconverged).push_back(ms);
        if (wasConverged) Require(host.PassConverged(), "A converged render un-converged");
        wasConverged = wasConverged || host.PassConverged();
        if (converged.size() >= 500) break;
        Require(Clock::now() < deadline, "repeated-execute timed out");
        if (!before) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Require(StatInt(host.Stats(), "numCompletedSamples") == options.spp,
            "Converged below the sample count");
    std::cout << "repeated-execute: " << frames << " frames; unconverged Execute median "
              << Median(unconverged) << " ms p95 " << Percentile(unconverged, 0.95)
              << " (n=" << unconverged.size() << "); converged median " << Median(converged)
              << " ms p95 " << Percentile(converged, 0.95) << " (n=" << converged.size()
              << "); restarts " << restarts << "\n";
    Require(restarts == 0, "An unchanged Execute restarted the accumulation");
    Require(!unconverged.empty(), "No unconverged frames measured");
}

// 3b. The render pass waits for the preview of a new camera. A preview takes
// the test's delay and what the machine needs besides, which on a busy one can
// exceed the limit of the wait: the test fits the preview's size, and so its
// delay, until the time is between the bounds. Some Executes must then have
// waited, not all. False (skipped) where no series of previews came between
// the bounds, as nothing can be waited for there.
bool PreviewWait(std::string const &scene)
{
    // Read at the first preview: 10 ms per 1000 pixels.
    SetEnvironment("PRISM_TEST_PREVIEW_DELAY_MS", "0,0,10000");
    using Policy = prism::hydra::PreviewWaitPolicy;
    const double low = Policy::Milliseconds(Policy::kLowerBound + Policy::kGap).count();
    const double high = Policy::Milliseconds(Policy::kLimit - Policy::kGap).count();
    constexpr int kSmallest = 16, kLargest = 96, kFramesPerSize = 10;
    Options options; options.width = options.height = 128; options.spp = 100000;
    Host host(Open(scene), options);
    host.Set("prism:preview:adaptive", VtValue(false));
    int size = 56;
    host.Set("prism:preview:maxDimension", VtValue(size));
    const auto start = Clock::now();
    int64_t waits = 0, waitsBefore = 0;
    std::vector<double> times;
    for (int frame = 0; waits < 10; ++frame) {
        host.SetCameraZ(0.5 + 0.001 * (frame % 50));
        host.Execute();
        // The preview of this camera ends, so that its time is measured.
        const auto shown = Clock::now();
        while (!StatBool(host.Stats(), "displayedFrameCurrent")) {
            Require(Clock::now() - shown < std::chrono::seconds(120), "The preview of a new camera does not end");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            host.Execute();
        }
        waits = StatInt(host.Stats(), "previewWaits");
        times.push_back(StatDouble(host.Stats(), "previewMilliseconds"));
        if (int(times.size()) < kFramesPerSize) continue;
        if (waits == waitsBefore) {
            auto const [shortest, longest] = std::minmax_element(times.begin(), times.end());
            const std::string measured = "previews of " + std::to_string(size) + " pixels take " +
                std::to_string(*shortest) + " to " + std::to_string(*longest) + " ms";
            // The bridge measures a little more than the statistic: the start of the run.
            Require(*shortest < low || *longest > high - Policy::kGap.count(),
                    "The render pass does not wait for the preview of a new camera: " + measured);
            if (Clock::now() - start > std::chrono::seconds(60)) {
                std::cout << "preview-wait: skipped, no previews between the bounds of the wait: " << measured << "\n";
                return false;
            }
            const double pixels = double(size) * size + ((low + high) / 2 - Median(times)) * 100.0;
            size = std::clamp(int(std::sqrt(std::max(pixels, 0.0))), kSmallest, kLargest);
            host.Set("prism:preview:maxDimension", VtValue(size));
        }
        waitsBefore = waits;
        times.clear();
    }
    std::cout << "preview-wait: " << waits << " waits, previews of " << size << " pixels\n";
    // A camera that rests is not waited for.
    host.Execute();
    waits = StatInt(host.Stats(), "previewWaits");
    for (int i = 0; i < 5; ++i) host.Execute();
    Require(StatInt(host.Stats(), "previewWaits") == waits, "An Execute without a change waits for a preview");
    return true;
}

// 4a. Two live delegates with the same settings.
void TwoDelegates(std::string const &scene)
{
    Options options; options.width = options.height = 64; options.spp = 64;
    std::vector<float> reference;
    {
        Host alone(Open(scene), options);
        alone.RenderToConvergence();
        reference = alone.Color();
    }
    Host a(Open(scene), options), b(Open(scene), options);
    const auto deadline = Clock::now() + std::chrono::seconds(300);
    do {
        a.Execute(); b.Execute();
        Require(Clock::now() < deadline, "Two delegates did not converge");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    } while (!(a.PassConverged() && b.PassConverged()));
    const auto da = Compare(a.Color(), reference), db = Compare(b.Color(), reference);
    std::cout << "two-delegates: differing values vs one delegate: " << da.differing
              << " and " << db.differing << "\n";
    Require(da.differing == 0 && db.differing == 0,
            "A delegate beside another renders differently");
}

// A delegate that never renders, alive while others come and go: it reads
// process-wide statistics (GPU devices still being destroyed).
struct StatsDelegate {
    HdPluginRenderDelegateUniqueHandle delegate = HdRendererPluginRegistry::GetInstance().CreateRenderDelegate(
        TfToken("HdPrismRendererPlugin"));
    int64_t TeardownsRunning() const { return StatInt(delegate->GetRenderStats(), "gpuTeardownsRunning"); }
    int64_t Teardowns() const { return StatInt(delegate->GetRenderStats(), "gpuTeardowns"); }
    // Waits until no GPU device is being destroyed.
    void WaitForTeardowns() const {
        const auto deadline = Clock::now() + std::chrono::seconds(120);
        while (TeardownsRunning() > 0) {
            Require(Clock::now() < deadline, "A GPU device teardown never ended");
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
};

// PRISM_TEST_REQUIRE_VALIDATION_LAYER=1: the Vulkan validation layer must be
// loaded in this process (a Vulkan device exists).
void RequireValidationLayer()
{
    const char *require = std::getenv("PRISM_TEST_REQUIRE_VALIDATION_LAYER");
    if (!require || std::string(require) != "1") return;
#ifdef _WIN32
    Require(GetModuleHandleA("VkLayer_khronos_validation.dll") != nullptr,
            "The Vulkan validation layer is not loaded (VK_INSTANCE_LAYERS?)");
    std::cout << "validation layer loaded: VkLayer_khronos_validation.dll\n";
#endif
}

// 4b. Create, render, stop and destroy many times. On a GPU device every
// other delegate is created while the previous one's device is still being
// destroyed (background teardown); memory is read after the others, once
// no teardown runs.
void CreateDestroy(std::string const &scene, int cycles, std::string const &device)
{
    Options options; options.width = options.height = 32; options.spp = 4; options.device = device;
    auto stage = Open(scene);
    std::vector<float> reference;
    std::vector<size_t> memory;
    StatsDelegate stats;
    const bool gpu = device != "cpu";
    int overlapped = 0;
    const auto start = Clock::now();
    for (int cycle = 0; cycle < cycles; ++cycle) {
        {
            Host host(stage, options);
            host.RenderToConvergence();
            if (cycle == 0 && gpu) {
                const std::string name = StatString(host.Stats(), "prismDevice");
                std::cout << "create-destroy: prismDevice " << name << "\n";
                Require(name.rfind(device, 0) == 0, "The delegate did not render on " + device + ": " + name);
                RequireValidationLayer();
            }
            auto const color = host.Color();
            if (reference.empty()) reference = color;
            Require(Compare(color, reference).differing == 0,
                    "A recreated delegate renders differently");
            // Teardown while rendering (Stop first) on every other cycle.
            if (cycle % 2) { host.Set("prism:sampling:samples", VtValue(1 << 20)); host.Execute(); }
        }
        if (gpu && cycle % 2 == 0) {
            // The next delegate starts beside this one's teardown.
            overlapped += stats.TeardownsRunning() > 0;
            continue;
        }
        if (gpu) stats.WaitForTeardowns();
        memory.push_back(PrivateBytes());
        if (std::getenv("PRISM_HOST_MEMORY_TRACE"))
            std::cout << "cycle " << cycle + 1 << " private KiB " << memory.back() / 1024 << "\n";
    }
    Require(!memory.empty(), "create-destroy needs at least two cycles on a GPU device");
    // Memory is read after every cycle (CPU) or every second one (GPU).
    const int perSample = gpu ? 2 : 1;
    const int samples = int(memory.size());
    const int warm = gpu ? std::min(5, samples / 2) : std::min(5, samples - 1);
    const double perCycle = samples - 1 > warm
        ? (double(memory.back()) - double(memory[warm])) / ((samples - 1 - warm) * perSample) : 0.0;
    std::cout << "create-destroy (" << device << "): " << cycles << " cycles in "
              << Milliseconds(Clock::now() - start) / 1000.0 << " s; private bytes after cycle " << perSample << " "
              << memory.front() / 1048576.0 << " MiB, after cycle " << (warm + 1) * perSample << " "
              << memory[warm] / 1048576.0 << " MiB, last " << memory.back() / 1048576.0
              << " MiB; growth per cycle after warm-up " << perCycle / 1024.0 << " KiB";
    if (gpu)
        std::cout << "; " << overlapped << " of " << (cycles + 1) / 2
                  << " delegates created while the previous device was being destroyed, "
                  << stats.Teardowns() << " background teardowns";
    std::cout << "\n";
    // The Vulkan driver's own allocations swing by tens of MiB between
    // cycles (40 cycles: about 2 MiB per cycle with the device destroyed in
    // place or on its teardown thread alike): reported, checked on the CPU.
    Require(gpu || perCycle < 2.0 * 1048576.0, "Memory grows more than 2 MiB per create/destroy cycle");
}

// 4c. Two delegates with different working spaces.
void WorkingSpaces(std::string const &scene)
{
    Options aces; aces.width = 96; aces.height = 32; aces.spp = 16; aces.cameraZ = 9;
    aces.workingSpace = "acescg";
    Options rec709 = aces; rec709.workingSpace = "lin_rec709";
    std::vector<float> acesAlone, rec709Alone;
    { Host h(Open(scene), aces); h.RenderToConvergence(); acesAlone = h.Color(); }
    { Host h(Open(scene), rec709); h.RenderToConvergence(); rec709Alone = h.Color(); }
    Require(Compare(acesAlone, rec709Alone).differing > 0,
            "The working spaces render the same image; the test sees nothing");
    WarningCapture warnings;
    {
        Host a(Open(scene), aces), b(Open(scene), rec709);
        const auto deadline = Clock::now() + std::chrono::seconds(300);
        do {
            a.Execute(); b.Execute();
            Require(Clock::now() < deadline, "Working-space delegates did not converge");
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } while (!(a.PassConverged() && b.PassConverged()));
        const auto da = Compare(a.Color(), acesAlone), db = Compare(b.Color(), rec709Alone);
        std::cout << "working-spaces: ACEScg delegate differs from alone in " << da.differing
                  << " values, lin_rec709 delegate in " << db.differing << "; warnings "
                  << warnings.Warnings().size() << "\n";
        for (auto const &w : warnings.Warnings()) std::cout << "  warning: " << w << "\n";
        Require(da.differing == 0 && db.differing == 0,
                "Delegates with different working spaces disturb each other");
        // Then a third delegate starts while both live: the defaults again.
        Host c(Open(scene), aces);
        c.RenderToConvergence();
        Require(Compare(c.Color(), acesAlone).differing == 0,
                "A new delegate inherits another delegate's working space");
    }
}

// 5. Texture handles and same-path overwrites.
void WriteSolid(std::filesystem::path const &path, float r, float g, float b)
{
    OIIO::ImageSpec spec(16, 16, 3, OIIO::TypeDesc::UINT8);
    OIIO::ImageBuf image(spec);
    const float value[3] = {r, g, b};
    OIIO::ImageBufAlgo::fill(image, value);
    const auto temp = path.parent_path() / ("staging_" + path.filename().string());
    Require(image.write(temp.string()), "Cannot write texture");
    // Overwrite in place (same path), as a host's texture editor would.
    std::ifstream in(temp, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(in)), {});
    in.close();
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    Require(bool(out), "Cannot open the texture for overwriting (held open?)");
    out.write(bytes.data(), bytes.size());
    out.close();
    Require(bool(out), "Overwriting the texture failed");
    std::filesystem::remove(temp);
}

std::array<double, 3> Mean(std::vector<float> const &color)
{
    std::array<double, 3> sum{};
    size_t n = 0;
    for (size_t i = 0; i < color.size(); i += 4) {
        if (color[i + 3] < 1.0f) continue;
        for (int c = 0; c < 3; ++c) sum[c] += color[i + c];
        ++n;
    }
    Require(n > 0, "No covered pixels");
    for (auto &v : sum) v /= double(n);
    return sum;
}

void Textures(std::filesystem::path const &dir)
{
    std::filesystem::create_directories(dir);
    const auto texture = dir / "albedo.png";
    WriteSolid(texture, 1, 0, 0);
    const auto scene = dir / "textured.usda";
    {
        std::ofstream out(scene);
        out << R"(#usda 1.0
def Xform "World"
{
    def Mesh "Panel" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        point3f[] points = [(-1,-1,0), (1,-1,0), (1,1,0), (-1,1,0)]
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0,1,2,3]
        texCoord2f[] primvars:st = [(0,0), (1,0), (1,1), (0,1)] (interpolation = "vertex")
        rel material:binding = </World/Mat>
    }
    def Material "Mat"
    {
        token outputs:surface.connect = </World/Mat/Surface.outputs:surface>
        def Shader "Surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor.connect = </World/Mat/Texture.outputs:rgb>
            float inputs:roughness = 1
            int inputs:useSpecularWorkflow = 1
            color3f inputs:specularColor = (0,0,0)
            token outputs:surface
        }
        def Shader "Texture"
        {
            uniform token info:id = "UsdUVTexture"
            asset inputs:file = @./albedo.png@
            token inputs:sourceColorSpace = "raw"
            float2 inputs:st.connect = </World/Mat/St.outputs:result>
            float3 outputs:rgb
        }
        def Shader "St"
        {
            uniform token info:id = "UsdPrimvarReader_float2"
            string inputs:varname = "st"
            float2 outputs:result
        }
    }
    def DomeLight "Dome"
    {
        color3f inputs:color = (1,1,1)
        float inputs:intensity = 1
    }
}
)";
    }
    Options options; options.width = options.height = 32; options.spp = 8;
    options.cameraZ = 2.0;
    Host host(Open(scene.string()), options);
    host.RenderToConvergence();
    const auto red = Mean(host.Color());
    std::cout << "textures: red texture renders (" << red[0] << ", " << red[1] << ", "
              << red[2] << ")\n";
    Require(red[0] > 4 * red[1] && red[0] > 4 * red[2], "The texture did not render red");
    // The delegate is alive and has read the texture: renaming and
    // overwriting it must succeed (no handle without FILE_SHARE_DELETE/WRITE).
    const auto renamed = dir / "albedo_renamed.png";
    std::error_code error;
    std::filesystem::rename(texture, renamed, error);
    Require(!error, "Renaming the texture failed while the delegate lives: " + error.message());
    std::filesystem::rename(renamed, texture, error);
    Require(!error, "Renaming the texture back failed: " + error.message());
    std::this_thread::sleep_for(std::chrono::milliseconds(20)); // a later mtime
    WriteSolid(texture, 0, 1, 0);
    // An Execute without any re-sync keeps the converged image (nothing told
    // the delegate the file changed).
    host.Execute();
    // The host re-syncs the material: Hydra marks its network dirty.
    host.Dirty(SdfPath("/World/Mat"), HdDataSourceLocatorSet{HdMaterialSchema::GetDefaultLocator()});
    const auto deadline = Clock::now() + std::chrono::seconds(120);
    std::array<double, 3> now{};
    do {
        host.RenderToConvergence();
        now = Mean(host.Color());
        if (now[1] > 4 * now[0]) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    } while (Clock::now() < deadline);
    std::cout << "textures: after overwrite + material re-sync (" << now[0] << ", " << now[1]
              << ", " << now[2] << ")\n";
    Require(now[1] > 4 * now[0] && now[1] > 4 * now[2],
            "An overwritten texture was not picked up on a material re-sync");
    const VtValue revision = host.Get("prism:materials:resourceRevision");
    Require(revision.IsHolding<int>() && revision.UncheckedGet<int>() == 0,
            "prism:materials:resourceRevision changed");
}

// 5b. HdResourceRegistry::ReloadResource for one texture file.
// A binary PPM of a fixed size: an overwrite keeps the byte count.
void WritePpm(std::filesystem::path const &path, int width, int height,
              unsigned char r, unsigned char g, unsigned char b)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    Require(bool(out), "Cannot open the texture for writing (held open?)");
    out << "P6\n" << width << ' ' << height << "\n255\n";
    for (int i = 0; i < width * height; ++i) out.put(char(r)).put(char(g)).put(char(b));
    out.close();
    Require(bool(out), "Writing the texture failed");
}

// Overwrites the file with another colour, then restores its size and
// modification time: only an explicit reload can tell the edit apart.
void OverwriteKeepingStamp(std::filesystem::path const &path, int width, int height,
                           unsigned char r, unsigned char g, unsigned char b)
{
    const auto size = std::filesystem::file_size(path);
    const auto stamp = std::filesystem::last_write_time(path);
    WritePpm(path, width, height, r, g, b);
    std::filesystem::last_write_time(path, stamp);
    Require(std::filesystem::file_size(path) == size &&
            std::filesystem::last_write_time(path) == stamp,
            "The overwrite did not keep the file's size and modification time");
}

// The mean colour of the covered pixels in columns [x0, x1).
std::array<double, 3> MeanColumns(std::vector<float> const &color, int width, int x0, int x1)
{
    std::array<double, 3> sum{};
    size_t n = 0;
    for (size_t i = 0; i < color.size(); i += 4) {
        const int x = int((i / 4) % size_t(width));
        if (x < x0 || x >= x1 || color[i + 3] < 1.0f) continue;
        for (int c = 0; c < 3; ++c) sum[c] += color[i + c];
        ++n;
    }
    Require(n > 0, "No covered pixels");
    for (auto &v : sum) v /= double(n);
    return sum;
}

int64_t Resolutions(VtDictionary const &stats, std::string const &material)
{
    auto it = stats.find("materialResolutionCounts");
    if (it == stats.end() || !it->second.IsHolding<VtDictionary>()) return -1;
    auto const &counts = it->second.UncheckedGet<VtDictionary>();
    auto found = counts.find(material);
    if (found == counts.end() || !found->second.IsHolding<int64_t>()) return 0;
    return found->second.UncheckedGet<int64_t>();
}

bool Red(std::array<double, 3> const &c) { return c[0] > 4 * c[1] && c[0] > 4 * c[2]; }
bool Green(std::array<double, 3> const &c) { return c[1] > 4 * c[0] && c[1] > 4 * c[2]; }
std::string Text(std::array<double, 3> const &c)
{ return "(" + std::to_string(c[0]) + ", " + std::to_string(c[1]) + ", " + std::to_string(c[2]) + ")"; }

// The spelling of `file` a host passes: "forward" (the authored absolute
// path), "resolved" (ArResolver), "backslash" (Windows' native separators)
// or "lowercase"; "none" makes no call (the edit must then stay unseen).
std::string Spelling(std::filesystem::path const &file, std::string const &spelling)
{
    const std::string forward = file.generic_string();
    if (spelling == "forward") return forward;
    if (spelling == "resolved") return ArGetResolver().Resolve(forward).GetPathString();
    if (spelling == "backslash") {
        std::string native = forward;
        std::replace(native.begin(), native.end(), '/', '\\');
        return native;
    }
    if (spelling == "lowercase") {
        std::string lower = forward;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return char(std::tolower(c)); });
        return lower;
    }
    throw std::runtime_error("Unknown spelling " + spelling);
}

std::string QuadMaterial(std::string const &name, std::string const &texture)
{
    return R"(
    def Material ")" + name + R"("
    {
        token outputs:surface.connect = </World/)" + name + R"(/Surface.outputs:surface>
        def Shader "Surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor.connect = </World/)" + name + R"(/Texture.outputs:rgb>
            float inputs:roughness = 1
            int inputs:useSpecularWorkflow = 1
            color3f inputs:specularColor = (0,0,0)
            token outputs:surface
        }
        def Shader "Texture"
        {
            uniform token info:id = "UsdUVTexture"
            asset inputs:file = @)" + texture + R"(@
            token inputs:sourceColorSpace = "raw"
            float2 inputs:st.connect = </World/)" + name + R"(/St.outputs:result>
            float3 outputs:rgb
        }
        def Shader "St"
        {
            uniform token info:id = "UsdPrimvarReader_float2"
            string inputs:varname = "st"
            float2 outputs:result
        }
    }
)";
}

std::string Quad(std::string const &name, double x0, double x1, std::string const &material)
{
    std::ostringstream out;
    out << R"(
    def Mesh ")" << name << R"(" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        point3f[] points = [()" << x0 << ",-1,0), (" << x1 << ",-1,0), (" << x1 << ",1,0), (" << x0 << R"(,1,0)]
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0,1,2,3]
        texCoord2f[] primvars:st = [(0,0), (1,0), (1,1), (0,1)] (interpolation = "vertex")
        rel material:binding = </World/)" << material << R"(>
    }
)";
    return out.str();
}

// TARGET "material": quad A uses texture A, quad B a material of its own;
// after A is overwritten and reloaded, A renders green and B's material is not
// taken from the material service again. TARGET "dome": a white quad lit by a
// textured dome; the reload relights it.
void TextureReload(std::filesystem::path const &dir, std::string const &target,
                   std::string const &spelling, std::string const &device)
{
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
    std::filesystem::create_directories(dir);
    const auto a = std::filesystem::weakly_canonical(dir) / "a.ppm";
    const auto b = a.parent_path() / "b.ppm";
    const auto white = a.parent_path() / "white.ppm";
    const auto sky = a.parent_path() / "sky.ppm";
    WritePpm(a, 16, 16, 255, 0, 0);
    WritePpm(b, 16, 16, 0, 0, 255);
    WritePpm(white, 16, 16, 255, 255, 255);
    WritePpm(sky, 32, 16, 255, 0, 0);
    const bool dome = target == "dome";
    Require(dome || target == "material", "Unknown target " + target);
    const auto scene = a.parent_path() / "reload.usda";
    {
        std::ofstream out(scene);
        out << "#usda 1.0\ndef Xform \"World\"\n{\n";
        if (dome) {
            out << Quad("Panel", -1, 1, "MatW") << QuadMaterial("MatW", white.generic_string());
            out << "    def DomeLight \"Dome\"\n    {\n        asset inputs:texture:file = @"
                << sky.generic_string() << "@\n        float inputs:intensity = 1\n    }\n";
        } else {
            out << Quad("PanelA", -1.1, -0.1, "MatA") << Quad("PanelB", 0.1, 1.1, "MatB")
                << QuadMaterial("MatA", a.generic_string()) << QuadMaterial("MatB", b.generic_string());
            out << "    def DomeLight \"Dome\"\n    {\n        float inputs:intensity = 1\n    }\n";
        }
        out << "}\n";
    }
    Options options; options.device = device; options.width = 64; options.height = 32; options.spp = 8;
    options.cameraZ = 3.0;
    Host host(Open(scene.string()), options);
    host.RenderToConvergence();
    const int half = options.width / 2;
    auto measure = [&] {
        const auto color = host.Color();
        return std::pair{MeanColumns(color, options.width, 0, half),
                         MeanColumns(color, options.width, half, options.width)};
    };
    auto [left, right] = measure();
    std::cout << "texture-reload: before " << Text(left) << " " << Text(right) << "\n";
    if (dome) Require(Red(left) && Red(right), "The red dome does not light the panel red");
    else Require(Red(left) && right[2] > 4 * right[0] && right[2] > 4 * right[1],
                 "Panel A is not red or panel B not blue");
    const VtDictionary before = host.Stats();
    const std::string watched = dome ? "/World/MatW" : "/World/MatB";
    const int64_t watchedBefore = Resolutions(before, watched);
    const int64_t reloadedBefore = Resolutions(before, "/World/MatA");
    const int64_t domeBuildsBefore = StatInt(before, "environmentDistributionBuilds");
    Require(watchedBefore > 0, "materialResolutionCounts does not list " + watched);
    const auto file = dome ? sky : a;
    if (dome) OverwriteKeepingStamp(sky, 32, 16, 0, 255, 0);
    else OverwriteKeepingStamp(a, 16, 16, 0, 255, 0);
    if (spelling == "none") {
        // Nothing tells the delegate: the converged image must stay as it was.
        for (int i = 0; i < 20; ++i) {
            host.Execute();
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        host.RenderToConvergence();
        std::tie(left, right) = measure();
        std::cout << "texture-reload: no reload " << Text(left) << " " << Text(right) << "\n";
        Require(Red(left), "The edit was picked up without a reload, so the test proves nothing");
        return;
    }
    const std::string hostPath = Spelling(file, spelling);
    std::cout << "texture-reload: ReloadResource(texture, " << hostPath << ")\n";
    host.ReloadTexture(hostPath);
    // Not a texture: ignored.
    host.ReloadResource(HdResourceTypeTokens->shaderFile, hostPath);
    const auto deadline = Clock::now() + std::chrono::seconds(120);
    do {
        host.RenderToConvergence();
        std::tie(left, right) = measure();
        if (Green(left)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    } while (Clock::now() < deadline);
    std::cout << "texture-reload: after " << Text(left) << " " << Text(right) << "\n";
    const VtDictionary after = host.Stats();
    if (dome) {
        Require(Green(left) && Green(right), "The reloaded dome does not light the panel green");
        Require(StatInt(after, "environmentDistributionBuilds") > domeBuildsBefore,
                "The dome's sampling tables were not built again");
    } else {
        Require(Green(left), "Panel A does not show the reloaded texture");
        Require(right[2] > 4 * right[0] && right[2] > 4 * right[1], "Panel B changed");
        Require(Resolutions(after, "/World/MatA") > reloadedBefore,
                "The material of the reloaded texture was not prepared again");
    }
    Require(Resolutions(after, watched) == watchedBefore,
            watched + " was prepared again (" + std::to_string(watchedBefore) + " -> " +
            std::to_string(Resolutions(after, watched)) + ")");
    // An unknown file: a no-op.
    const int64_t generation = StatInt(after, "preparationGeneration");
    host.ReloadTexture((a.parent_path() / "unknown.ppm").generic_string());
    host.Execute();
    Require(StatInt(host.Stats(), "preparationGeneration") == generation,
            "Reloading an unknown file prepared the scene again");
}

// 6. Time from Stop to an idle render thread, and teardown right after.
void StopLatency(std::string const &scene, std::string const &camera, std::string const &device,
                 int width, int height, int repeats, double medianMs, double maxMs)
{
    Options options; options.device = device; options.width = width; options.height = height;
    options.spp = 1 << 20; options.camera = SdfPath(camera);
    std::vector<double> stops, teardowns, stopsWhilePreparing;
    const auto loadStart = Clock::now();
    // During preparation: Stop right after a few Executes, then teardown.
    double teardownWhilePreparing = 0;
    {
        auto preparing = std::make_unique<Host>(Open(scene), options);
        for (int i = 0; i < 3; ++i) preparing->Execute();
        const auto t0 = Clock::now();
        preparing->Delegate()->Stop();
        stopsWhilePreparing.push_back(Milliseconds(Clock::now() - t0));
        const auto t1 = Clock::now();
        preparing.reset();
        teardownWhilePreparing = Milliseconds(Clock::now() - t1);
    }
    auto host = std::make_unique<Host>(Open(scene), options);
    const auto deadline = Clock::now() + std::chrono::seconds(300);
    // Rendering: completed samples move (Restart begins a new accumulation).
    auto waitForProgress = [&] {
        const int64_t before = StatInt(host->Stats(), "completedSamples");
        while (true) {
            host->Execute();
            const int64_t now = StatInt(host->Stats(), "completedSamples");
            if (now > 0 && now != before) return;
            Require(Clock::now() < deadline,
                    "stop-latency: render did not start:" + Describe(host->Stats()));
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    };
    waitForProgress();
    std::cout << "stop-latency: first samples after "
              << Milliseconds(Clock::now() - loadStart) / 1000.0 << " s\n";
    for (int i = 0; i < repeats; ++i) {
        // Stop at varying points inside a pass.
        std::this_thread::sleep_for(std::chrono::milliseconds(7 * (i % 5)));
        const auto t0 = Clock::now();
        host->Delegate()->Stop();
        stops.push_back(Milliseconds(Clock::now() - t0));
        // Hydra: rendering stays stopped until Restart.
        host->Delegate()->Restart();
        waitForProgress();
    }
    // Teardown right after Stop, while a pass was running.
    for (int i = 0; i < 3; ++i) {
        const auto t0 = Clock::now();
        host->Delegate()->Stop();
        const double stopMs = Milliseconds(Clock::now() - t0);
        const auto t1 = Clock::now();
        host.reset();
        teardowns.push_back(Milliseconds(Clock::now() - t1));
        stops.push_back(stopMs);
        if (i < 2) {
            host = std::make_unique<Host>(Open(scene), options);
            waitForProgress();
        }
    }
    std::cout << "stop-latency (" << device << ", " << width << "x" << height
              << "): Stop while rendering median " << Median(stops) << " ms, p95 "
              << Percentile(stops, 0.95) << " ms, max "
              << *std::max_element(stops.begin(), stops.end()) << " ms (n=" << stops.size()
              << "); Stop while preparing " << stopsWhilePreparing.front()
              << " ms, teardown while preparing " << teardownWhilePreparing
              << " ms; teardown after Stop median " << Median(teardowns) << " ms, max "
              << *std::max_element(teardowns.begin(), teardowns.end()) << " ms\n";
    // The median shows whether a Stop cuts the running pass short; a busy
    // machine can delay any single one.
    if (medianMs > 0)
        Require(Median(stops) <= medianMs, "The median Stop took longer than its limit");
    if (maxMs > 0)
        Require(*std::max_element(stops.begin(), stops.end()) <= maxMs,
                "The longest Stop took longer than its limit");
}
// 7. Instancers in a host's own render index: no change tracker errors.
void Instancers(std::string const &scene, std::string const &camera)
{
    Options options; options.width = options.height = 48; options.spp = 4;
    options.camera = SdfPath(camera);
    WarningCapture diagnostics;
    {
        Host host(Open(scene), options);
        host.RenderToConvergence();
    }
    size_t instancerErrors = 0;
    for (auto const &error : diagnostics.Errors())
        if (error.find("instancer") != std::string::npos || error.find("Instancer") != std::string::npos) {
            ++instancerErrors;
            std::cout << "  error: " << error << "\n";
        }
    std::cout << "instancers: " << diagnostics.Errors().size() << " errors, " << instancerErrors
              << " about instancers\n";
    Require(instancerErrors == 0, "The render index reported instancer errors");
}

// 8. The scene filters apply in a host's own render index (as the
// renderer's scene index plugins): the same image as a host that applies
// them itself (implicit surfaces, light linking).
void Filters(std::string const &scene, std::string const &camera)
{
    Options options; options.width = 96; options.height = 64; options.spp = 8;
    options.camera = SdfPath(camera);
    std::vector<float> plain, filtered;
    { Host host(Open(scene), options); host.RenderToConvergence(); plain = host.Color(); }
    options.hostFilters = true;
    { Host host(Open(scene), options); host.RenderToConvergence(); filtered = host.Color(); }
    size_t covered = 0;
    for (size_t i = 3; i < plain.size(); i += 4) covered += plain[i] > 0.0f;
    const auto d = Compare(plain, filtered);
    std::cout << "filters: " << covered << " covered pixels; differing values vs host-filtered "
              << d.differing << " (max " << d.maxAbs << ")\n";
    Require(covered > 0, "Nothing rendered");
    Require(d.differing == 0, "The delegate's own filters give another image than the plugin's");
}

// The tags hdPrism puts on its scene filters (src/hydra/scene_filters.cpp)
// and the scene index plugins it registers them as, in their order.
constexpr char const *kFilterTags[] = {"prism:sceneFilter:implicitSurfaces", "prism:sceneFilter:computedPrimvars",
                                       "prism:sceneFilter:lightLinking", "prism:sceneFilter:renderSettings",
                                       "prism:sceneFilter:backdrop"};
constexpr char const *kFilterPlugins[] = {"PrismImplicitSurfaceSceneIndexPlugin", "PrismComputedPrimvarSceneIndexPlugin",
                                          "PrismLightLinkingSceneIndexPlugin", "PrismRenderSettingsSceneIndexPlugin",
                                          "PrismBackdropSceneIndexPlugin"};

// How many scene indices that `scene` reads carry each filter tag.
std::vector<int> FilterTagCounts(HdSceneIndexBaseRefPtr const &scene)
{
    std::vector<int> counts(std::size(kFilterTags), 0);
    std::vector<HdSceneIndexBaseRefPtr> pending{scene};
    std::set<HdSceneIndexBase *> visited;
    while (!pending.empty()) {
        HdSceneIndexBaseRefPtr index = pending.back();
        pending.pop_back();
        if (!index || !visited.insert(get_pointer(index)).second) continue;
        for (size_t i = 0; i < counts.size(); ++i) counts[i] += index->HasTag(TfToken(kFilterTags[i])) ? 1 : 0;
        if (auto *filtering = dynamic_cast<HdFilteringSceneIndexBase *>(get_pointer(index)))
            for (auto const &input : filtering->GetInputScenes()) pending.push_back(input);
        if (auto *encapsulating = dynamic_cast<HdEncapsulatingSceneIndexBase *>(get_pointer(index)))
            for (auto const &inner : encapsulating->GetEncapsulatedScenes()) pending.push_back(inner);
    }
    return counts;
}

// The delegate's statistics on where its scene filters came from.
void RequireFilterSources(VtDictionary const &stats, int64_t fromHost, int64_t own, std::string const &where)
{
    const int64_t host = StatInt(stats, "sceneFiltersFromHost"), mine = StatInt(stats, "sceneFiltersOwn");
    std::cout << where << ": " << host << " scene filters from the host, " << mine << " of the delegate's own\n";
    Require(host == fromHost && mine == own, where + ": expected " + std::to_string(fromHost) +
            " scene filters from the host and " + std::to_string(own) + " of the delegate's own");
}

// `ids` holds each of Prism's plugins once, in their order.
void RequirePluginOrder(std::vector<TfToken> const &ids, std::string const &policy)
{
    std::cout << "scene index plugins for PrismRT (" << policy << "):";
    for (TfToken const &id : ids) std::cout << " " << id;
    std::cout << "\n";
    std::ptrdiff_t previous = -1;
    for (char const *plugin : kFilterPlugins) {
        const auto it = std::find(ids.begin(), ids.end(), TfToken(plugin));
        Require(it != ids.end(), std::string(plugin) + " is not a scene index plugin of PrismRT (" + policy + ")");
        Require(std::count(ids.begin(), ids.end(), TfToken(plugin)) == 1,
                std::string(plugin) + " is listed more than once (" + policy + ")");
        Require(it - ids.begin() > previous, std::string(plugin) + " is out of order (" + policy + ")");
        previous = it - ids.begin();
    }
}

// 8b. The scene filters are the scene index plugins of the renderer named
// PrismRT. The registry lists them in order under every ordering policy, and
// for no other renderer. A host's own render index applies them once when the
// delegate comes from the renderer plugin registry, and the delegate adds
// none; a delegate created without it (no renderer name, so the render index
// applies no plugins) applies them itself, once.
void SceneFilterPlugins(std::string const &scene)
{
    using Policy = HdSceneIndexPluginRegistry::PluginOrderingPolicy;
    auto &registry = HdSceneIndexPluginRegistry::GetInstance();
    RequirePluginOrder(registry.LoadAndGetSceneIndexPluginIds("PrismRT", ""), "default policy");
    registry.SetPluginOrderingPolicy(Policy::JsonMetadataOnly);
    RequirePluginOrder(registry.LoadAndGetSceneIndexPluginIds("PrismRT", ""), "JSON metadata only");
    registry.SetPluginOrderingPolicy(Policy::CppRegistrationOnly);
    RequirePluginOrder(registry.LoadAndGetSceneIndexPluginIds("PrismRT", ""), "C++ registration only");
    registry.SetPluginOrderingPolicy(Policy::Hybrid);
    for (TfToken const &id : registry.LoadAndGetSceneIndexPluginIds("SomeOtherRenderer", ""))
        for (char const *plugin : kFilterPlugins)
            Require(id != TfToken(plugin), std::string(plugin) + " is a scene index plugin of another renderer");

    Options options; options.width = 48; options.height = 32; options.spp = 2;
    {
        Host host(Open(scene), options);
        RequireFilterSources(host.Stats(), 5, 0, "render index of a registry delegate");
        const auto counts = FilterTagCounts(host.TerminalScene());
        for (size_t i = 0; i < counts.size(); ++i)
            Require(counts[i] == 1, std::string(kFilterTags[i]) + " is in the render index's scene " +
                    std::to_string(counts[i]) + " times");
        host.RenderToConvergence();
    }
    {
        HdRendererPluginHandle plugin =
            HdRendererPluginRegistry::GetInstance().GetOrCreateRendererPlugin(TfToken("HdPrismRendererPlugin"));
        Require(bool(plugin), "HdPrismRendererPlugin did not load (PXR_PLUGINPATH_NAME?)");
        HdRenderDelegate *delegate = plugin->CreateRenderDelegate();
        Require(delegate && delegate->GetRendererDisplayName().empty(),
                "CreateRenderDelegate() gave a delegate with a renderer name");
        {
            std::unique_ptr<HdRenderIndex> index(HdRenderIndex::New(delegate, {}));
            UsdImagingCreateSceneIndicesInfo info;
            auto scenes = UsdImagingCreateSceneIndices(info);
            index->InsertSceneIndex(scenes.finalSceneIndex, SdfPath::AbsoluteRootPath());
            scenes.stageSceneIndex->SetStage(Open(scene));
            RequireFilterSources(delegate->GetRenderStats(), 0, 5, "render index of a delegate without a renderer name");
            delegate->Stop();
        }
        plugin->DeleteRenderDelegate(delegate);
    }
}

// 8c. The scene-index path (HdRendererPlugin::CreateRenderer) with and
// without the host applying the renderer's scene index plugins, as
// UsdImagingGLEngine does: the filters apply once either way, from the host or
// from the plugin's _CreateRenderer, and the images are identical.
void SceneIndexFilters(std::string const &scene, std::string const &camera)
{
    const int width = 96, height = 64, spp = 8;
    auto render = [&](bool hostPlugins, VtDictionary *stats) {
        auto stage = Open(scene);
        UsdImagingCreateSceneIndicesInfo info;
        auto scenes = UsdImagingCreateSceneIndices(info);
        HdLegacyRenderControlInterface *control = nullptr;
        HdxTaskControllerSceneIndex::Parameters parameters{
            SdfPath("/HostTasks"),
            [&control](TfToken const &name) { return control ? control->GetDefaultAovDescriptor(name) : HdAovDescriptor(); },
            /*isForStorm=*/false, /*gpuEnabled=*/false};
        auto tasks = HdxTaskControllerSceneIndex::New(parameters);
        auto merged = HdMergingSceneIndex::New();
        merged->AddInputScene(scenes.finalSceneIndex, SdfPath::AbsoluteRootPath());
        merged->AddInputScene(tasks, SdfPath::AbsoluteRootPath());
        HdSceneIndexBaseRefPtr terminal = merged;
        if (hostPlugins)
            terminal = HdSceneIndexPluginRegistry::GetInstance().AppendSceneIndicesForRenderer("PrismRT", terminal);
        HdRendererPluginHandle plugin =
            HdRendererPluginRegistry::GetInstance().GetOrCreateRendererPlugin(TfToken("HdPrismRendererPlugin"));
        Require(bool(plugin), "HdPrismRendererPlugin did not load (PXR_PLUGINPATH_NAME?)");
        HdPluginRendererUniqueHandle renderer = plugin->CreateRenderer(terminal, HdRendererCreateArgsSchema(
            HdRendererCreateArgsSchema::Builder()
                .SetGpuEnabled(HdRetainedTypedSampledDataSource<bool>::New(false)).Build()));
        Require(bool(renderer), "CreateRenderer failed");
        control = renderer->GetLegacyRenderControl();
        Require(control, "The renderer has no legacy render control");
        auto set = [&](char const *key, VtValue const &value) { control->SetRenderSetting(TfToken(key), value); };
        set("prism:device:type", VtValue(std::string("cpu")));
        set("prism:sampling:samples", VtValue(spp));
        set("prism:sampling:seed", VtValue(0));
        set("prism:sampling:adaptiveThreshold", VtValue(0.0f));
        set("prism:denoise:enabled", VtValue(false));
        scenes.stageSceneIndex->SetStage(stage);
        scenes.stageSceneIndex->SetTime(UsdTimeCode::Default());
        tasks->SetRenderBufferSize(GfVec2i(width, height));
        // The controller made its default outputs before the renderer, whose
        // AOV descriptors it needs, existed: set them again.
        tasks->SetRenderOutputs({});
        tasks->SetRenderOutputs({HdAovTokens->color});
        tasks->SetRenderViewport(GfVec4d(0, 0, width, height));
        tasks->SetCameraPath(SdfPath(camera));
        tasks->SetEnablePresentation(false);
        const SdfPathVector renderPaths = tasks->GetRenderingTaskPaths();
        Require(!renderPaths.empty(), "The task controller has no render tasks");
        const auto deadline = Clock::now() + std::chrono::seconds(300);
        do {
            scenes.stageSceneIndex->ApplyPendingUpdates();
            control->Execute(renderPaths);
            Require(Clock::now() < deadline, "The scene-index render did not converge in time");
            if (!control->AreTasksConverged(renderPaths)) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } while (!control->AreTasksConverged(renderPaths));
        HdRenderBuffer *buffer = control->GetRenderBuffer(tasks->GetRenderBufferPath(HdAovTokens->color));
        Require(buffer && buffer->GetFormat() == HdFormatFloat32Vec4 && int(buffer->GetWidth()) == width &&
                int(buffer->GetHeight()) == height, "No float colour AOV of the render's size");
        std::vector<float> pixels;
        if (auto const *data = static_cast<float const *>(buffer->Map()))
            pixels.assign(data, data + size_t(width) * height * 4);
        buffer->Unmap();
        Require(!pixels.empty(), "The colour AOV has no pixels");
        *stats = control->GetRenderStats();
        Require(StatInt(*stats, "numCompletedSamples") == spp, "The render stopped before its samples");
        control->Stop();
        return pixels;
    };
    VtDictionary ownStats, hostStats;
    const std::vector<float> own = render(false, &ownStats);
    RequireFilterSources(ownStats, 0, 5, "scene-index host without the renderer's plugins");
    const std::vector<float> host = render(true, &hostStats);
    RequireFilterSources(hostStats, 5, 0, "scene-index host with the renderer's plugins");
    size_t covered = 0;
    for (size_t i = 3; i < own.size(); i += 4) covered += own[i] > 0.0f;
    const auto d = Compare(own, host);
    std::cout << "scene-index-filters: " << covered << " covered pixels; differing values " << d.differing
              << " (max " << d.maxAbs << ")\n";
    Require(covered > 0, "Nothing rendered");
    Require(d.differing == 0, "The host's scene index plugins give another image than the plugin's own filters");
}

// 8d. The backdrop from the active RenderSettings prim, as in a viewer that
// applies the stage's own: a single Execute gives it, edits of the prim apply,
// the next stage starts without it, Hydra reports no error, and the images are
// those of a host that sets the same values.
void AuthoredBackdrop(std::string const &scene)
{
    struct Values { char const *style = "none", *shape = "cyclorama", *bounce = "color"; float azimuth = 0; };
    Options options; options.width = 64; options.height = 48; options.spp = 4;
    options.camera = SdfPath("/World/Camera");
    options.backgroundPreparation = "full";
    auto fromHost = [&](Values const &values) {
        Host host(Open(scene), options);
        host.Set("prism:geometry:backdrop", VtValue(std::string(values.style)));
        host.Set("prism:geometry:backdropShape", VtValue(std::string(values.shape)));
        host.Set("prism:geometry:backdropLightBounce", VtValue(std::string(values.bounce)));
        host.Set("prism:geometry:backdropAzimuth", VtValue(values.azimuth));
        host.RenderToConvergence();
        return host.Color();
    };
    auto author = [](UsdPrim const &prim, Values const &values) {
        auto set = [&](char const *name, SdfValueTypeName const &type, VtValue const &value) {
            prim.CreateAttribute(TfToken(name), type).Set(value);
        };
        set("prism:geometry:backdrop", SdfValueTypeNames->Token, VtValue(TfToken(values.style)));
        set("prism:geometry:backdropShape", SdfValueTypeNames->Token, VtValue(TfToken(values.shape)));
        set("prism:geometry:backdropLightBounce", SdfValueTypeNames->Token, VtValue(TfToken(values.bounce)));
        set("prism:geometry:backdropAzimuth", SdfValueTypeNames->Float, VtValue(values.azimuth));
    };
    options.renderSettings = SdfPath("/AuthoredSettings");
    const Values light{"light"};
    auto stage = Open(scene);
    stage->SetEditTarget(stage->GetSessionLayer());
    UsdPrim prim = stage->DefinePrim(options.renderSettings, TfToken("RenderSettings"));
    author(prim, light);
    WarningCapture diagnostics;
    auto require = [&](std::string const &step, std::vector<float> const &image, std::vector<float> const &reference) {
        const auto d = Compare(image, reference);
        const auto errors = diagnostics.Errors();
        std::cout << "authored-backdrop, " << step << ": differing values " << d.differing << ", errors "
                  << errors.size() << "\n";
        for (std::string const &error : errors) std::cout << "  " << error << "\n";
        Require(errors.empty(), step + ": Hydra reported an error");
        Require(d.differing == 0, step + ": not the image of a host that sets the same");
    };
    const auto plain = fromHost({}), lit = fromHost(light);
    Require(Compare(plain, lit).differing > 0, "The backdrop does not show");
    {
        Host host(stage, options);
        host.Execute();
        PollToConvergence(host, "authored backdrop, a single Execute");
        require("a single Execute", host.Color(), lit);
        const std::pair<char const *, Values> edits[] = {
            {"dark", {"dark"}}, {"turned", {"dark", "cyclorama", "color", 90}}, {"wall", {"dark", "wall", "color", 90}},
            {"neutral bounce", {"dark", "wall", "neutral", 90}}, {"off", {}}, {"on", light}};
        for (auto const &[name, values] : edits) {
            author(prim, values);
            host.RenderToConvergence();
            require(name, host.Color(), fromHost(values));
        }
    }
    // Another file after it, and the first one again.
    for (bool first : {false, true}) {
        Host host(first ? stage : Open(scene), options);
        host.RenderToConvergence();
        require(first ? "the first stage again" : "another stage", host.Color(), first ? lit : plain);
    }
}
// A light or mesh light without info:implementationSource, as most scenes author them, gives no warning of
// OpenUSD: the delegate does not read a light's shader network.
void QuietLights(std::string const &scene)
{
    const auto stage = Open(scene);
    stage->SetEditTarget(stage->GetSessionLayer());
    UsdPrim panel = stage->DefinePrim(SdfPath("/QuietLightsPanel"), TfToken("Mesh"));
    panel.AddAppliedSchema(TfToken("MeshLightAPI"));
    panel.CreateAttribute(TfToken("faceVertexCounts"), SdfValueTypeNames->IntArray).Set(VtIntArray{4});
    panel.CreateAttribute(TfToken("faceVertexIndices"), SdfValueTypeNames->IntArray).Set(VtIntArray{0, 1, 2, 3});
    panel.CreateAttribute(TfToken("points"), SdfValueTypeNames->Point3fArray).Set(
        VtVec3fArray{{-1, 2, -1}, {1, 2, -1}, {1, 2, 1}, {-1, 2, 1}});
    const WarningCapture capture;
    Options options; options.spp = 1;
    Host host(stage, options);
    host.RenderToConvergence();
    const auto color = host.Color();
    Require(std::any_of(color.begin(), color.end(), [](float v) { return v > 0.0f; }), "Nothing rendered");
    size_t found = 0;
    for (std::string const &warning : capture.Warnings()) {
        if (warning.find("implementationSource") == std::string::npos) continue;
        std::cout << "  " << warning << "\n";
        ++found;
    }
    std::cout << "quiet-lights: " << found << " warnings about info:implementationSource\n";
    Require(found == 0, "A light's shader network was read");
}

// With the CPU device, that is the reason why no picture stays on the graphics card, also for a
// host that asks the colour buffer for its texture.
void CpuPresentation(std::string const &scene)
{
    const std::string expected = "the CPU device renders";
    Options options; options.spp = 1;
    Host host(Open(scene), options);
    host.Set("prism:hydra:gpuPresentation", VtValue(true));
    host.RenderToConvergence();
    Require(host.Texture(HdAovTokens->color).IsEmpty(), "The CPU device gives a texture");
    VtDictionary stats = host.Stats();
    std::cout << "cpu-presentation: " << StatString(stats, "presentationFallbackReason") << "\n";
    Require(StatString(stats, "presentationPath") == "host", "A picture of the CPU device is said to lie on the card");
    Require(StatString(stats, "presentationFallbackReason") == expected, "The fallback's reason is not the CPU device");
    auto const answers = stats.find("presentationNoTextures");
    Require(answers != stats.end() && answers->second.IsHolding<VtDictionary>() &&
            StatInt(answers->second.UncheckedGet<VtDictionary>(), expected.c_str()) == 1,
            "The empty answer's reason is not the CPU device");
    host.Set("prism:hydra:gpuPresentation", VtValue(false));
    Require(host.Texture(HdAovTokens->color).IsEmpty(), "A texture with the setting off");
    stats = host.Stats();
    Require(StatString(stats, "presentationFallbackReason").empty(), "A reason though the setting is off");
    Require(StatInt(stats.find("presentationNoTextures")->second.UncheckedGet<VtDictionary>(), "the setting is off") == 1,
            "The empty answer's reason is not the setting");
}

// A delegate's state as a host queries it: the settings version moves with
// every change of a setting's value only, the pause and stop states follow
// the render thread (no render yet: stopped), and the version statistics are
// there before the host builds its render index.
void DelegateState()
{
    HdPluginRenderDelegateUniqueHandle delegate =
        HdRendererPluginRegistry::GetInstance().CreateRenderDelegate(TfToken("HdPrismRendererPlugin"));
    Require(bool(delegate), "HdPrismRendererPlugin did not load (PXR_PLUGINPATH_NAME?)");
    const TfToken samples("prism:sampling:samples");
    const unsigned int initial = delegate->GetRenderSettingsVersion();
    delegate->SetRenderSetting(samples, VtValue(7));
    const unsigned int changed = delegate->GetRenderSettingsVersion();
    delegate->SetRenderSetting(samples, VtValue(7));
    const unsigned int same = delegate->GetRenderSettingsVersion();
    delegate->SetRenderSetting(samples, VtValue());
    const unsigned int reset = delegate->GetRenderSettingsVersion();
    std::cout << "delegate-state: settings versions " << initial << ", " << changed << ", " << same << ", "
              << reset << '\n';
    Require(changed != initial, "A changed setting left GetRenderSettingsVersion");
    Require(same == changed, "An unchanged setting moved GetRenderSettingsVersion");
    Require(reset != same, "A reset setting left GetRenderSettingsVersion");
    {
        const TfToken depth("prism:paths:maxVolumeDepth");
        const WarningCapture capture;
        for (auto const &[value, used] : {std::pair(5000, 1024), std::pair(-3, 0)}) {
            delegate->SetRenderSetting(depth, VtValue(value));
            Require(delegate->GetRenderSetting(depth) == VtValue(used), "A volume depth out of range is not clamped");
        }
        const std::vector<std::string> warnings = capture.Warnings();
        Require(std::count_if(warnings.begin(), warnings.end(), [&](std::string const &w) {
            return w.find(depth.GetString()) != std::string::npos;
        }) == 1, "Volume depths out of range are not warned about exactly once");
    }
    Require(delegate->IsStopped(), "No render running, yet the delegate is not stopped");
    Require(!delegate->IsPaused(), "The delegate starts paused");
    delegate->Pause();
    Require(delegate->IsPaused(), "Pause: the delegate does not say paused");
    delegate->Resume();
    Require(!delegate->IsPaused(), "Resume: the delegate still says paused");
    auto requireVersion = [&](std::string const &when) {
        int major = 0, minor = 0, patch = 0;
        Require(std::sscanf(PRISM_EXPECTED_VERSION, "%d.%d.%d", &major, &minor, &patch) == 3, "Unparsable version");
        const auto stats = delegate->GetRenderStats();
        Require(StatString(stats, "prismVersion") == PRISM_EXPECTED_VERSION,
                when + ": prismVersion is '" + StatString(stats, "prismVersion") + "', not " PRISM_EXPECTED_VERSION);
        const auto number = stats.find("prismVersionNumber");
        Require(number != stats.end() && number->second.IsHolding<int>() &&
                number->second.UncheckedGet<int>() == major * 10000 + minor * 100 + patch,
                when + ": prismVersionNumber is not major * 10000 + minor * 100 + patch");
    };
    requireVersion("No render index");
    // The imageRevision statistic as a setting: read only, and not listed.
    const TfToken imageRevision("prism:hydra:imageRevision");
    auto requireRevision = [&](std::string const &when) {
        const VtValue setting = delegate->GetRenderSetting(imageRevision);
        const auto stats = delegate->GetRenderStats();
        const auto statistic = stats.find("imageRevision");
        Require(setting.IsHolding<int64_t>() && statistic != stats.end() && statistic->second == setting,
                when + ": prism:hydra:imageRevision is not the imageRevision statistic");
    };
    requireRevision("No render index");
    Require(delegate->GetRenderSetting(imageRevision) == VtValue(int64_t(0)), "The first imageRevision is not 0");
    const unsigned int version = delegate->GetRenderSettingsVersion();
    for (VtValue const &value : {VtValue(int64_t(7)), VtValue()}) {
        delegate->SetRenderSetting(imageRevision, value);
        requireRevision("After a write");
        Require(delegate->GetRenderSettingsVersion() == version, "Writing imageRevision moved GetRenderSettingsVersion");
    }
    for (auto const &descriptor : delegate->GetRenderSettingDescriptors())
        Require(descriptor.key != imageRevision, "imageRevision is among the settings hosts list");
    std::unique_ptr<HdRenderIndex> index(HdRenderIndex::New(delegate.Get(), {}));
    requireVersion("With a render index");
    requireRevision("With a render index");
}

// 9. Deleting the delegate while it prepares the scene (materials, GPU
// shaders) returns within MAX_MS. Run with an empty PRISM_CACHE_DIR, so the
// preparation compiles: the test empties it first when its name says so.
// 10. Execute calls a host needs before the render starts (it executes once,
// then waits up to 400 ms before executing again), per background mode.
void StartCount(std::string const &scene, std::string const &camera, std::string const &device,
                std::string const &mode)
{
    Options options; options.device = device; options.width = 640; options.height = 360;
    options.spp = 1 << 20; options.camera = SdfPath(camera); options.backgroundPreparation = mode;
    Host host(Open(scene), options);
    const auto start = Clock::now();
    const int executes = ExecutesToStart(host);
    std::cout << "start-count (" << device << ", " << (mode.empty() ? "default" : mode) << "): "
              << executes << " Execute call(s), first samples after " << Milliseconds(Clock::now() - start)
              << " ms; last capture slice budget " << StatDouble(host.Stats(), "captureBudgetMilliseconds")
              << " ms, capture " << StatDouble(host.Stats(), "captureMilliseconds") << " ms\n";
}

// Empties PRISM_CACHE_DIR when its name says it is the teardown test's.
void EmptyTeardownCache()
{
    if (const char *cache = std::getenv("PRISM_CACHE_DIR");
        cache && std::string(cache).find("teardown_cache") != std::string::npos) {
        std::error_code ignored;
        std::filesystem::remove_all(cache, ignored);
        std::filesystem::create_directories(cache, ignored);
    }
}

void TeardownPreparing(std::string const &scene, std::string const &camera, std::string const &device,
                       int waitMs, double maxMs)
{
    EmptyTeardownCache();
    Options options; options.device = device; options.width = 320; options.height = 180;
    options.spp = 1 << 20; options.camera = SdfPath(camera);
    std::vector<double> teardowns;
    for (int round = 0; round < 2; ++round) {
        auto host = std::make_unique<Host>(Open(scene), options);
        host->Execute();
        std::this_thread::sleep_for(std::chrono::milliseconds(waitMs * (round + 1) / 2));
        const auto stats = host->Stats();
        const int64_t samples = StatInt(stats, "completedSamples");
        std::cout << "teardown-preparing (" << device << ") round " << round << " after " << waitMs * (round + 1) / 2
                  << " ms:" << Describe(stats) << "\n";
        const auto t0 = Clock::now();
        host.reset();
        teardowns.push_back(Milliseconds(Clock::now() - t0));
        std::cout << "teardown-preparing (" << device << ") round " << round << ": teardown "
                  << teardowns.back() << " ms" << (samples > 0 ? " (the render had started)" : "") << "\n";
    }
    // Conversion jobs a teardown left running finish on their own (the
    // process survives them), and new delegates render.
    Options check; check.device = device; check.width = check.height = 48; check.spp = 4;
    check.camera = SdfPath(camera);
    Host after(Open(scene), check);
    const auto drainStart = Clock::now();
    while (StatInt(after.Stats(), "detachedBuildJobsRunning") > 0) {
        Require(Clock::now() - drainStart < std::chrono::seconds(300), "A detached conversion job never ended");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::cout << "teardown-preparing (" << device << "): " << StatInt(after.Stats(), "detachedBuildJobs")
              << " conversion job(s) left to finish on their own, all ended after "
              << Milliseconds(Clock::now() - drainStart) << " ms\n";
    after.RenderToConvergence();
    const auto afterColor = after.Color();
    size_t covered = 0;
    for (size_t i = 3; i < afterColor.size(); i += 4) covered += afterColor[i] > 0.0f;
    Require(covered > 0, "A delegate after the teardowns renders nothing");
    // A second one, while the first lives, renders the same.
    Host again(Open(scene), check);
    again.RenderToConvergence();
    Require(Compare(again.Color(), afterColor).differing == 0,
            "Delegates after the teardowns render differently");
    const double worst = *std::max_element(teardowns.begin(), teardowns.end());
    Require(worst <= maxMs, "Teardown while preparing took " + std::to_string(worst) + " ms");
}

// The process exits right after deleting a delegate that prepares (a cold
// cache): the delete waits neither for the material pre-warm nor for a
// material compile, and exit() does not tear the MDL SDK down under them (it
// ends them, src/core/exit_guard.h). A real exit(), with static destruction.
// With materials, the teardown leaves a conversion job compiling one.
[[noreturn]] void ExitPreparing(std::string const &scene)
{
    EmptyTeardownCache();
    Options options; options.device = "cpu"; options.width = 320; options.height = 180;
    options.spp = 1 << 20;
    auto host = std::make_unique<Host>(Open(scene), options);
    host->Execute();
    // 0 until the pre-warm has ended.
    const bool running = StatDouble(host->Stats(), "materialPrewarmSeconds") == 0.0;
    const auto t0 = Clock::now();
    host.reset();
    std::cout << "exit-preparing: teardown " << Milliseconds(Clock::now() - t0) << " ms, the pre-warm "
              << (running ? "still running" : "already ended") << "; exiting\n";
    std::cout.flush();
    std::exit(0);
}

// The process exits without deleting its delegate, MOMENT milliseconds into the load (a cold cache), or while it
// renders, is paused or has converged. exit() ends the delegate's work, which would use destroyed statics, and an
// idle delegate does not delay it (src/core/exit_guard.h). compiling, stopped: the Vulkan driver compiles while the
// CPU preview renders, or after a stop. That compile cannot be interrupted, so exit() waits for it.
[[noreturn]] void ExitLive(std::string const &scene, std::string const &camera, std::string const &moment,
                           std::string const &device)
{
    EmptyTeardownCache();
    static Clock::time_point exiting;
    static double least = 0.0, most = 10000.0;
    // Registered first, so it runs after the program's other exit handlers.
    std::atexit([] {
        const double ms = Milliseconds(Clock::now() - exiting);
        std::cerr << "exit-live: exit() took " << ms << " ms\n";
        if (ms < least || ms > most) std::_Exit(1);
    });
    const bool timed = moment.find_first_not_of("0123456789") == std::string::npos;
    Options options; options.device = device; options.width = 320; options.height = 180;
    options.spp = moment == "converged" ? 4 : 1 << 20; options.camera = SdfPath(camera);
    auto *host = new Host(Open(scene), options); // never deleted
    const bool compiling = moment == "compiling" || moment == "stopped";
    if (compiling) {
        host->Set("prism:device:gpuPreparationPreview", VtValue(true));
        most = 30000.0;
#ifdef __linux__
        if (std::getenv("PRISM_TEST_VULKAN_DRIVER_DELAY_MS")) least = 1000.0;
#endif
    }
    const auto t0 = Clock::now();
    auto reached = [&] {
        if (compiling) return StatString(host->Stats(), "prismPhaseDetail") == "creating the Vulkan pipeline";
        if (timed) return Milliseconds(Clock::now() - t0) >= std::atof(moment.c_str());
        return moment == "converged" ? host->PassConverged() : StatInt(host->Stats(), "completedSamples") > 0;
    };
    for (host->Execute(); !reached(); host->Execute()) {
        Require(Clock::now() - t0 < std::chrono::minutes(5), "exit-live: no progress:" + host->DescribeStats());
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (moment == "paused") {
        Require(host->Delegate()->Pause(), "exit-live: the delegate does not pause");
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (moment == "stopped") host->Delegate()->Stop();
    std::cout << "exit-live " << moment << ":" << host->DescribeStats() << "; exiting" << std::endl;
    exiting = Clock::now();
    std::exit(0);
}

// 10. Teardown after rendering started, with a GPU driver compile in flight:
// the CPU preview renders while the Vulkan device compiles its kernel, a
// compile the device cannot interrupt. The device's destruction finishes on
// a teardown thread, so the delegate's destruction returns at once. With
// PRISM_TEST_VULKAN_DRIVER_DELAY_MS every driver compile takes that long;
// without it a cold cache (PRISM_VULKAN_SHADER_SALT) gives a real one. Then
// a delegate created beside that teardown renders like a second one, a
// teardown while the GPU renders is as quick, and the process exits (main)
// while a teardown still runs.
void TeardownCompiling(std::string const &scene, std::string const &camera, double maxMs, int waitMs)
{
    EmptyTeardownCache();
    const bool simulated = std::getenv("PRISM_TEST_VULKAN_DRIVER_DELAY_MS") != nullptr;
    Options options; options.device = "vulkan"; options.width = 160; options.height = 90;
    options.spp = 1 << 20; options.camera = SdfPath(camera);
    StatsDelegate stats;
    std::vector<double> teardowns;
    const auto deadline = Clock::now() + std::chrono::seconds(300);
    auto renderUntil = [&](Host &host, std::function<bool(VtDictionary const &)> const &done) {
        for (;;) {
            host.Execute();
            if (done(host.Stats())) return;
            Require(Clock::now() < deadline, "teardown-compiling: no progress:" + Describe(host.Stats()));
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    };
    // Deletes the delegate once its render has started; true when the GPU
    // device was still preparing (compiling).
    auto teardown = [&](std::unique_ptr<Host> host, char const *label) {
        const auto s = host->Stats();
        const bool preparing = StatBool(s, "devicePreparing");
        const auto t0 = Clock::now();
        host.reset();
        teardowns.push_back(Milliseconds(Clock::now() - t0));
        std::cout << "teardown-compiling " << label << ": teardown " << teardowns.back() << " ms after "
                  << StatInt(s, "completedSamples") << " samples (" << StatString(s, "prismDevice") << ", "
                  << (preparing ? "the GPU device still preparing" : "the GPU device prepared")
                  << "); GPU device teardowns running " << stats.TeardownsRunning() << "\n";
        return preparing;
    };
    auto started = [](VtDictionary const &s) { return StatInt(s, "completedSamples") > 0; };
    // Then waitMs more: past DXC (which a teardown stops), into the driver's compile. With the
    // simulated driver delay, until the device reports the driver's compile: a teardown during DXC
    // stops it at once and leaves no device teardown running (an earlier version of this check flaked when DXC
    // was still running at the first preview sample).
    auto inDriver = [&](VtDictionary const &s) {
        return !simulated || StatString(s, "prismPhaseDetail").rfind("creating the Vulkan", 0) == 0;
    };

    // 1. The CPU preview renders, the GPU device compiles.
    {
        NewShaders();
        auto host = std::make_unique<Host>(Open(scene), options);
        // The CPU preview renders while the GPU device compiles (the test
        // environment turns it off).
        host->Set("prism:device:gpuPreparationPreview", VtValue(true));
        renderUntil(*host, started);
        renderUntil(*host, inDriver);
        std::this_thread::sleep_for(std::chrono::milliseconds(waitMs));
        const bool preparing = teardown(std::move(host), "while compiling");
        Require(preparing || !simulated, "The GPU device was not compiling at the teardown");
    }
    // 2. A delegate beside that teardown, and a second one: the same image.
    Options check = options; check.width = check.height = 48; check.spp = 4;
    {
        const int64_t running = stats.TeardownsRunning();
        // Without the CPU preview: both images come from the GPU.
        Host after(Open(scene), check);
        after.Set("prism:device:gpuPreparationPreview", VtValue(false));
        after.RenderToConvergence();
        const std::string device = StatString(after.Stats(), "prismDevice");
        Require(device.rfind("vulkan", 0) == 0, "The delegate after the teardown did not render on Vulkan: " + device);
        Host again(Open(scene), check);
        again.Set("prism:device:gpuPreparationPreview", VtValue(false));
        again.RenderToConvergence();
        Require(Compare(again.Color(), after.Color()).differing == 0,
                "A delegate created beside a device teardown renders differently");
        std::cout << "teardown-compiling: a delegate created while " << running
                  << " device teardown(s) ran renders like a second one\n";
        Require(running > 0 || !simulated, "No device teardown ran beside the new delegate");
    }
    stats.WaitForTeardowns();
    // 3. The GPU renders (no compile in flight).
    {
        auto host = std::make_unique<Host>(Open(scene), options);
        renderUntil(*host, [](VtDictionary const &s) {
            return !StatBool(s, "devicePreparing") && StatString(s, "prismDevice").rfind("vulkan", 0) == 0 &&
                   StatInt(s, "completedSamples") > 0;
        });
        teardown(std::move(host), "while the GPU renders");
    }
    // 4. Compiling again; the process then exits with the teardown running.
    {
        NewShaders();
        auto host = std::make_unique<Host>(Open(scene), options);
        // The CPU preview renders while the GPU device compiles (the test
        // environment turns it off).
        host->Set("prism:device:gpuPreparationPreview", VtValue(true));
        renderUntil(*host, started);
        renderUntil(*host, inDriver);
        std::this_thread::sleep_for(std::chrono::milliseconds(waitMs));
        teardown(std::move(host), "before exit");
    }
    const int64_t running = stats.TeardownsRunning();
    const double worst = *std::max_element(teardowns.begin(), teardowns.end());
    std::cout << "teardown-compiling: worst teardown " << worst << " ms (limit " << maxMs << " ms); exiting with "
              << running << " device teardown(s) running\n";
    Require(worst <= maxMs, "A teardown took " + std::to_string(worst) + " ms");
    Require(running > 0 || !simulated, "No device teardown ran at exit");
}

// 11. Deleting the delegate while its Vulkan device is being created returns
// within MAX_MS: the creation (driver calls that cannot be interrupted) ends
// on a teardown thread, which then destroys the device. First with every
// creation stretched to kCreateMs (PRISM_TEST_VULKAN_CREATE_DELAY_MS, set
// here), deleted at several points of it: the old wait would be the rest of
// the creation, seconds. Then real creations, deleted as soon as they start.
// A delegate created beside an abandoned creation renders on Vulkan, and
// prism::finishDeviceTeardowns (a front end's exit) waits for one.
void TeardownCreating(std::string const &scene, std::string const &camera, double maxMs)
{
    constexpr int kCreateMs = 3000;
    Options options; options.device = "vulkan"; options.width = 160; options.height = 90;
    options.spp = 1 << 20; options.camera = SdfPath(camera);
    StatsDelegate stats;
    auto creations = [&] { return StatInt(stats.delegate->GetRenderStats(), "deviceCreationsRunning"); };
    // Abandoned creations and their devices' teardowns end on their own.
    auto drain = [&] {
        const auto deadline = Clock::now() + std::chrono::seconds(120);
        while (creations() > 0 || stats.TeardownsRunning() > 0) {
            Require(Clock::now() < deadline, "An abandoned device creation never ended");
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    };
    // Executes until the delegate's device creation runs.
    auto startCreation = [&](Host &host) {
        const auto deadline = Clock::now() + std::chrono::seconds(300);
        while (creations() == 0) {
            host.Execute();
            Require(Clock::now() < deadline, "teardown-creating: the device creation never started:" +
                    Describe(host.Stats()));
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    std::vector<double> teardowns;
    auto teardown = [&](std::unique_ptr<Host> host, std::string const &label, bool requireCreating) {
        const bool creating = creations() > 0;
        const auto t0 = Clock::now();
        host.reset();
        teardowns.push_back(Milliseconds(Clock::now() - t0));
        std::cout << "teardown-creating " << label << ": teardown " << teardowns.back() << " ms ("
                  << (creating ? "the device being created" : "the device created") << "; creations running "
                  << creations() << ")\n";
        Require(creating || !requireCreating, "The device creation had ended before the teardown (" + label + ")");
    };
    SetEnvironment("PRISM_TEST_VULKAN_CREATE_DELAY_MS", std::to_string(kCreateMs));
    for (int delay : {0, 50, 500, 2000}) {
        auto host = std::make_unique<Host>(Open(scene), options);
        startCreation(*host);
        std::this_thread::sleep_for(std::chrono::milliseconds(delay));
        teardown(std::move(host), "stretched, " + std::to_string(delay) + " ms in", true);
        const auto drainStart = Clock::now();
        drain();
        std::cout << "teardown-creating: the abandoned creation and its device ended "
                  << Milliseconds(Clock::now() - drainStart) << " ms later\n";
    }
    // A delegate created beside an abandoned creation renders on Vulkan.
    Options check = options; check.width = check.height = 48; check.spp = 4;
    {
        auto host = std::make_unique<Host>(Open(scene), options);
        startCreation(*host);
        teardown(std::move(host), "stretched, before a new delegate", true);
        SetEnvironment("PRISM_TEST_VULKAN_CREATE_DELAY_MS", "");
        Host after(Open(scene), check);
        after.Set("prism:device:gpuPreparationPreview", VtValue(false));
        after.RenderToConvergence();
        const std::string device = StatString(after.Stats(), "prismDevice");
        Require(device.rfind("vulkan", 0) == 0,
                "The delegate beside an abandoned creation did not render on Vulkan: " + device);
        std::cout << "teardown-creating: a delegate created beside an abandoned creation rendered on " << device
                  << "\n";
    }
    drain();
    // Real creations (a few hundred ms), deleted as soon as they start.
    for (int round = 0; round < 3; ++round) {
        auto host = std::make_unique<Host>(Open(scene), options);
        startCreation(*host);
        teardown(std::move(host), "real, round " + std::to_string(round), false);
        drain();
    }
    // A front end's exit waits for an abandoned creation and its device.
    SetEnvironment("PRISM_TEST_VULKAN_CREATE_DELAY_MS", std::to_string(kCreateMs));
    {
        auto host = std::make_unique<Host>(Open(scene), options);
        startCreation(*host);
        teardown(std::move(host), "stretched, before exit", true);
    }
    const auto exitStart = Clock::now();
    const bool finished = prism::finishDeviceTeardowns();
    std::cout << "teardown-creating: finishDeviceTeardowns " << (finished ? "finished" : "timed out") << " after "
              << Milliseconds(Clock::now() - exitStart) << " ms; creations running " << creations()
              << ", teardowns running " << stats.TeardownsRunning() << "\n";
    Require(finished && creations() == 0 && stats.TeardownsRunning() == 0,
            "finishDeviceTeardowns did not wait for the abandoned creation");
    const double worst = *std::max_element(teardowns.begin(), teardowns.end());
    std::cout << "teardown-creating: worst teardown " << worst << " ms (limit " << maxMs << " ms)\n";
    Require(worst <= maxMs, "A teardown during device creation took " + std::to_string(worst) + " ms");
}

// 12. A process that exits while an abandoned device creation runs waits for
// it before the exit handlers run. Every creation takes kCreateMs, so the
// handler registered below, which runs after that wait, sees how long it was.
[[noreturn]] void ExitCreating(std::string const &scene, std::string const &camera)
{
    constexpr int kCreateMs = 1500;
    SetEnvironment("PRISM_TEST_VULKAN_CREATE_DELAY_MS", std::to_string(kCreateMs));
    static Clock::time_point exitStart;
    std::atexit([] {
        const double waited = Milliseconds(Clock::now() - exitStart);
        std::printf("exit-creating: the exit waited %.0f ms\n", waited);
        std::fflush(stdout);
        if (waited >= kCreateMs / 2) return;
        std::fputs("FAILED: the exit did not wait for the abandoned device creation\n", stderr);
        std::_Exit(1);
    });
    Options options; options.device = "vulkan"; options.width = 160; options.height = 90;
    options.spp = 1 << 20; options.camera = SdfPath(camera);
    {
        StatsDelegate stats;
        auto creations = [&] { return StatInt(stats.delegate->GetRenderStats(), "deviceCreationsRunning"); };
        auto host = std::make_unique<Host>(Open(scene), options);
        const auto deadline = Clock::now() + std::chrono::seconds(120);
        while (creations() == 0) {
            host->Execute();
            Require(Clock::now() < deadline, "exit-creating: the device creation never started");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        host.reset();
        Require(creations() > 0, "exit-creating: the device creation had ended before the exit");
    }
    exitStart = Clock::now();
    std::exit(0);
}
} // namespace

double MeanLuminance(std::vector<float> const &rgba)
{
    double sum = 0;
    for (size_t i = 0; i < rgba.size(); i += 4)
        sum += 0.2126 * rgba[i] + 0.7152 * rgba[i + 1] + 0.0722 * rgba[i + 2];
    return sum / double(rgba.size() / 4);
}

// The colour AOV a host maps is Hydra's final colour: with
// prism:denoise:enabled (the delegate's default) the denoised image of the
// converged render, in a float or half buffer; with it off the raw
// accumulation; with it off and a 'denoised' AOV bound, the raw colour and
// the denoised one beside it (the CLI's --denoise aov). denoisedSamples names
// the passes the published denoise read.
void DenoisedColor(std::string const &scene)
{
    Options raw; raw.width = raw.height = 48; raw.spp = 16;
    auto render = [&](Options const &options, std::vector<float> *denoisedAov = nullptr) {
        Host host(Open(scene), options);
        host.RenderToConvergence();
        auto color = host.Rgba(HdAovTokens->color);
        if (denoisedAov) *denoisedAov = host.Rgba(TfToken("denoised"));
        return std::make_pair(color, host.Stats());
    };
    auto const [rawColor, rawStats] = render(raw);
    Require(StatInt(rawStats, "denoisedSamples") == 0 && StatInt(rawStats, "denoises") == 0,
            "Denoiser off: a denoise ran");

    Options on = raw; on.denoise = true;
    auto const [denoised, onStats] = render(on);
    Require(StatInt(onStats, "denoisedSamples") == on.spp,
            "Denoiser on: denoisedSamples " + std::to_string(StatInt(onStats, "denoisedSamples")) +
            " is not the converged render's " + std::to_string(on.spp));
    const auto change = Compare(rawColor, denoised);
    Require(change.differing > 0, "Denoiser on: the mapped colour is the raw colour");
    const double rawMean = MeanLuminance(rawColor), denoisedMean = MeanLuminance(denoised);
    Require(std::abs(denoisedMean - rawMean) <= 0.05 * rawMean,
            "Denoiser on: mean luminance " + std::to_string(denoisedMean) + " far from the raw " +
            std::to_string(rawMean));
    double alphaChange = 0;
    for (size_t i = 3; i < rawColor.size(); i += 4)
        alphaChange = std::max(alphaChange, double(std::abs(rawColor[i] - denoised[i])));
    Require(alphaChange <= 1e-5, "Denoiser on: alpha differs from the raw coverage by " +
            std::to_string(alphaChange));

    Options both = raw; both.bindDenoised = true;
    std::vector<float> aov;
    auto const [bothColor, bothStats] = render(both, &aov);
    Require(Compare(rawColor, bothColor).differing == 0,
            "Denoiser off with a denoised AOV: the colour is not the raw colour");
    const auto aovChange = Compare(denoised, aov);
    Require(aovChange.maxAbs <= 1e-4,
            "Denoiser off with a denoised AOV: it differs from the denoised colour by " +
            std::to_string(aovChange.maxAbs));
    Require(StatInt(bothStats, "denoisedSamples") == both.spp,
            "Denoiser off with a denoised AOV: denoisedSamples is not the sample count");

    Options half = on; half.colorFormat = HdFormatFloat16Vec4;
    auto const [halfColor, halfStats] = render(half);
    double halfError = 0;
    for (size_t i = 0; i < denoised.size(); ++i)
        halfError = std::max(halfError, std::abs(double(halfColor[i]) - denoised[i]) /
                                            std::max(1.0, std::abs(double(denoised[i]))));
    Require(halfError <= 2e-3, "Half colour: not the denoised colour (error " +
            std::to_string(halfError) + ")");
    std::cout << "denoised-color: " << change.differing << " values changed by the denoiser, mean "
              << rawMean << " -> " << denoisedMean << "; denoised AOV max difference " << aovChange.maxAbs
              << "; half max relative error " << halfError << '\n';
}

// A host that maps the colour AOV while a pass runs sees the pass's finished
// tiles, as the viewport does: two maps between which numCompletedSamples
// stays the same differ in some of the 32x32 tiles but not all (a published
// pass would change all of them: the view is filled by the lit triangle, so
// no pixel is constant background). The converged image is bit-identical to
// that of a host that never mapped during the render.
void TileProgress(std::string const &scene)
{
    // A pass on two threads takes long enough for several tile publications
    // (at most one every 100 ms) whatever the machine.
    tbb::global_control threads(tbb::global_control::max_allowed_parallelism, 2);
    Options options;
    options.width = options.height = 1024;
    options.spp = 3;
    options.cameraZ = 0.5;   // inside the triangle: every pixel is covered
    constexpr int tile = 32;
    const int tilesX = (options.width + tile - 1) / tile, tilesY = (options.height + tile - 1) / tile;
    auto changedTiles = [&](std::vector<float> const &a, std::vector<float> const &b) {
        std::vector<bool> changed(size_t(tilesX) * tilesY, false);
        for (int y = 0; y < options.height; ++y)
            for (int x = 0; x < options.width; ++x) {
                const size_t i = (size_t(y) * options.width + x) * 4;
                if (std::memcmp(&a[i], &b[i], 4 * sizeof(float)) != 0)
                    changed[size_t(y / tile) * tilesX + x / tile] = true;
            }
        return size_t(std::count(changed.begin(), changed.end(), true));
    };
    const size_t allTiles = size_t(tilesX) * tilesY;

    std::vector<float> mapped;
    size_t partialMaps = 0, fewestTiles = allTiles;
    {
        Host host(Open(scene), options);
        std::vector<float> previous;
        int previousSamples = -1;
        const auto deadline = Clock::now() + std::chrono::seconds(300);
        do {
            host.Execute();
            Require(Clock::now() < deadline, "Render did not converge in time");
            const int before = int(StatInt(host.Stats(), "numCompletedSamples"));
            auto image = host.Color();
            const int after = int(StatInt(host.Stats(), "numCompletedSamples"));
            if (before != after || before < 1) { previousSamples = -1; continue; }
            if (before == previousSamples && image != previous) {
                const size_t changed = changedTiles(previous, image);
                if (changed > 0 && changed < allTiles) {
                    ++partialMaps;
                    fewestTiles = std::min(fewestTiles, changed);
                }
            }
            previous = std::move(image);
            previousSamples = before;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        } while (!host.PassConverged());
        Require(StatInt(host.Stats(), "numCompletedSamples") == options.spp,
                "IsConverged was true before the render finished:" + host.DescribeStats());
        Require(StatInt(host.Stats(), "refinementPublishes") > 0,
                "No tiles were published during a pass (last pass " +
                std::to_string(StatDouble(host.Stats(), "lastPassTraceMilliseconds")) + " ms):" +
                host.DescribeStats());
        Require(partialMaps > 0, "Map() never showed some, but not all, tiles of a pass in flight "
                "(refinementPublishes " + std::to_string(StatInt(host.Stats(), "refinementPublishes")) + ")");
        mapped = host.Color();
    }
    std::vector<float> unmapped;
    {
        Host host(Open(scene), options);
        host.RenderToConvergence();
        unmapped = host.Color();
    }
    Require(mapped.size() == unmapped.size() &&
            std::memcmp(mapped.data(), unmapped.data(), mapped.size() * sizeof(float)) == 0,
            "The converged colour differs from a render that was not mapped during its passes");
    std::cout << "tile-progress: " << partialMaps << " maps showed tiles of a pass in flight (fewest "
              << fewestTiles << " of " << allTiles << " tiles changed); converged image identical" << std::endl;
}

// The mapped AOVs beside the imageRevision statistic. The render goes on while
// a host looks, so the number is read before and after the maps: when it is
// the same after a look as before the previous one, both saw the same bytes.
class ImageWatch {
public:
    explicit ImageWatch(Host const &host) : _host(host) {}
    // Maps every AOV the task controller binds; true if any byte changed.
    bool Look() {
        const int64_t before = StatInt(_host.Stats(), "imageRevision");
        std::vector<std::vector<uint8_t>> aovs;
        for (TfToken const &name : {HdAovTokens->color, HdAovTokens->depth, HdAovTokens->primId,
                                    HdAovTokens->elementId, HdAovTokens->instanceId})
            aovs.push_back(_host.Bytes(name));
        const auto stats = _host.Stats();
        const int64_t after = StatInt(stats, "imageRevision");
        const bool changed = aovs != _aovs;
        Require(before >= std::max<int64_t>(revision, 0) && after >= before, "imageRevision is missing or fell");
        Require(!changed || after != revision, "An AOV changed while imageRevision stayed " + std::to_string(after));
        samples = StatInt(stats, "numCompletedSamples");
        // The first pass completed at a number may have been published before it.
        if (before != revision) _firstSamples = samples;
        else if (after == before) hiddenPasses = std::max(hiddenPasses, samples - _firstSamples - 1);
        revision = before;
        _aovs = std::move(aovs);
        return changed;
    }
    int64_t revision = -1;      // before the last look
    int64_t samples = 0;        // completed, after the last look
    int64_t hiddenPasses = 0;   // passes completed at one number
private:
    Host const &_host;
    std::vector<std::vector<uint8_t>> _aovs;
    int64_t _firstSamples = 0;
};

// The imageRevision statistic (docs/hydra_internals.md, "Skipping an Execute")
// through what changes the AOVs of a CPU render, then a host that skips
// Executes by it.
void ImageRevision(std::string const &scene)
{
    // Few threads: a pass takes long enough for tiles and for several looks.
    tbb::global_control threads(tbb::global_control::max_allowed_parallelism, 2);
    Options options;
    options.width = options.height = 1024;
    options.spp = 4;
    options.cameraZ = 0.5;   // inside the triangle: every pixel is covered
    auto stage = Open(scene);
    stage->SetEditTarget(stage->GetSessionLayer());
    Host host(stage, options);
    ImageWatch watch(host);
    const auto deadline = Clock::now() + std::chrono::seconds(300);
    auto pause = [&](std::string const &what) {
        Require(Clock::now() < deadline, "Waited too long for " + what + ":" + host.DescribeStats());
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    auto until = [&](std::string const &what, std::function<bool()> const &done) {
        watch.hiddenPasses = 0;
        do {
            pause(what);
            host.Execute();
            watch.Look();
        } while (!done());
    };
    auto converge = [&](std::string const &what) {
        until(what, [&] { return host.PassConverged(); });
        watch.Look();
    };

    // The host's Stop takes the tiles of the pass in flight off show. One that
    // comes as the pass ends finds none: another try.
    bool dropped = false;
    for (int attempt = 0; attempt < 50 && !dropped; ++attempt) {
        host.SetCameraZ(0.5 + 0.001 * attempt);
        bool tiles = false;
        do {
            pause("the tiles of a pass");
            host.Execute();
            const int64_t samples = watch.samples;
            tiles = watch.Look() && samples > 0 && watch.samples == samples;
        } while (!tiles && !host.PassConverged());
        host.Delegate()->Stop();
        const int64_t samples = watch.samples;
        dropped = watch.Look() && tiles && watch.samples == samples;
    }
    Require(dropped, "No stop found tiles on show");

    host.Resize(320, 180);
    host.Execute();
    Require(watch.Look(), "The AOVs kept their size");
    converge("the resized render");
    const int64_t finished = watch.revision;
    for (int i = 0; i < 5; ++i) {
        host.Execute();
        Require(!watch.Look() && watch.revision == finished, "An Execute without a change moved imageRevision");
    }

    // Passes behind a held preview, then the first one shown.
    host.Set("prism:sampling:samples", VtValue(100000));
    host.Set("prism:preview:holdSamples", VtValue(64));
    host.Set("prism:preview:holdMs", VtValue(2000));
    host.SetCameraZ(0.6);
    until("held passes that leave imageRevision alone", [&] {
        return StatInt(host.Stats(), "previewHeldPasses") > 0 && watch.hiddenPasses > 0; });
    const int64_t held = watch.revision;
    until("the pass after the held ones", [&] { return watch.revision != held; });
    host.Set("prism:preview:holdSamples", VtValue(0));
    host.Set("prism:preview:holdMs", VtValue(0));

    // The passes after a denoise stay under it. Without a preview, the next
    // accumulation starts by taking the denoise off show.
    host.Set("prism:denoise:enabled", VtValue(true));
    host.Set("prism:denoise:interval", VtValue(4));
    until("passes under a denoise that leave imageRevision alone", [&] {
        return StatInt(host.Stats(), "denoises") > 1 && watch.hiddenPasses > 0; });
    host.Set("prism:preview:enabled", VtValue(false));
    host.Set("prism:sampling:samples", VtValue(16));
    host.SetCameraZ(0.5);
    converge("the render without a preview");
    host.Set("prism:preview:enabled", VtValue(true));

    // A render that fails before its first pass empties the AOVs.
    SetEnvironment("PRISM_TEST_RENDER_FAILURE", "0");
    host.SetCameraZ(0.6);
    converge("the failing render");
    Require(!StatString(host.Stats(), "renderError").empty(), "The render did not fail:" + host.DescribeStats());
    SetEnvironment("PRISM_TEST_RENDER_FAILURE", "");
    host.SetCameraZ(0.5);
    converge("the render after the failed one");

    // Removing a prim takes its id from the primId AOV at once: the host
    // stopped, so no image of the edited scene can be there yet. (Another prim
    // stays, as an index without any has no ids to give.)
    UsdGeomSphere::Define(stage, SdfPath("/World/Ball")).GetRadiusAttr().Set(0.1);
    converge("the render with a second prim");
    host.Delegate()->Stop();
    stage->GetPrimAtPath(SdfPath("/World/Triangle")).SetActive(false);
    host.Execute();
    Require(watch.Look(), "The primId AOV kept the id of a removed prim");
    converge("the render without the prim");
    stage->GetPrimAtPath(SdfPath("/World/Triangle")).SetActive(true);
    converge("the render with the prim again");

    // The documented rule, without its slow call: this host shows the colour
    // after each Execute. Enough samples for looks between two changes.
    host.Set("prism:sampling:samples", VtValue(64));
    host.SetCameraZ(0.6);
    std::vector<uint8_t> shown;
    VtValue last;
    int executes = 0, skipped = 0;
    for (bool edited = true, pending = false, converged = false;; edited = false) {
        const VtValue revision = host.Get("prism:hydra:imageRevision");
        const bool convergedNow = host.PassConverged();
        if (edited || pending || revision != last || convergedNow != converged) {
            host.Execute();
            shown = host.Bytes(HdAovTokens->color);
            pending = StatBool(host.Stats(), "preparationPending");
            last = revision;
            converged = convergedNow;
            ++executes;
        } else if (converged) break;
        else ++skipped;
        pause("the host that skips Executes");
    }
    Require(host.PassConverged() && shown == host.Bytes(HdAovTokens->color),
            "A host that skips Executes does not show the final image:" + host.DescribeStats());
    Require(skipped > 0, "The host skipped no Execute");

    // One number per delegate.
    const int64_t changes = StatInt(host.Stats(), "imageRevision");
    Require(host.Get("prism:hydra:imageRevision") == VtValue(changes),
            "prism:hydra:imageRevision is not the imageRevision statistic");
    {
        Host other(Open(scene), Options{});
        other.RenderToConvergence();
    }
    Require(StatInt(host.Stats(), "imageRevision") == changes, "Another delegate's render moved imageRevision");
    std::cout << "image-revision: " << changes << " changes; the last render took " << executes << " Executes and skipped "
              << skipped << std::endl;
}

// The scene-index path (Hydra 2.0 hosts: UsdImagingGLEngine, usdview,
// usdrecord): HdRendererPlugin::CreateRenderer over the stage's scene index
// merged with an HdxTaskControllerSceneIndex. With prism:hydra:nativeTasks on
// as the tasks are created (the usdview launchers' PRISM_HYDRA_NATIVE_TASKS=1,
// "launcher"), the plugin wraps the task controller's pick, selection and AOV
// input tasks so that Prism's own run while the setting is on and the stock
// ones while it is off; a pick through the triangle's centre runs one or the
// other as the setting changes between frames. Untouched, the setting is off,
// the stock tasks are left unwrapped (no switched task runs) and turning the
// setting on later changes nothing; a pick works through them.
void SceneIndexTasks(std::string const &scene, bool launcher)
{
    auto stage = Open(scene);
    const int size = 32;
    UsdImagingCreateSceneIndicesInfo info;
    auto scenes = UsdImagingCreateSceneIndices(info);
    HdLegacyRenderControlInterface *control = nullptr;
    // gpuEnabled: the controller creates its AOV input, selection and pick
    // tasks, as for a viewport. Only the render and pick tasks run here (the
    // others upload to the GPU).
    HdxTaskControllerSceneIndex::Parameters parameters{
        SdfPath("/HostTasks"),
        [&control](TfToken const &name) { return control ? control->GetDefaultAovDescriptor(name) : HdAovDescriptor(); },
        /*isForStorm=*/false, /*gpuEnabled=*/true};
    auto tasks = HdxTaskControllerSceneIndex::New(parameters);
    auto merged = HdMergingSceneIndex::New();
    merged->AddInputScene(scenes.finalSceneIndex, SdfPath::AbsoluteRootPath());
    merged->AddInputScene(tasks, SdfPath::AbsoluteRootPath());
    HdRendererPluginHandle plugin =
        HdRendererPluginRegistry::GetInstance().GetOrCreateRendererPlugin(TfToken("HdPrismRendererPlugin"));
    Require(bool(plugin), "HdPrismRendererPlugin did not load (PXR_PLUGINPATH_NAME?)");
    HdPluginRendererUniqueHandle renderer = plugin->CreateRenderer(merged, HdRendererCreateArgsSchema(
        HdRendererCreateArgsSchema::Builder()
            .SetGpuEnabled(HdRetainedTypedSampledDataSource<bool>::New(false)).Build()));
    Require(bool(renderer), "CreateRenderer failed");
    control = renderer->GetLegacyRenderControl();
    Require(control, "The renderer has no legacy render control");
    auto set = [&](char const *key, VtValue const &value) { control->SetRenderSetting(TfToken(key), value); };
    set("prism:device:type", VtValue(std::string("cpu")));
    set("prism:sampling:samples", VtValue(4));
    set("prism:sampling:adaptiveThreshold", VtValue(0.0f));
    set("prism:denoise:enabled", VtValue(false));
    const VtValue initial = control->GetRenderSetting(TfToken("prism:hydra:nativeTasks"));
    Require(initial.IsHolding<bool>() && initial.UncheckedGet<bool>() == launcher,
            launcher ? "prism:hydra:nativeTasks is not on with PRISM_HYDRA_NATIVE_TASKS=1"
                     : "prism:hydra:nativeTasks does not default to false");
    scenes.stageSceneIndex->SetStage(stage);
    scenes.stageSceneIndex->SetTime(UsdTimeCode::Default());
    tasks->SetRenderBufferSize(GfVec2i(size, size));
    // The controller made its default outputs when the renderer, whose AOV
    // descriptors it needs, did not exist yet: set them again.
    tasks->SetRenderOutputs({});
    tasks->SetRenderOutputs({HdAovTokens->color});
    tasks->SetRenderViewport(GfVec4d(0, 0, size, size));
    tasks->SetCameraPath(SdfPath("/World/Camera"));
    tasks->SetEnablePresentation(false);
    SdfPathVector renderPaths;
    for (SdfPath const &path : tasks->GetRenderingTaskPaths()) {
        const std::string name = path.GetName();
        if (name.find("aovInput") == std::string::npos && name.find("colorize") == std::string::npos &&
            name.find("colorCorrection") == std::string::npos && name.find("present") == std::string::npos &&
            name.find("visualize") == std::string::npos && name.find("boundingBox") == std::string::npos)
            renderPaths.push_back(path);
    }
    const SdfPathVector pickPaths = tasks->GetPickingTaskPaths();
    Require(!renderPaths.empty() && !pickPaths.empty(), "The task controller has no render or pick tasks");
    auto renderToConvergence = [&] {
        const auto deadline = Clock::now() + std::chrono::seconds(120);
        do {
            scenes.stageSceneIndex->ApplyPendingUpdates();
            control->Execute(renderPaths);
            Require(Clock::now() < deadline, "The scene-index render did not converge in time");
            if (!control->AreTasksConverged(renderPaths)) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } while (!control->AreTasksConverged(renderPaths));
    };
    const GfFrustum frustum = UsdGeomCamera(stage->GetPrimAtPath(SdfPath("/World/Camera")))
        .GetCamera(UsdTimeCode::Default()).GetFrustum();
    // The pixels around the centre, as a viewport's click picks them.
    const GfFrustum pixel = frustum.ComputeNarrowedFrustum(GfVec2d(0.0, 0.0), GfVec2d(2.0 / size, 2.0 / size));
    auto pick = [&] {
        HdxPickHitVector hits;
        HdxPickTaskContextParams params;
        params.resolution = GfVec2i(size, size);
        params.pickTarget = HdxPickTokens->pickPrimsAndInstances;
        params.resolveMode = HdxPickTokens->resolveNearestToCenter;
        params.viewMatrix = pixel.ComputeViewMatrix();
        params.projectionMatrix = pixel.ComputeProjectionMatrix();
        params.collection = HdRprimCollection(HdTokens->geometry, HdReprSelector(HdReprTokens->smoothHull));
        params.outHits = &hits;
        control->SetTaskContextData(HdxPickTokens->pickParams, VtValue(params));
        control->Execute(pickPaths);
        return hits;
    };
    auto stat = [&](char const *name) { return StatInt(control->GetRenderStats(), name); };
    // The first pass leaves the setting as the process started with it.
    for (int step = 0; step < 4; ++step) {
        const bool native = step == 0 ? launcher : step != 2;
        if (step > 0) set("prism:hydra:nativeTasks", VtValue(native));
        const VtValue read = control->GetRenderSetting(TfToken("prism:hydra:nativeTasks"));
        Require(read.IsHolding<bool>() && read.UncheckedGet<bool>() == native,
                "prism:hydra:nativeTasks does not read back");
        renderToConvergence();
        const int64_t nativeBefore = stat("nativeTaskRuns"), hostBefore = stat("hostTaskRuns");
        const auto hits = pick();
        const int64_t nativeRuns = stat("nativeTaskRuns") - nativeBefore;
        const int64_t hostRuns = stat("hostTaskRuns") - hostBefore;
        const SdfPath hit = hits.empty() ? SdfPath() : hits.front().objectId;
        std::cout << "scene-index-tasks: nativeTasks " << (native ? "on" : "off") << ": Prism's tasks ran "
                  << nativeRuns << ", stock tasks ran " << hostRuns << ", pick "
                  << (hit.IsEmpty() ? std::string("none") : hit.GetString()) << '\n';
        if (!launcher) {
            Require(nativeRuns == 0 && hostRuns == 0,
                    "nativeTasks off as the tasks were created: a switched task ran");
            Require(hit == SdfPath("/World/Triangle"), "unwrapped stock tasks: the pick missed the triangle");
        } else if (native) {
            Require(nativeRuns > 0 && hostRuns == 0, "nativeTasks on: the stock pick task ran");
            Require(hit == SdfPath("/World/Triangle"), "nativeTasks on: the pick missed the triangle");
        } else {
            Require(hostRuns > 0 && nativeRuns == 0, "nativeTasks off: Prism's pick task ran");
            // The stock task resolves render-index prim ids through the
            // delegate's rprims.
            Require(hit == SdfPath("/World/Triangle"), "nativeTasks off: the stock pick missed the triangle");
        }
    }
    renderer = nullptr;
}

// Captures the render index of a renderer whose index the host does not own
// (HdRendererPlugin::CreateRenderer): a task of the host's scene, as hosts add
// their own, that records the index it is prepared with.
HdRenderIndex *g_probedIndex = nullptr;
class IndexProbeTask final : public HdTask {
public:
    IndexProbeTask(HdSceneDelegate *, SdfPath const &id) : HdTask(id) {}
    void Sync(HdSceneDelegate *, HdTaskContext *, HdDirtyBits *dirty) override
    { *dirty = HdChangeTracker::Clean; }
    void Prepare(HdTaskContext *, HdRenderIndex *index) override { g_probedIndex = index; }
    void Execute(HdTaskContext *) override {}
};

// One of the scene's objects, where a viewport click would pick it.
struct PickTarget {
    GfVec3d world;
    SdfPath fullPath;        // HdxPrimOriginInfo::GetFullPath of the hit
    SdfPath instancer;       // point instances: the instancer (outermost context)
    int instanceId = -1;     // point instances: the authored index, else -1
};

// The highlight HdxColorizeSelectionTask computes on the CPU
// (_ColorizeSelection, selection mode): its selection offsets, as
// HdxSelectionTracker::GetSelectionOffsetBuffer encodes them from the render
// index's rprims, against the primId, instanceId and elementId AOVs the host
// maps. Only the GPU blend of the stock task is left out (no Hgi here).
// `instanceType` is the subprim type the decoder takes for instances: the
// stock task (OpenUSD 26.08 to 26.11) reads 3, the tracker writes 4, so the
// stock task never highlights single instances; 4 decodes what the tracker
// encodes.
constexpr int kStockColorizeInstanceType = 3;
constexpr int kTrackerInstanceType = 4;
std::vector<char> StockHighlight(std::vector<int> const &offsets, std::vector<int> const &prim,
                                 std::vector<int> const &instance, std::vector<int> const &element,
                                 int instanceType)
{
    std::vector<char> result(prim.size(), 0);
    if (offsets.empty()) return result;
    for (size_t i = 0; i < prim.size(); ++i) {
        const int primId = prim[i];
        const int instanceId = instance.empty() ? -1 : instance[i];
        const int elementId = element.empty() ? -1 : element[i];
        if (primId == -1) continue;
        const int mode = 0;
        if (offsets[0] <= mode) continue;
        const int modeOffset = offsets[mode + 1];
        if (modeOffset == 0) continue;
        const int smin = offsets[modeOffset], smax = offsets[modeOffset + 1];
        if (primId < smin || primId >= smax) continue;
        int offset = modeOffset + 2 + primId - smin;
        int selectionData = offsets[offset];
        bool sel = bool(selectionData & 0x1);
        int nextOffset = selectionData >> 1;
        if (nextOffset != 0 && !sel) {
            int subprimType = offsets[nextOffset];
            if (subprimType == instanceType) {
                const int imin = offsets[nextOffset + 1], imax = offsets[nextOffset + 2];
                if (instanceId >= imin && instanceId < imax) {
                    offset = nextOffset + 3 + instanceId - imin;
                    selectionData = offsets[offset];
                    sel = sel || bool(selectionData & 0x1);
                    nextOffset = selectionData >> 1;
                }
            }
            subprimType = offsets[nextOffset];
            if (subprimType == 0 /* ELEMENT */) {
                const int emin = offsets[nextOffset + 1], emax = offsets[nextOffset + 2];
                if (elementId >= emin && elementId < emax) {
                    offset = nextOffset + 3 + elementId - emin;
                    selectionData = offsets[offset];
                    sel = sel || bool(selectionData & 0x1);
                }
            }
        }
        result[i] = sel;
    }
    return result;
}

std::vector<int> MapInts(HdRenderBuffer *buffer, char const *name)
{
    Require(buffer, std::string("No ") + name + " AOV");
    Require(buffer->GetFormat() == HdFormatInt32, std::string(name) + " AOV is not Int32");
    buffer->Resolve();
    const size_t count = size_t(buffer->GetWidth()) * buffer->GetHeight();
    std::vector<int> result;
    if (auto const *data = static_cast<int const *>(buffer->Map())) result.assign(data, data + count);
    buffer->Unmap();
    Require(result.size() == count, std::string(name) + " AOV has no pixels");
    return result;
}

// pick-selection SCENE HOST: Hydra's stock pick task (HdxPickFromRenderBufferTask)
// and the stock selection encoding (HdxSelectionTracker, HdxColorizeSelectionTask's
// highlight) on PrismRT's id AOVs, in a classic host (HdRenderIndex::New +
// HdxTaskController) or on the scene-index path (HdRendererPlugin::CreateRenderer +
// HdxTaskControllerSceneIndex, as UsdImagingGLEngine), with
// prism:hydra:nativeTasks off and on. Picks at the pixels of a mesh, of
// curves, of nested native instances and of point instances (of a mesh and of
// curves) resolve to their USD paths and instances; selecting a mesh, curves, a
// native instance, a nested instance proxy, a point instancer and one point
// instance highlights exactly their pixels, as the tracker encodes them and
// as PrismRT's own task draws them; the stock task as shipped highlights the
// whole prims among them (see kStockColorizeInstanceType). Last, clicks at
// whole pixel positions, which lie on pixel edges, each hit the wall behind
// them.
void PickSelection(std::string const &scene, std::string const &hostKind)
{
    const bool classic = hostKind == "classic";
    Require(classic || hostKind == "scene-index", "pick-selection SCENE classic|scene-index");
    auto stage = Open(scene);
    const int size = 128;
    const SdfPath cameraPath("/World/Camera");
    UsdImagingCreateSceneIndicesInfo info;
    auto scenes = UsdImagingCreateSceneIndices(info);

    // The host, either way: settings, the task paths it runs, its AOVs.
    std::function<void(char const *, VtValue const &)> set;
    std::function<VtValue(char const *)> get;
    std::function<VtDictionary()> stats;
    std::function<void()> renderOnce;
    std::function<bool()> converged;
    std::function<void(GfFrustum const &, GfVec2i const &)> setFreeCamera;
    std::function<HdxPickHitVector(HdxPickTaskContextParams)> pick;
    std::function<HdRenderBuffer *(TfToken const &)> buffer;
    std::function<HdRenderIndex *()> index;

    // Classic host.
    HdPluginRenderDelegateUniqueHandle delegate;
    std::unique_ptr<HdRenderIndex> ownIndex;
    std::unique_ptr<HdxTaskController> controller;
    HdEngine engine;
    // Scene-index path.
    RecordingHgi hgi;
    HdPluginRendererUniqueHandle renderer;
    HdLegacyRenderControlInterface *control = nullptr;
    HdxTaskControllerSceneIndexRefPtr tasks;
    SdfPathVector renderPaths, pickPaths, selectionPaths;
    const SdfPath probePath("/HostProbe/index");

    if (classic) {
        delegate = HdRendererPluginRegistry::GetInstance().CreateRenderDelegate(TfToken("HdPrismRendererPlugin"));
        Require(bool(delegate), "HdPrismRendererPlugin did not load (PXR_PLUGINPATH_NAME?)");
        ownIndex.reset(HdRenderIndex::New(delegate.Get(), {}));
        ownIndex->InsertSceneIndex(scenes.finalSceneIndex, SdfPath::AbsoluteRootPath());
        set = [&](char const *key, VtValue const &value) { delegate->SetRenderSetting(TfToken(key), value); };
        get = [&](char const *key) { return delegate->GetRenderSetting(TfToken(key)); };
        stats = [&] { return delegate->GetRenderStats(); };
    } else {
        // The tasks are switchable only when prism:hydra:nativeTasks is on as
        // they are created: start with it on, as the usdview launchers do.
        SetEnvironment("PRISM_HYDRA_NATIVE_TASKS", "1");
        HdxTaskControllerSceneIndex::Parameters parameters{
            SdfPath("/HostTasks"),
            [&control](TfToken const &name) { return control ? control->GetDefaultAovDescriptor(name) : HdAovDescriptor(); },
            /*isForStorm=*/false, /*gpuEnabled=*/true};
        tasks = HdxTaskControllerSceneIndex::New(parameters);
        auto probe = HdRetainedSceneIndex::New();
        probe->AddPrims({{probePath, HdPrimTypeTokens->task, HdRetainedContainerDataSource::New(
            HdLegacyTaskSchema::GetSchemaToken(), HdLegacyTaskSchema::Builder()
                .SetFactory(HdRetainedTypedSampledDataSource<HdLegacyTaskFactorySharedPtr>::New(
                    HdMakeLegacyTaskFactory<IndexProbeTask>()))
                .Build())}});
        auto merged = HdMergingSceneIndex::New();
        merged->AddInputScene(scenes.finalSceneIndex, SdfPath::AbsoluteRootPath());
        merged->AddInputScene(tasks, SdfPath::AbsoluteRootPath());
        merged->AddInputScene(probe, SdfPath::AbsoluteRootPath());
        HdRendererPluginHandle plugin =
            HdRendererPluginRegistry::GetInstance().GetOrCreateRendererPlugin(TfToken("HdPrismRendererPlugin"));
        Require(bool(plugin), "HdPrismRendererPlugin did not load (PXR_PLUGINPATH_NAME?)");
        renderer = plugin->CreateRenderer(merged, HdRendererCreateArgsSchema(
            HdRendererCreateArgsSchema::Builder()
                .SetGpuEnabled(HdRetainedTypedSampledDataSource<bool>::New(true))
                .SetDrivers(HdRetainedContainerDataSource::New(HdRendererCreateArgsSchemaTokens->hgi,
                    HdRetainedTypedSampledDataSource<Hgi *>::New(&hgi)))
                .Build()));
        Require(bool(renderer), "CreateRenderer failed");
        control = renderer->GetLegacyRenderControl();
        Require(control, "The renderer has no legacy render control");
        set = [&](char const *key, VtValue const &value) { control->SetRenderSetting(TfToken(key), value); };
        get = [&](char const *key) { return control->GetRenderSetting(TfToken(key)); };
        stats = [&] { return control->GetRenderStats(); };
    }
    set("prism:device:type", VtValue(std::string("cpu")));
    set("prism:sampling:samples", VtValue(2));
    set("prism:sampling:seed", VtValue(0));
    set("prism:sampling:adaptiveThreshold", VtValue(0.0f));
    set("prism:denoise:enabled", VtValue(false));
    set("domeLightCameraVisibility", VtValue(false));
    scenes.stageSceneIndex->SetStage(stage);
    scenes.stageSceneIndex->SetTime(UsdTimeCode::Default());

    if (classic) {
        controller = std::make_unique<HdxTaskController>(ownIndex.get(), SdfPath("/HostTasks"), /*gpuEnabled=*/true);
        controller->SetRenderOutputs({HdAovTokens->color});
        controller->SetRenderTags({HdRenderTagTokens->geometry, HdRenderTagTokens->render});
        controller->SetRenderBufferSize(GfVec2i(size, size));
        controller->SetRenderViewport(GfVec4d(0, 0, size, size));
        controller->SetCameraPath(cameraPath);
        controller->SetEnablePresentation(false);
        renderOnce = [&] {
            scenes.stageSceneIndex->ApplyPendingUpdates();
            // The render task only: the controller's AOV input, selection
            // and presentation tasks upload to the GPU.
            HdTaskSharedPtrVector run;
            for (auto const &task : controller->GetRenderingTasks())
                if (std::dynamic_pointer_cast<HdxRenderTask>(task)) run.push_back(task);
            engine.Execute(ownIndex.get(), &run);
        };
        converged = [&] {
            bool any = false, done = true;
            for (auto const &task : controller->GetRenderingTasks())
                if (auto render = std::dynamic_pointer_cast<HdxRenderTask>(task)) {
                    any = true;
                    done = done && render->IsConverged();
                }
            return any && done;
        };
        setFreeCamera = [&](GfFrustum const &view, GfVec2i const &image) {
            controller->SetRenderBufferSize(image);
            controller->SetRenderViewport(GfVec4d(0, 0, image[0], image[1]));
            controller->SetFreeCameraMatrices(view.ComputeViewMatrix(), view.ComputeProjectionMatrix());
        };
        pick = [&](HdxPickTaskContextParams params) {
            HdxPickHitVector hits;
            params.outHits = &hits;
            engine.SetTaskContextData(HdxPickTokens->pickParams, VtValue(params));
            auto run = controller->GetPickingTasks();
            engine.Execute(ownIndex.get(), &run);
            return hits;
        };
        buffer = [&](TfToken const &aov) { return controller->GetRenderOutput(aov); };
        index = [&] { return ownIndex.get(); };
    } else {
        tasks->SetRenderBufferSize(GfVec2i(size, size));
        // The controller made its default outputs when the renderer, whose AOV
        // descriptors it needs, did not exist yet: set them again.
        tasks->SetRenderOutputs({});
        tasks->SetRenderOutputs({HdAovTokens->color});
        tasks->SetRenderViewport(GfVec4d(0, 0, size, size));
        tasks->SetCameraPath(cameraPath);
        tasks->SetEnablePresentation(false);
        tasks->SetEnableSelection(true);
        tasks->SetSelectionColor(GfVec4f(1, 1, 0, 0.5f));
        for (SdfPath const &path : tasks->GetRenderingTaskPaths()) {
            const std::string name = path.GetName();
            if (name.find("colorizeSelection") != std::string::npos) selectionPaths.push_back(path);
            if (name.find("aovInput") == std::string::npos && name.find("colorize") == std::string::npos &&
                name.find("colorCorrection") == std::string::npos && name.find("present") == std::string::npos &&
                name.find("visualize") == std::string::npos && name.find("boundingBox") == std::string::npos)
                renderPaths.push_back(path);
        }
        pickPaths = tasks->GetPickingTaskPaths();
        Require(!renderPaths.empty() && !pickPaths.empty() && selectionPaths.size() == 1,
                "The task controller has no render, pick or selection task");
        renderOnce = [&] {
            scenes.stageSceneIndex->ApplyPendingUpdates();
            control->Execute(renderPaths);
        };
        converged = [&] { return control->AreTasksConverged(renderPaths); };
        setFreeCamera = [&](GfFrustum const &view, GfVec2i const &image) {
            tasks->SetRenderBufferSize(image);
            tasks->SetRenderViewport(GfVec4d(0, 0, image[0], image[1]));
            tasks->SetFreeCameraMatrices(view.ComputeViewMatrix(), view.ComputeProjectionMatrix());
        };
        pick = [&](HdxPickTaskContextParams params) {
            HdxPickHitVector hits;
            params.outHits = &hits;
            control->SetTaskContextData(HdxPickTokens->pickParams, VtValue(params));
            control->Execute(pickPaths);
            return hits;
        };
        buffer = [&](TfToken const &aov) { return control->GetRenderBuffer(tasks->GetRenderBufferPath(aov)); };
        index = [&] {
            g_probedIndex = nullptr;
            control->Execute({probePath});
            Require(g_probedIndex, "The probe task did not run");
            return g_probedIndex;
        };
    }
    auto renderToConvergence = [&] {
        const auto deadline = Clock::now() + std::chrono::seconds(120);
        do {
            renderOnce();
            Require(Clock::now() < deadline, "The render did not converge in time");
            if (!converged()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } while (!converged());
    };

    const GfFrustum frustum = UsdGeomCamera(stage->GetPrimAtPath(cameraPath))
        .GetCamera(UsdTimeCode::Default()).GetFrustum();
    const GfMatrix4d worldToNdc = frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix();
    auto pickFrustum = [&](GfFrustum const &pixel, TfToken const &resolveMode) {
        HdxPickTaskContextParams params;
        params.resolution = GfVec2i(3, 3);
        params.pickTarget = HdxPickTokens->pickPrimsAndInstances;
        params.resolveMode = resolveMode;
        params.viewMatrix = pixel.ComputeViewMatrix();
        params.projectionMatrix = pixel.ComputeProjectionMatrix();
        params.collection = HdRprimCollection(HdTokens->geometry, HdReprSelector(HdReprTokens->smoothHull));
        return pick(params);
    };
    // A click at the pixel that shows `world`: the camera frustum narrowed to
    // that pixel, as a viewport's pick does.
    auto pickAt = [&](GfVec3d const &world) {
        const GfVec3d ndc = worldToNdc.Transform(world);
        return pickFrustum(frustum.ComputeNarrowedFrustum(GfVec2d(ndc[0], ndc[1]), GfVec2d(1.0 / size, 1.0 / size)),
                           HdxPickTokens->resolveNearestToCamera);
    };
    const SdfPath card("/World/Cards/Prototypes/Card"), strand("/World/Tufts/Prototypes/Strand");
    const std::vector<PickTarget> targets{
        {GfVec3d(-3.0, 2.5, 0), SdfPath("/World/Plate"), SdfPath(), -1},
        {GfVec3d(-3.0, 0.3, 0), SdfPath("/World/Strands"), SdfPath(), -1},
        {GfVec3d(-3.0, -0.3, 0), SdfPath("/World/Strands"), SdfPath(), -1},
        {GfVec3d(-2.1, -2.2, 0), SdfPath("/World/Group/Outer_0/Inner_0/Quad"), SdfPath(), -1},
        {GfVec3d(-0.9, -2.2, 0), SdfPath("/World/Group/Outer_0/Inner_1/Quad"), SdfPath(), -1},
        {GfVec3d(0.9, -2.2, 0), SdfPath("/World/Group/Outer_1/Inner_0/Quad"), SdfPath(), -1},
        {GfVec3d(2.1, -2.2, 0), SdfPath("/World/Group/Outer_1/Inner_1/Quad"), SdfPath(), -1},
        {GfVec3d(-0.6, 2.5, 0), card, SdfPath("/World/Cards"), 0},
        {GfVec3d(1.8, 2.5, 0), card, SdfPath("/World/Cards"), 2},
        {GfVec3d(3.0, 2.5, 0), card, SdfPath("/World/Cards"), 3},
        {GfVec3d(-0.6, 0.1, 0), strand, SdfPath("/World/Tufts"), 0},
        {GfVec3d(1.8, 0.1, 0), strand, SdfPath("/World/Tufts"), 2},
    };
    auto stat = [&](char const *name) { return StatInt(stats(), name); };

    HgiTextureDesc pictureDescription;
    pictureDescription.usage = HgiTextureUsageBitsColorTarget;
    pictureDescription.format = HgiFormatFloat32Vec4;
    pictureDescription.dimensions = GfVec3i(size, size, 1);
    HgiTextureHandle picture = hgi.CreateTexture(pictureDescription);
    std::map<bool, std::vector<std::tuple<SdfPath, int, SdfPath>>> picked;
    std::map<bool, std::set<std::tuple<SdfPath, int, SdfPath>>> enclosed;
    for (bool native : {false, true}) {
        set("prism:hydra:nativeTasks", VtValue(native));
        const VtValue read = get("prism:hydra:nativeTasks");
        Require(read.IsHolding<bool>() && read.UncheckedGet<bool>() == native,
                "prism:hydra:nativeTasks does not read back");
        renderToConvergence();
        const std::string label = hostKind + ", nativeTasks " + (native ? "on" : "off");

        // Picks.
        SdfPath cardRprim, strandRprim;
        std::set<std::tuple<SdfPath, int, SdfPath>> left;
        for (PickTarget const &target : targets) {
            const int64_t nativeBefore = stat("nativeTaskRuns"), hostBefore = stat("hostTaskRuns");
            const HdxPickHitVector hits = pickAt(target.world);
            const int64_t nativeRuns = stat("nativeTaskRuns") - nativeBefore;
            const int64_t hostRuns = stat("hostTaskRuns") - hostBefore;
            if (classic) Require(nativeRuns == 0 && hostRuns == 0, label + ": the classic host ran a switched task");
            else if (native) Require(nativeRuns > 0 && hostRuns == 0, label + ": the stock pick task ran");
            else Require(hostRuns > 0 && nativeRuns == 0, label + ": PrismRT's pick task ran");
            Require(hits.size() == 1, label + ": " + std::to_string(hits.size()) + " hits at " +
                    target.fullPath.GetString());
            HdxPickHit const &hit = hits.front();
            const HdxPrimOriginInfo origin = HdxPrimOriginInfo::FromPickHit(scenes.finalSceneIndex, hit);
            const SdfPath full = origin.GetFullPath();
            const HdInstancerContext context = origin.ComputeInstancerContext();
            const SdfPath instancer = context.empty() ? SdfPath() : context.front().first;
            const int instanceId = context.empty() ? -1 : context.front().second;
            std::cout << "pick-selection: " << label << ": " << target.fullPath << " -> " << full
                      << " (rprim " << hit.objectId << ", instancer " << hit.instancerId
                      << ", instanceIndex " << hit.instanceIndex << ", context "
                      << (instancer.IsEmpty() ? std::string("none") : instancer.GetString() + "[" +
                          std::to_string(instanceId) + "]") << ")\n";
            Require(full == target.fullPath, label + ": picked " + full.GetString() + " for " +
                    target.fullPath.GetString());
            // Native instances: the full path names the instance chain.
            if (target.instanceId >= 0 || !target.fullPath.HasPrefix(SdfPath("/World/Group")))
                Require(instancer == target.instancer, label + ": instancer context " + instancer.GetString() +
                        " for " + target.fullPath.GetString());
            if (target.instanceId >= 0)
                Require(instanceId == target.instanceId, label + ": instance " + std::to_string(instanceId) +
                        " for " + target.fullPath.GetString() + " instance " + std::to_string(target.instanceId));
            if (target.fullPath == card && target.instanceId == 2) cardRprim = hit.objectId;
            if (target.fullPath == strand && target.instanceId == 2) strandRprim = hit.objectId;
            picked[native].emplace_back(hit.objectId, hit.instanceIndex, hit.instancerId);
            if (target.world[0] < 2.5) left.insert(picked[native].back());
        }
        // A rectangle of pixels (20, 10) to (90, 100): all but the last card.
        const HdxPickHitVector inside = pickFrustum(
            frustum.ComputeNarrowedFrustum(GfVec2d(55 / 64.0 - 1, 1 - 55 / 64.0), GfVec2d(70.0 / size, 90.0 / size)),
            HdxPickTokens->resolveAll);
        for (HdxPickHit const &hit : inside)
            enclosed[native].emplace(hit.objectId, hit.instanceIndex, hit.instancerId);
        std::cout << "pick-selection: " << label << ": rectangle: " << inside.size() << " hits on "
                  << enclosed[native].size() << " prims and instances\n";
        Require(enclosed[native] == left, label + ": the rectangle picks the wrong prims");

        // Selection: the stock tracker's encoding against the mapped id AOVs.
        HdRenderIndex *renderIndex = index();
        const auto prim = MapInts(buffer(HdAovTokens->primId), "primId");
        const auto instance = MapInts(buffer(HdAovTokens->instanceId), "instanceId");
        const auto element = MapInts(buffer(HdAovTokens->elementId), "elementId");
        // What each pixel shows, resolved as a host resolves a pick hit.
        HdxPickHitVector pixelHits;
        std::vector<size_t> pixelOf;
        for (size_t i = 0; i < prim.size(); ++i) {
            if (prim[i] < 0) continue;
            HdxPickHit hit{};
            hit.objectId = renderIndex->GetRprimPathFromPrimId(prim[i]);
            Require(!hit.objectId.IsEmpty(), label + ": primId " + std::to_string(prim[i]) +
                    " is not a render-index prim id");
            renderIndex->GetSceneDelegateAndInstancerIds(hit.objectId, &hit.delegateId, &hit.instancerId);
            hit.instanceIndex = instance[i];
            pixelHits.push_back(hit);
            pixelOf.push_back(i);
        }
        const auto origins = HdxPrimOriginInfo::FromPickHits(scenes.finalSceneIndex, pixelHits);
        std::vector<SdfPath> shown(prim.size());
        std::vector<HdInstancerContext> shownContext(prim.size());
        for (size_t k = 0; k < origins.size(); ++k) {
            shown[pixelOf[k]] = origins[k].GetFullPath();
            shownContext[pixelOf[k]] = origins[k].ComputeInstancerContext();
        }
        // Curves have no faces: no element.
        for (size_t i = 0; i < prim.size(); ++i)
            if (shown[i] == SdfPath("/World/Strands") || shown[i] == strand)
                Require(element[i] == -1, label + ": elementId " + std::to_string(element[i]) + " on curves");
        struct Case {
            std::string name;
            std::function<void()> select;
            std::function<bool(size_t)> expected;
            // The same in usdview: the authored path and the authored
            // instance, -1 for the whole prim.
            SdfPath path;
            int authoredInstance = -1;
            // Selects whole rprims, which the stock task highlights as
            // shipped; selections of instances need its instance decoding
            // (kStockColorizeInstanceType).
            bool wholePrims = false;
        };
        auto tracker = std::make_shared<HdxSelectionTracker>();
        auto selectUsd = [&](SdfPath const &path) {
            scenes.selectionSceneIndex->ClearSelection();
            tracker->SetSelection(std::make_shared<HdSelection>());
            scenes.selectionSceneIndex->AddSelection(path);
        };
        auto under = [&](SdfPath const &root) {
            return [&shown, root](size_t i) { return !shown[i].IsEmpty() && shown[i].HasPrefix(root); };
        };
        // One point instance, as a host selects it through the tracker
        // (HdSelection::AddInstance with Hydra's instance index): index 1 is
        // the authored instance 2, as instance 1 is hidden.
        auto secondInstance = [&](std::string const &name, SdfPath const &prototype, SdfPath const &rprim,
                                  SdfPath const &instancer) {
            return Case{name, [&scenes, &tracker, rprim] {
                scenes.selectionSceneIndex->ClearSelection();
                auto selection = std::make_shared<HdSelection>();
                selection->AddInstance(HdSelection::HighlightModeSelect, rprim, VtIntArray{1});
                tracker->SetSelection(selection);
            }, [&shown, &shownContext, prototype](size_t i) {
                return shown[i] == prototype && shownContext[i].size() == 1 && shownContext[i].front().second == 2;
            }, instancer, 2};
        };
        auto whole = [&](std::string const &name, char const *path, bool wholePrims) {
            const SdfPath selected(path);
            return Case{name, [&selectUsd, selected] { selectUsd(selected); }, under(selected), selected, -1,
                        wholePrims};
        };
        std::vector<Case> cases{
            whole("mesh", "/World/Plate", true),
            whole("curves", "/World/Strands", true),
            whole("native instance", "/World/Group/Outer_1", false),
            whole("nested instance", "/World/Group/Outer_0/Inner_1", false),
            whole("point instancer", "/World/Cards", true),
            whole("point instancer of curves", "/World/Tufts", true),
            secondInstance("point instance", card, cardRprim, SdfPath("/World/Cards")),
            secondInstance("point instance of curves", strand, strandRprim, SdfPath("/World/Tufts")),
        };
        Require(!cardRprim.IsEmpty() && !strandRprim.IsEmpty(), label + ": no rprim for a point instancer's prototype");
        // The colours that PrismRT's own task uploads, whose alpha is what stays of the picture, and the
        // constants that it draws them with: the size of a pixel, an outline of 2 pixels.
        struct { float pixel[2]; int outline, radius; } const constants = {{1.0f / size, 1.0f / size}, 1, 2};
        auto requireOwnHighlight = [&](Case const &c, std::string const &where) {
            hgi.uploads.clear();
            hgi.draws.clear();
            control->SetTaskContextData(HdxTokens->selectionState, VtValue(HdxSelectionTrackerSharedPtr(tracker)));
            control->SetTaskContextData(HdAovTokens->color, VtValue(picture));
            control->Execute(selectionPaths);
            const std::vector<uint8_t> &drawn = hgi.uploads["Prism selection"];
            const std::string what = label + ": select " + c.name + where + ": PrismRT's selection task ";
            Require(drawn.size() == shown.size() * 4, what + "uploads " + std::to_string(drawn.size()) + " bytes");
            size_t wrong = 0;
            for (size_t i = 0; i < shown.size(); ++i) {
                const std::array<uint8_t, 4> colour = c.expected(i) ? std::array<uint8_t, 4>{127, 127, 0, 127}
                                                                    : std::array<uint8_t, 4>{0, 0, 0, 255};
                wrong += !std::equal(colour.begin(), colour.end(), &drawn[4 * i]);
            }
            std::cout << "pick-selection: " << what << "colours " << wrong << " pixels wrong\n";
            Require(wrong == 0, what + "highlights the wrong pixels");
            const std::vector<uint8_t> &drawnWith = hgi.draws["Prism selection"];
            Require(drawnWith.size() == sizeof(constants) &&
                        std::memcmp(drawnWith.data(), &constants, sizeof(constants)) == 0,
                    what + "does not draw them as an outline");
        };
        for (Case const &c : cases) {
            c.select();
            tracker->UpdateSelection(renderIndex);
            VtIntArray offsets;
            const bool any = tracker->GetSelectionOffsetBuffer(renderIndex, true, false, &offsets);
            const std::vector<int> encoded = any ? std::vector<int>(offsets.cbegin(), offsets.cend())
                                                 : std::vector<int>{};
            const auto highlight = StockHighlight(encoded, prim, instance, element, kTrackerInstanceType);
            const auto shipped = StockHighlight(encoded, prim, instance, element, kStockColorizeInstanceType);
            size_t expectedCount = 0, highlighted = 0, wrong = 0, shippedHighlighted = 0, shippedWrong = 0;
            for (size_t i = 0; i < prim.size(); ++i) {
                const bool expected = c.expected(i);
                expectedCount += expected;
                highlighted += highlight[i] != 0;
                wrong += expected != (highlight[i] != 0);
                shippedHighlighted += shipped[i] != 0;
                shippedWrong += expected != (shipped[i] != 0);
            }
            std::cout << "pick-selection: " << label << ": select " << c.name << ": " << highlighted
                      << " pixels highlighted, " << expectedCount << " expected, " << wrong
                      << " wrong; the stock task as shipped highlights " << shippedHighlighted << " ("
                      << shippedWrong << " wrong)\n";
            Require(expectedCount > 20, label + ": select " + c.name + ": too few pixels show it");
            Require(wrong == 0, label + ": select " + c.name + ": the highlight differs from the selection");
            if (c.wholePrims)
                Require(shippedWrong == 0, label + ": select " + c.name +
                        ": the stock task's highlight differs from the selection");
            if (native && !classic) requireOwnHighlight(c, "");
        }
        // As in usdview: the engine selects the whole prim, and PrismRT's plugin prismUsdview sends the
        // instances. Last, as this setting cannot be unset.
        for (Case const &c : cases) {
            if (!native || classic) break;
            selectUsd(c.path);
            set("prism:selection:usdviewSelection", VtValue(VtStringArray{
                c.path.GetString() + "\t" + std::to_string(c.authoredInstance)}));
            requireOwnHighlight(c, " in usdview");
        }
        scenes.selectionSceneIndex->ClearSelection();
    }
    // PrismRT's own pick task and the stock one agree.
    Require(picked[false] == picked[true] && enclosed[false] == enclosed[true],
            hostKind + ": PrismRT's pick task and the stock one differ");

    // Clicks at whole pixel positions, as usdview's computePickFrustum makes
    // them for its free camera: a frustum one pixel wide around a pixel's
    // corner, with four pixel centres on its sides. A wall fills the view.
    stage->SetEditTarget(stage->GetSessionLayer());
    UsdGeomMesh wall = UsdGeomMesh::Define(stage, SdfPath("/World/Wall"));
    wall.CreatePointsAttr(VtValue(VtVec3fArray{{-900, -900, -3}, {900, -900, -3}, {900, 900, -3}, {-900, 900, -3}}));
    wall.CreateFaceVertexCountsAttr(VtValue(VtIntArray{4}));
    wall.CreateFaceVertexIndicesAttr(VtValue(VtIntArray{0, 1, 2, 3}));
    wall.CreateSubdivisionSchemeAttr(VtValue(UsdGeomTokens->none));
    const GfVec2i image(640, 360);
    std::string failures;
    for (bool native : {false, true}) {
        // The classic host has the stock task alone.
        if (native && classic) continue;
        set("prism:hydra:nativeTasks", VtValue(native));
        int allMisses = 0, allOutside = 0;
        // The stock task reports the lower left corner of the pixel it hit.
        const double toCenter = native ? 0.0 : 1.0;
        for (double distance : {2.0, 7.0, 30.0, 120.0}) {
            GfCamera camera;
            camera.SetPerspectiveFromAspectRatioAndFieldOfView(float(image[0]) / image[1], 60, GfCamera::FOVVertical);
            camera.SetClippingRange(GfRange1f(1, 2000000));
            camera.SetTransform(GfMatrix4d().SetTranslate(GfVec3d(0, 0, distance)) *
                                GfMatrix4d().SetRotate(GfRotation(GfVec3d::XAxis(), -15)) *
                                GfMatrix4d().SetRotate(GfRotation(GfVec3d::YAxis(), 25)));
            const GfFrustum view = camera.GetFrustum();
            const GfMatrix4d toNdc = view.ComputeViewMatrix() * view.ComputeProjectionMatrix();
            setFreeCamera(view, image);
            renderToConvergence();
            int clicks = 0, misses = 0, outside = 0;
            for (int y = 0; y < image[1]; y += 29) for (int x = 0; x < image[0]; x += 31) {
                const GfVec2d point(2.0 * x / image[0] - 1, 1 - 2.0 * y / image[1]);
                const GfVec2d pixel(1.0 / image[0], 1.0 / image[1]);
                const HdxPickHitVector hits = pickFrustum(view.ComputeNarrowedFrustum(point, pixel),
                                                          HdxPickTokens->resolveNearestToCenter);
                ++clicks;
                misses += hits.empty();
                for (HdxPickHit const &hit : hits) {
                    const GfVec3d ndc = toNdc.Transform(hit.worldSpaceHitPoint);
                    outside += std::abs((ndc[0] - point[0]) / pixel[0] + toCenter) > 1.001 ||
                               std::abs((ndc[1] - point[1]) / pixel[1] + toCenter) > 1.001;
                }
                // Slightly smaller, the frustum holds no pixel's centre.
                if (native)
                    outside += int(pickFrustum(view.ComputeNarrowedFrustum(point, pixel * 0.99),
                                               HdxPickTokens->resolveNearestToCenter).size());
            }
            std::cout << "pick-selection: " << hostKind << ", nativeTasks " << (native ? "on" : "off")
                      << ": clicks on pixel edges from " << distance << " units: " << misses << " of " << clicks
                      << " hit nothing, " << outside << " hits outside the frustum\n";
            allMisses += misses;
            allOutside += outside;
        }
        if (allMisses || allOutside)
            failures += std::string(", nativeTasks ") + (native ? "on" : "off") + ": " + std::to_string(allMisses) +
                        " clicks on pixel edges hit nothing, " + std::to_string(allOutside) +
                        " hits outside the frustum";
    }
    Require(failures.empty(), hostKind + failures);
    renderer = nullptr;
    controller.reset();
    ownIndex.reset();
    delegate = HdPluginRenderDelegateUniqueHandle();
    hgi.DestroyTexture(&picture);
}

int main(int argc, char **argv){
    try {
        Require(argc >= 2, "usage: prism_hydra_host_contract_test MODE ARGS...");
        const std::string mode = argv[1];
        Require(argc >= 3 || mode == "delegate-state", "usage: prism_hydra_host_contract_test MODE ARGS...");
        // The build's tests all get PRISM_CACHE_DIR=<build>/test-cache last:
        // a test of its own cache directory names it here.
        if (const char *cache = std::getenv("PRISM_TEST_CACHE_DIR")) SetEnvironment("PRISM_CACHE_DIR", cache);
        NewShaders();
        if (mode == "alpha") Alpha(argv[2]);
        else if (mode == "quiet-lights") QuietLights(argv[2]);
        else if (mode == "cpu-presentation") CpuPresentation(argv[2]);
        else if (mode == "settings-before-index") SettingsBeforeIndex(argv[2]);
        else if (mode == "converge-without-execute") ConvergeWithoutExecute(argv[2]);
        else if (mode == "repeated-execute") RepeatedExecute(argv[2]);
        else if (mode == "preview-wait") {
            if (!PreviewWait(argv[2])) {
                std::cout.flush();
                std::_Exit(77); // skipped; without static destruction, as below
            }
        }
        else if (mode == "two-delegates") TwoDelegates(argv[2]);
        else if (mode == "create-destroy")
            CreateDestroy(argv[2], argc > 3 ? std::atoi(argv[3])
                          : std::getenv("PRISM_HOST_CYCLES") ? std::atoi(std::getenv("PRISM_HOST_CYCLES")) : 24,
                          argc > 4 ? argv[4] : "cpu");
        else if (mode == "working-spaces") WorkingSpaces(argv[2]);
        else if (mode == "textures") Textures(argv[2]);
        else if (mode == "texture-reload") {
            Require(argc >= 5, "texture-reload DIR TARGET SPELLING [DEVICE]");
            TextureReload(argv[2], argv[3], argv[4], argc > 5 ? argv[5] : "cpu");
        }
        else if (mode == "stop-latency") {
            Require(argc >= 7, "stop-latency SCENE CAMERA DEVICE WIDTH HEIGHT [REPEATS] [MEDIAN_MS] [MAX_MS]");
            StopLatency(argv[2], argv[3], argv[4], std::atoi(argv[5]), std::atoi(argv[6]),
                        argc > 7 ? std::atoi(argv[7]) : 10, argc > 8 ? std::atof(argv[8]) : 0.0,
                        argc > 9 ? std::atof(argv[9]) : 0.0);
        } else if (mode == "instancers") {
            Require(argc >= 4, "instancers SCENE CAMERA");
            Instancers(argv[2], argv[3]);
        } else if (mode == "filters") {
            Require(argc >= 4, "filters SCENE CAMERA");
            Filters(argv[2], argv[3]);
        } else if (mode == "scene-filter-plugins") {
            SceneFilterPlugins(argv[2]);
        } else if (mode == "scene-index-filters") {
            Require(argc >= 4, "scene-index-filters SCENE CAMERA");
            SceneIndexFilters(argv[2], argv[3]);
        } else if (mode == "authored-backdrop") {
            AuthoredBackdrop(argv[2]);
        } else if (mode == "start-count") {
            Require(argc >= 5, "start-count SCENE CAMERA DEVICE [off|publish|full]");
            StartCount(argv[2], argv[3], argv[4], argc > 5 ? argv[5] : "");
        } else if (mode == "teardown-preparing") {
            Require(argc >= 7, "teardown-preparing SCENE CAMERA DEVICE WAIT_MS MAX_MS");
            TeardownPreparing(argv[2], argv[3], argv[4], std::atoi(argv[5]), std::atof(argv[6]));
        } else if (mode == "exit-preparing") {
            Require(argc >= 3, "exit-preparing SCENE");
            ExitPreparing(argv[2]);
        } else if (mode == "exit-live") {
            Require(argc >= 5, "exit-live SCENE CAMERA MILLISECONDS|rendering|paused|converged|compiling|stopped [DEVICE]");
            ExitLive(argv[2], argv[3], argv[4], argc > 5 ? argv[5] : "cpu");
        } else if (mode == "exit-creating") {
            Require(argc >= 4, "exit-creating SCENE CAMERA");
            ExitCreating(argv[2], argv[3]);
        } else if (mode == "teardown-compiling") {
            Require(argc >= 5, "teardown-compiling SCENE CAMERA MAX_MS [WAIT_MS]");
            TeardownCompiling(argv[2], argv[3], std::atof(argv[4]), argc > 5 ? std::atoi(argv[5]) : 0);
        } else if (mode == "teardown-creating") {
            Require(argc >= 5, "teardown-creating SCENE CAMERA MAX_MS");
            TeardownCreating(argv[2], argv[3], std::atof(argv[4]));
        } else if (mode == "denoised-color") {
            DenoisedColor(argv[2]);
        } else if (mode == "tile-progress") {
            TileProgress(argv[2]);
        } else if (mode == "image-revision") {
            ImageRevision(argv[2]);
        } else if (mode == "delegate-state") {
            DelegateState();
        } else if (mode == "scene-index-tasks") {
            SceneIndexTasks(argv[2], argc > 3 && std::string(argv[3]) == "launcher");
        } else if (mode == "pick-selection") {
            Require(argc >= 4, "pick-selection SCENE classic|scene-index");
            PickSelection(argv[2], argv[3]);
        } else throw std::runtime_error("Unknown mode " + mode);
    } catch (std::exception const &error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        std::cout.flush();
        // Static objects in prism.dll whose destructors touch threads are
        // leaked on purpose; skip static destruction.
        std::_Exit(1);
    }
    std::cout << "PASSED\n";
    std::cout.flush();
    std::_Exit(0);
}
