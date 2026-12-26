// Execute's wait for the preview of the camera it was given
// (SceneBridge::WaitForPreview). Checks:
// - colour, depth and primId read right after an Execute that waited are the
//   preview of that Execute's camera, also with two viewports in turn;
// - no output that shows another camera's picture is converged;
// - converged pictures are the ones without waits and without previews;
// - the wait ends at its limit while a slow preview runs, is not repeated
//   until a quick preview was measured again, and a stop during it, a failed
//   run or the viewport's end right after it does not hang;
// - no wait while paused, after a new size, during an edit, with previews
//   off or with PRISM_HYDRA_WAIT_FOR_PREVIEW=0.
// `preview-wait cpu|vulkan|metal`. `preview-wait-lost vulkan|metal` runs with
// PRISM_GPU_SIMULATE_DEVICE_LOST: the device breaks down during a preview.
#include "integration_fixture.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <tuple>
#include <vector>

namespace {
using namespace pxr;
using namespace prism::hydra;
using namespace prism::hydra::test;
using Clock = std::chrono::steady_clock;

// The limit of a wait, and what a busy machine may add to it.
constexpr double kLimitMs = 50.0, kSlackMs = 400.0;

void SetVariable(const char *name, const char *value)
{
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}
void SetWaiting(bool on) { SetVariable("PRISM_HYDRA_WAIT_FOR_PREVIEW", on ? nullptr : "0"); }

struct Picture {
    std::vector<uint8_t> color, depth, prim;
    bool operator==(Picture const &other) const = default;
};

// A viewport as a host drives it: Execute (PrismRenderPass::_Execute), then
// Map of each output.
struct Viewport {
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    HdRenderThread thread;
    std::unique_ptr<SceneBridge> bridge;
    PrismRenderBuffer color{SdfPath("/color"), &thread}, depth{SdfPath("/depth"), &thread},
        prim{SdfPath("/prim"), &thread};
    CameraState camera;
    HdRenderPassAovBindingVector bindings;
    TfTokenVector tags{HdRenderTagTokens->geometry};
    unsigned size = 0;

