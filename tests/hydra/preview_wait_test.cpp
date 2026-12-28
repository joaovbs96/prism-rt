// Execute's wait for the preview of the camera it was given
// (SceneBridge::WaitForPreview). Checks:
// - colour, depth and primId read right after an Execute that waited are the
//   preview of that Execute's camera, also with two viewports in turn;
// - no output that shows another camera's picture is converged;
// - converged pictures are the ones without waits and without previews;
// - the wait ends at its limit while a slow preview runs, is not repeated
//   until a quick preview was measured again, and a stop during it, a failed
//   run or the viewport's end right after it does not hang;
// - no wait for previews under the lower bound, and no switching on and off
//   by a preview time that moves around a bound;
// - the first scene's load and a single long preview end no waits for long;
// - no wait while paused, after a new size, during an edit, with previews
//   off or with PRISM_HYDRA_WAIT_FOR_PREVIEW=0;
// - a light that changes with every camera, such as usdview's camera light,
//   prevents no wait and reaches the picture once the camera rests.
// `preview-wait cpu|vulkan|metal`; it returns 77 (skipped) where previews take
// no steady time. `preview-wait-lost vulkan|metal` runs with
// PRISM_GPU_SIMULATE_DEVICE_LOST: the device breaks down during a preview.
#include "integration_fixture.h"
#include "hydra/preview_wait_policy.h"

#include <algorithm>
#include <cmath>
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
const double kLimitMs = PreviewWaitPolicy::Milliseconds(PreviewWaitPolicy::kLimit).count(), kSlackMs = 400.0;
// Preview sizes and what the test's delay (10 ms per 1000 pixels) makes of
// them: under the lower bound, far over the limit.
constexpr int kShort = 16, kSlow = 256;
// The size of previews that are waited for; ChooseWaitedSize fits it to the
// machine.
int waitedSize = 54;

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
        settings.previewMaxDimension = waitedSize;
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
    // How long the last preview took.
    double LastPreview() const
    {
        auto const stats = bridge->GetStats();
        auto const it = stats.find("previewMilliseconds");
        Require(it != stats.end() && it->second.IsHolding<double>(), "no previewMilliseconds statistic");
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
    // Previews between the bounds, measured: the next camera change waits.
    void Quick(int spare)
    {
        Set([](RenderSettings &s) { s.previewMaxDimension = waitedSize; });
        Settle();
        for (int i = 0; i < 6; ++i) {
            Look(spare + i);
            Settle();
        }
    }
};

double Median(std::vector<double> times)
{
    std::sort(times.begin(), times.end());
    return times[times.size() / 2];
}

// A preview takes the test's delay and what the machine needs besides, which on
// a slow one can exceed the limit. Moves the size until the time is well
// between the bounds; the policy also counts the start of the run. False when
// no size gives steady times, as on some virtual machines: nothing that depends
// on them can be checked there.
bool ChooseWaitedSize(prism::device::DevicePreference device)
{
    using Ms = PreviewWaitPolicy::Milliseconds;
    const double low = Ms(PreviewWaitPolicy::kLowerBound + PreviewWaitPolicy::kGap).count() + 1.0;
    const double high = Ms(PreviewWaitPolicy::kLimit - 3 * PreviewWaitPolicy::kGap).count();
    for (int attempt = 0; attempt < 8; ++attempt) {
        Viewport view(device);
        view.Settle();
        std::vector<double> times;
        for (int i = 0; i < 18; ++i) {
            view.Look(1 + i % 9);
            view.Settle();
            times.push_back(view.LastPreview());
        }
        const double median = Median(times);
        auto const [shortest, longest] = std::minmax_element(times.begin(), times.end());
        std::cout << "preview-wait: previews of " << waitedSize << " pixels take " << median << " ms (" << *shortest
                  << " to " << *longest << ")\n";
        const auto between = std::count_if(times.begin(), times.end(), [&](double time) {
            return time >= low && time <= high + PreviewWaitPolicy::kGap.count();
        });
        if (median >= low && median <= high && between >= 14) return true;
        // The delay is 10 ms per 1000 pixels.
        const double pixels = double(waitedSize) * waitedSize + ((low + high) / 2 - median) * 100.0;
        waitedSize = std::clamp(int(std::sqrt(std::max(pixels, 0.0))), 24, 96);
    }
    return false;
}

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
        view.Look(10);
        const int64_t waits = view.Count("previewWaits");
        act();
        if (view.Count("previewWaits") == waits + 1) return;
    }
    throw std::runtime_error("no Execute waited for a preview");
}

// The most a round reached. A busy machine can miss the limit of a wait, so
// rounds are repeated until one reaches more than half of `asked`.
template <class Round> void RequireMost(int asked, Round round, const char *what)
{
    int best = 0;
    for (int i = 0; i < 10 && best * 2 <= asked; ++i) best = std::max(best, int(round()));
    std::cout << "preview-wait: " << best << " of " << asked << " Executes\n";
    Require(best * 2 > asked, what);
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
    // The preview ends the wait, not the limit.
    return view.LastWait() < kLimitMs - 2.0;
}

void PicturesOfTheirCamera(prism::device::DevicePreference device)
{
    Viewport first(device), second(device);
    first.Settle();
    second.Settle();
    auto const expected = Previews(first);
    Require(Previews(second) == expected, "two viewports preview a camera differently");
    for (int i = 0; i < 3; ++i)
        RequireMost(kCameras, [&] {
            int shown = 0;
            for (int camera = 0; camera < kCameras; ++camera) shown += ShowsItsCamera(first, camera, expected);
            return shown;
        }, "most Executes did not wait for their preview");
    RequireMost(2 * kCameras, [&] {
        int shown = 0;
        for (int i = 0; i < kCameras; ++i) {
            shown += ShowsItsCamera(first, i, expected);
            shown += ShowsItsCamera(second, (i + 5) % kCameras, expected);
        }
        return shown;
    }, "most Executes of two viewports did not wait for their preview");
}