    explicit Viewport(prism::device::DevicePreference device)
    {
        bridge = std::make_unique<SceneBridge>(scene, &thread);
        thread.SetRenderCallback([this] { bridge->Render(); });
        thread.StartThread();
        for (auto [name, buffer, clear] :
             {std::tuple{HdAovTokens->color, &color, VtValue(GfVec4f(0))},
              std::tuple{HdAovTokens->depth, &depth, VtValue(1.0f)}, std::tuple{HdAovTokens->primId, &prim, VtValue(-1)}}) {
            HdRenderPassAovBinding binding;
            binding.aovName = name;
            binding.renderBuffer = buffer;
            binding.clearValue = clear;
            bindings.push_back(binding);
        }
        Resize(256);
        GfFrustum frustum;
        frustum.SetPerspective(40, 1, .001, 100);
        camera.projection = frustum.ComputeProjectionMatrix();
        Look(0);
        auto settings = bridge->GetSettings();
        settings.device = device;
        settings.samples = 2;
        settings.maxDepth = 3;
        settings.adaptiveThreshold = 0;
        settings.adaptivePreview = false;
        settings.previewMode = RenderSettings::PreviewMode::Approximate;
        settings.previewMaxDimension = 16;
        settings.refinementDelayMs = 2000;
        // No CPU pictures while a GPU compiles its kernels.
        settings.gpuPreparationPreview = false;
        settings.backgroundPreparation = RenderSettings::BackgroundPreparation::Off;
        bridge->SetSettings(settings);
        scene->AddPrims({{SdfPath("/Plane"), HdPrimTypeTokens->mesh, Plane()},
                         {SdfPath("/Back"), HdPrimTypeTokens->mesh, Plane(0.9f)},
                         {SdfPath("/Dome"), HdPrimTypeTokens->domeLight, Dome()}});
    }
    ~Viewport()
    {
        thread.StopRender();
        bridge.reset();
        thread.StopThread();
    }
    void Resize(unsigned pixels)
    {
        size = pixels;
        const GfVec3i dimensions(int(pixels), int(pixels), 1);
        color.Allocate(dimensions, HdFormatFloat32Vec4, false);
        depth.Allocate(dimensions, HdFormatFloat32, false);
        prim.Allocate(dimensions, HdFormatInt32, false);
    }
    // Camera `index`: every one sees other colours, depths and ids.
    void Look(int index)
    {
        camera.worldToView.SetTranslate(GfVec3d(-0.13 * (index % 7), 0.05 * (index % 3), -2.5 - 0.11 * index));
    }
    template <class Change> void Set(Change change)
    {
        auto settings = bridge->GetSettings();
        change(settings);
        bridge->SetSettings(settings);
    }
    void Execute()
    {
        if (bridge->Prepare(camera, bindings, tags, size, size)) thread.StartRender();
        bridge->NoteHostExecute();
        bridge->WaitForPreview();
    }
    static std::vector<uint8_t> Mapped(PrismRenderBuffer &buffer, size_t pixelBytes)
    {
        const size_t bytes = size_t(buffer.GetWidth()) * buffer.GetHeight() * pixelBytes;
        auto const *pixels = static_cast<const uint8_t *>(buffer.Map());
        std::vector<uint8_t> result;
        if (pixels) result.assign(pixels, pixels + bytes);
        buffer.Unmap();
        return result;
    }
    Picture Read() { return {Mapped(color, 16), Mapped(depth, 4), Mapped(prim, 4)}; }
    int64_t Count(const char *name) const { return Stat(bridge->GetStats(), name); }
    double LastWait() const
    {
        auto const stats = bridge->GetStats();
        auto const it = stats.find("previewWaitMilliseconds");
        Require(it != stats.end() && it->second.IsHolding<double>(), "no previewWaitMilliseconds statistic");
        return it->second.UncheckedGet<double>();
    }
    bool Prepared() const
    {
        auto const stats = bridge->GetStats();
        auto const it = stats.find("preparationPending");
        return it != stats.end() && it->second.IsHolding<bool>() && !it->second.UncheckedGet<bool>();
    }
    // Executes until a picture of the current camera and scene is shown.
    void Settle()
    {
        Wait([&] {
            Execute();
            auto const stats = bridge->GetStats();
            auto const it = stats.find("displayedFrameCurrent");
            return Prepared() && it != stats.end() && it->second.IsHolding<bool>() && it->second.UncheckedGet<bool>();
        }, "the viewport showed no current picture");
    }
    bool AnyConverged() const { return color.IsConverged() || depth.IsConverged() || prim.IsConverged(); }
    Picture Converged()
    {
        Set([](RenderSettings &s) { s.refinementDelayMs = 0; });
        Wait([&] {
            Execute();
            return Prepared() && bridge->IsConverged() && color.IsConverged() && depth.IsConverged() &&
                   prim.IsConverged();
        }, "the viewport did not converge");
        Picture picture = Read();
        Set([](RenderSettings &s) { s.refinementDelayMs = 2000; });
        return picture;
    }
    // Quick previews, measured: the next camera change waits.
    void Quick(int spare)
    {
        Set([](RenderSettings &s) { s.previewMaxDimension = 16; });
        Settle();
        for (int i = 0; i < 3; ++i) {
            Look(spare + i);
            Settle();
        }
    }
};

// Quick previews, `setup`, then one Execute of a new camera that waited. A
// busy machine can take longer than the limit for a quick preview, and the
// Execute after it does not wait: again then.
template <class Setup, class Act> void WaitedExecute(Viewport &view, Setup setup, Act act)
{
    for (int attempt = 0; attempt < 40; ++attempt) {
        // Another view first: one whose render failed does not render again.
        view.Look(7);
        view.Quick(1);
        setup();
        view.Look(6);
        const int64_t waits = view.Count("previewWaits");
        act();
        if (view.Count("previewWaits") == waits + 1) return;
    }
    throw std::runtime_error("no Execute waited for a preview");
}

constexpr int kCameras = 12;

std::vector<Picture> Previews(Viewport &view)
{
    std::vector<Picture> pictures;
    SetWaiting(false);
    for (int i = 0; i < kCameras; ++i) {
        view.Look(i);
        view.Settle();
        pictures.push_back(view.Read());
        for (int j = 0; j < i; ++j)
            Require(pictures[i].color != pictures[j].color && pictures[i].depth != pictures[j].depth &&
                    pictures[i].prim != pictures[j].prim, "two cameras of the test show the same picture");
    }
    Require(view.Count("previewWaits") == 0, "PRISM_HYDRA_WAIT_FOR_PREVIEW=0 waits");
    SetWaiting(true);
    return pictures;
}

// One Execute of a new camera; whether it waited and got its picture.
bool ShowsItsCamera(Viewport &view, int index, std::vector<Picture> const &expected)
{
    const int64_t waits = view.Count("previewWaits"), timeouts = view.Count("previewWaitTimeouts");
    view.Look(index);
    view.Execute();
    const bool converged = view.AnyConverged() || view.bridge->IsConverged();
    Require(!converged, "an output is converged while the refinement waits");
    // A busy machine may miss the limit; the picture is then an older one.
    if (view.Count("previewWaits") == waits || view.Count("previewWaitTimeouts") != timeouts) {
        view.Settle();
        return false;
    }
    Require(view.Read() == expected[index], "an output read after an Execute is of another camera");
    return true;
}

void PicturesOfTheirCamera(prism::device::DevicePreference device)
{
    Viewport first(device), second(device);
    first.Settle();
    second.Settle();
    auto const expected = Previews(first);
    Require(Previews(second) == expected, "two viewports preview a camera differently");
    int shown = 0, asked = 0;
    for (int round = 0; round < 3; ++round)
        for (int i = 0; i < kCameras; ++i, ++asked) shown += ShowsItsCamera(first, i, expected);
    std::cout << "preview-wait: " << shown << " of " << asked << " Executes showed their camera\n";
    Require(shown * 2 > asked, "most Executes did not wait for their preview");
    shown = 0;
    for (int i = 0; i < kCameras; ++i) {
        shown += ShowsItsCamera(first, i, expected);
        shown += ShowsItsCamera(second, (i + 5) % kCameras, expected);
    }
    Require(shown > kCameras, "most Executes of two viewports did not wait for their preview");
}

void ConvergedPictures(prism::device::DevicePreference device)
{
    Viewport view(device);
    view.Settle();
    std::vector<Picture> expected;
    view.Set([](RenderSettings &s) { s.previewEnabled = false; });
    for (int i = 0; i < 4; ++i) {
        view.Look(i);
        expected.push_back(view.Converged());
    }
    Require(view.Count("previewWaits") == 0, "an Execute waits with previews off");
    view.Set([](RenderSettings &s) { s.previewEnabled = true; });
    view.Settle();
    for (int round = 0; round < 3; ++round)
        for (int i = 0; i < 4; ++i) {
            view.Look(i);
            Require(view.Converged() == expected[i], "a converged picture differs from the one without a preview");
            // What is converged after the next camera is of that camera.
            view.Set([](RenderSettings &s) { s.refinementDelayMs = 0; });
            view.Execute();
            view.Look((i + 1) % 4);
            view.Execute();
            if (view.bridge->IsConverged() && view.color.IsConverged())
                Require(view.Read() == expected[(i + 1) % 4], "a picture of an earlier camera is converged");
        }
    Require(view.Count("previewWaits") > 0, "no camera change waited");
}

void NoWaits(prism::device::DevicePreference device)
{
    Viewport view(device);
    view.Quick(1);
    auto const none = [&](const char *what, auto &&act) {
        const int64_t waits = view.Count("previewWaits");
        act();
        Require(view.Count("previewWaits") == waits, what);
    };
    none("an Execute waits while paused", [&] {
        view.thread.PauseRender();
        view.Look(5);
        view.Execute();
        view.thread.ResumeRender();
    });
    view.Quick(1);
    none("an Execute waits after a new size", [&] {
        view.Resize(200);
        view.Look(5);
        view.Execute();
    });
    view.Resize(256);
    view.Quick(1);
    none("an Execute waits during an edit", [&] {
        view.scene->AddPrims({{SdfPath("/Back"), HdPrimTypeTokens->mesh, Plane(-0.8f)}});
        view.bridge->MarkSceneDirty();
        view.Look(5);
        view.Execute();
    });
    // The edit and the camera moves during it reach the picture.
    for (int i = 6; i < 10; ++i) {
        view.Look(i);
        view.Execute();
    }
    const Picture moved = view.Converged();
    view.bridge->RestartAccumulation();
    Require(view.Converged() == moved, "a picture after an edit in motion is not the current one");
}

void EndsWithoutAPreview(prism::device::DevicePreference device)
{
    auto const bounded = [](Viewport &view, const char *what) {
        Require(view.LastWait() < kLimitMs + kSlackMs, what);
    };
    // A preview of the full view takes over half a second here (the test's
    // delay per megapixel): the first camera change waits to the limit, the
    // next ones do not wait.
    auto const slow = [](Viewport &view) {
        view.Set([](RenderSettings &s) { s.previewMaxDimension = 256; });
        view.Settle();
    };
    {
        Viewport view(device);
        int64_t timeouts = 0;
        WaitedExecute(view, [&] { slow(view); timeouts = view.Count("previewWaitTimeouts"); }, [&] { view.Execute(); });
        Require(view.Count("previewWaitTimeouts") == timeouts + 1, "a slow preview did not end the wait at the limit");
        Require(view.LastWait() >= kLimitMs - 1.0, "a wait counted as over the limit ended before it");
        bounded(view, "a wait for a slow preview outlasted the limit");
        const int64_t waits = view.Count("previewWaits");
        for (int i = 7; i < 10; ++i) {
            view.Look(i);
            view.Execute();
        }
        Require(view.Count("previewWaits") == waits, "an Execute waits for previews known to be slow");
        // Quick previews are waited for again.
        WaitedExecute(view, [] {}, [&] { view.Execute(); });
    }
    {
        // A stop from another thread during a wait.
        Viewport view(device);
        WaitedExecute(view, [&] { slow(view); }, [&] {
            std::thread stopper([&] {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                view.bridge->Stop();
            });
            view.Execute();
            stopper.join();
        });
        bounded(view, "a wait outlasted the limit after a stop");
    }
    {
        // Runs that fail before their preview end the wait at once.
        Viewport view(device);
        bool atOnce = false;
        for (int attempt = 0; attempt < 10 && !atOnce; ++attempt) {
            int64_t timeouts = 0;
            WaitedExecute(view, [&] { timeouts = view.Count("previewWaitTimeouts"); }, [&] {
                SetVariable("PRISM_TEST_RENDER_FAILURE", "0");
                view.Execute();
                // The run may start late: it has failed before the hook goes.
                Wait([&] { return !view.thread.IsRendering(); }, "a failing run did not end");
                SetVariable("PRISM_TEST_RENDER_FAILURE", nullptr);
            });
            bounded(view, "a wait for a failed run outlasted the limit");
            atOnce = view.Count("previewWaitTimeouts") == timeouts;
        }
        Require(atOnce, "a failed run did not end the wait");
        // A new view renders again.
        view.Look(7);
        view.Quick(1);
    }
    {
        // Gone right after an Execute.
        Viewport view(device);
        view.Quick(1);
        view.Look(6);
        view.Execute();
    }
}
} // namespace