// The time to load the first scene, longer than the limit here, is not a
// preview's: the first camera change after it is measured, the second one waits.
void AfterTheFirstScene(prism::device::DevicePreference device)
{
    for (int attempt = 0; attempt < 10; ++attempt) {
        Viewport view(device);
        view.Execute();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        view.Settle();
        view.Look(1);
        view.Settle();
        view.Look(2);
        view.Execute();
        if (view.Count("previewWaits") == 1) return;
    }
    throw std::runtime_error("the second camera after the first scene's load does not wait");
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
    view.Set([](RenderSettings &s) { s.previewEnabled = true; });
    view.Settle();
    // Previews of uneven times can keep the waits off: more rounds then, each
    // after quick previews, whose own waits do not count.
    int64_t waited = 0;
    for (int round = 0; round < 3 || (round < 13 && waited == 0); ++round) {
        if (round >= 3) {
            view.Set([](RenderSettings &s) { s.refinementDelayMs = 2000; });
            view.Quick(4);
        }
        const int64_t waits = view.Count("previewWaits");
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
        waited += view.Count("previewWaits") - waits;
    }
    Require(waited > 0, "no camera change waited");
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
    view.Set([](RenderSettings &s) { s.previewEnabled = false; });
    view.Settle();
    none("an Execute waits with previews off", [&] {
        view.Look(9);
        view.Execute();
    });
    view.Set([](RenderSettings &s) { s.previewEnabled = true; });
    view.Quick(1);
    none("an Execute waits after a new size", [&] {
        view.Resize(200);
        view.Look(5);
        view.Execute();
    });
    view.Resize(256);
    // Previews under the lower bound. The longer ones before them, and one
    // that a busy machine delays, still bring a few waits: a round without
    // any has to come.
    view.Set([](RenderSettings &s) { s.previewMaxDimension = kShort; });
    view.Settle();
    int64_t waited = 1;
    double typical = 0.0;
    for (int round = 0; round < 10 && waited > 0; ++round) {
        const int64_t waits = view.Count("previewWaits");
        std::vector<double> times;
        for (int i = 0; i < kCameras; ++i) {
            view.Look(i);
            view.Execute();
            // The next one is measured alone.
            view.Settle();
            times.push_back(view.LastPreview());
        }
        waited = view.Count("previewWaits") - waits;
        typical = Median(times);
    }
    // On a slow machine even these are not well under the bound; Policy()
    // checks it.
    if (waited != 0 && typical >= (PreviewWaitPolicy::kLowerBound - PreviewWaitPolicy::kGap).count())
        std::cout << "preview-wait: previews of " << kShort << " pixels take " << typical
                  << " ms, not well under the lower bound: not checked\n";
    else
        Require(waited == 0, "an Execute waits for previews under the lower bound");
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

// Edits of lights alone are held back while the camera moves.
void LightThatFollowsTheCamera(prism::device::DevicePreference device)
{
    Viewport view(device);
    view.Quick(1);
    view.Look(kCameras - 1);
    const Picture before = view.Converged();
    view.Quick(1);
    const int64_t held = view.Count("deferredEnvironmentCaptures");
    int edits = 0;
    RequireMost(kCameras, [&] {
        const int64_t waits = view.Count("previewWaits");
        for (int i = 0; i < kCameras; ++i) {
            view.scene->AddPrims({{SdfPath("/Dome"), HdPrimTypeTokens->domeLight, Dome({}, 1.0f + 0.1f * float(++edits))}});
            view.bridge->MarkSceneDirty(SceneDirtyKind::Environment, SdfPath("/Dome"));
            view.Look(i);
            view.Execute();
        }
        return view.Count("previewWaits") - waits;
    }, "most Executes did not wait while a light followed the camera");
    Require(view.Count("deferredEnvironmentCaptures") > held, "no edit of the light was held back");
    const Picture after = view.Converged();
    Require(after.color != before.color, "the light that followed the camera did not reach the picture");
    view.bridge->RestartAccumulation();
    Require(view.Converged() == after, "a picture after a light that followed the camera is not the current one");
}

// The rule itself, without a clock.
void Policy()
{
    using Ms = PreviewWaitPolicy::Milliseconds;
    const Ms low = PreviewWaitPolicy::kLowerBound, high = PreviewWaitPolicy::kLimit, gap = PreviewWaitPolicy::kGap;
    const Ms middle = (low + high) / 2;
    auto const after = [](PreviewWaitPolicy &policy, Ms time) {
        for (int i = 0; i < 40; ++i) policy.Measured(time);
        return policy.Waits();
    };
    PreviewWaitPolicy policy;
    Require(!policy.Waits(), "waits before any preview was measured");
    policy.Measured(middle);
    Require(policy.Waits(), "no wait between the bounds");
    Require(!after(policy, low - Ms(1.0)), "waits under the lower bound");
    // Inside the gap the last decision stays.
    Require(!after(policy, low + gap / 2), "a time inside the gap switches waits on");
    Require(after(policy, low + gap + Ms(1.0)), "no wait above the lower bound and its gap");
    Require(after(policy, low + gap / 2), "a time inside the gap switches waits off");
    Require(after(policy, high - gap / 2), "a time inside the upper gap switches waits off");
    // A time that moves around a bound does not flip the decision.
    for (Ms bound : {low, high}) {
        for (Ms start : {bound - Ms(8.0), bound + Ms(8.0)}) {
            after(policy, start);
            int flips = 0;
            bool last = policy.Waits();
            for (int i = 0; i < 200; ++i) {
                policy.Measured(bound + (i % 2 ? gap : -gap) * 0.5 - (bound == high ? gap : Ms(0.0)));
                flips += policy.Waits() != last;
                last = policy.Waits();
            }
            Require(flips <= 1, "a time around a bound switches waits on and off");
        }
    }
    // One preview over the limit ends the waits at once, as does a wait that
    // reached it.
    after(policy, middle);
    policy.Measured(high + Ms(1.0));
    Require(!policy.Waits(), "waits after a preview over the limit");
    after(policy, middle);
    policy.TimedOut();
    Require(!policy.Waits(), "waits after a wait that reached the limit");
    policy.Measured(middle);
    Require(policy.Waits(), "no wait after the next quick preview");
    // However long that one preview took, a few quick ones are enough.
    policy.Measured(Ms(5000.0));
    int quick = 0;
    for (; !policy.Waits() && quick < 100; ++quick) policy.Measured(middle);
    Require(quick > 0 && quick <= 5, "one long preview ends the waits for long");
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
        view.Set([](RenderSettings &s) { s.previewMaxDimension = kSlow; });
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
        view.Look(10);
        view.Execute();
    }
}
} // namespace

int RunPreviewWaitTests(prism::device::DevicePreference device)
{
    try {
        // Read once, at the first preview: 2.6 ms at 16x16, 29 ms at 54x54,
        // 655 ms at 256x256.
        SetVariable("PRISM_TEST_PREVIEW_DELAY_MS", "0,0,10000");
        SetWaiting(true);
        Policy();
        if (!ChooseWaitedSize(device)) {
            std::cout << "SKIPPED: previews take no steady time between the bounds of the wait on this machine\n";
            return 77;
        }
        PicturesOfTheirCamera(device);
        AfterTheFirstScene(device);
        ConvergedPictures(device);
        NoWaits(device);
        LightThatFollowsTheCamera(device);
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
        // Previews between the bounds of the wait.
        SetVariable("PRISM_TEST_PREVIEW_DELAY_MS", "29,0");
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