int RunPreviewWaitTests(prism::device::DevicePreference device)
{
    try {
        // Read once, at the first preview: 2.6 ms at 16x16, 655 ms at 256x256.
        SetVariable("PRISM_TEST_PREVIEW_DELAY_MS", "0,0,10000");
        SetWaiting(true);
        PicturesOfTheirCamera(device);
        ConvergedPictures(device);
        NoWaits(device);
        EndsWithoutAPreview(device);
    } catch (std::exception const &error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    std::cout << "preview wait tests passed\n";
    return 0;
}

int RunPreviewWaitLostTests(prism::device::DevicePreference device)
{
    try {
        SetWaiting(true);
        Viewport view(device);
        bool failed = false;
        for (int i = 0; i < 20000 && !failed; ++i) {
            view.Look(i % kCameras);
            view.Execute();
            Require(view.LastWait() < kLimitMs + kSlackMs, "a wait outlasted the limit with a lost device");
            auto const stats = view.bridge->GetStats();
            // The render fails, or goes on with the CPU device.
            auto const text = [&](const char *name) {
                auto const it = stats.find(name);
                return it != stats.end() && it->second.IsHolding<std::string>() ? it->second.UncheckedGet<std::string>()
                                                                                : std::string();
            };
            failed = !text("renderError").empty() || text("prismDevice").find("fallback") != std::string::npos;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        Require(failed, "the simulated loss of the device was not reported");
        for (int i = 0; i < 5; ++i) {
            view.Look(i);
            view.Execute();
            Require(view.LastWait() < kLimitMs + kSlackMs, "a wait outlasted the limit after a lost device");
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        Require(view.Count("previewWaits") > 0, "no camera change waited");
    } catch (std::exception const &error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    std::cout << "preview wait tests with a lost device passed\n";
    return 0;
}
