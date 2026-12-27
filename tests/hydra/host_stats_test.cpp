// The render statistics a host reads to decide whether the image on screen is
// of the current scene and camera and whether the render failed:
// renderError belongs to the scene generation and camera of the run that
// failed, prismError keeps a render failure apart from a scene conversion
// failure, displayedFrameCurrent combines the frame checks, and
// prism:preview:enabled = false publishes no reduced-resolution preview. CPU
// device.
#include "integration_fixture.h"

#include <cstdlib>
#include <iostream>
#include <string>

namespace {
using namespace pxr;
using namespace prism::hydra;
using namespace prism::hydra::test;

void SetEnvironment(const char *name, const char *value)
{
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

std::string StringStat(VtDictionary const &stats, const char *name)
{
    auto it = stats.find(name);
    return it != stats.end() && it->second.IsHolding<std::string>()
        ? it->second.UncheckedGet<std::string>() : std::string("<missing>");
}

bool BoolStat(VtDictionary const &stats, const char *name)
{
    auto it = stats.find(name);
    Require(it != stats.end() && it->second.IsHolding<bool>(), (std::string("no bool statistic ") + name).c_str());
    return it->second.UncheckedGet<bool>();
}

bool Contains(std::string const &text, const char *part) { return text.find(part) != std::string::npos; }

// The rule displayedFrameCurrent stands for.
bool CombinedChecks(VtDictionary const &stats)
{
    const int64_t displayed = Stat(stats, "displayedCameraRevision");
    return !BoolStat(stats, "displayedScenePredatesEdits") && displayed == Stat(stats, "requestedCameraRevision") &&
        displayed != 0 && StringStat(stats, "renderError").empty();
}

bool Current(Fixture &fixture)
{
    const auto stats = fixture.bridge->GetStats();
    const bool current = BoolStat(stats, "displayedFrameCurrent");
    Require(current == CombinedChecks(stats), "displayedFrameCurrent disagrees with the checks it combines");
    return current;
}

// A converged render shows the current scene and camera, or it ended for good
// without one: a failure (renderError, snapshotError) or no image. Statistics
// that call a render converged count all of its samples.
void RequireConvergedCurrent(Fixture &fixture, const char *when)
{
    const bool converged = fixture.bridge->IsConverged();
    const auto stats = fixture.bridge->GetStats();
    const bool failed = !StringStat(stats, "renderError").empty() || !StringStat(stats, "snapshotError").empty();
    Require(failed || !BoolStat(stats, "converged") ||
                Stat(stats, "completedSamples") == fixture.bridge->GetSettings().samples,
            (std::string(when) + ": converged beside an earlier sample count").c_str());
    if (!converged || BoolStat(stats, "displayedFrameCurrent")) return;
    Require(failed, (std::string(when) + ": converged on a frame that is not current, with no failure").c_str());
}

const TfTokenVector &Tags()
{
    static const TfTokenVector tags{HdRenderTagTokens->geometry};
    return tags;
}

// Prepares until nothing is pending: the edits are published, or their
// preparation failed for good (snapshotError).
void PrepareSettled(Fixture &fixture)
{
    Wait([&] {
        fixture.bridge->Prepare(fixture.camera, fixture.bindings, Tags(), Fixture::Size, Fixture::Size);
        auto stats = fixture.bridge->GetStats();
        auto pending = stats.find("preparationPending");
        if (pending == stats.end() || !pending->second.IsHolding<bool>() || pending->second.UncheckedGet<bool>())
            return false;
        return Stat(stats, "displayedGeneration") >= Stat(stats, "preparationGeneration") ||
            !StringStat(stats, "snapshotError").empty();
    }, "preparation timed out");
}

void RenderAt(Fixture &fixture)
{
    PrepareSettled(fixture);
    RequireConvergedCurrent(fixture, "after Prepare");
    fixture.thread.StartRender();
    Wait([&] {
        RequireConvergedCurrent(fixture, "while rendering");
        return fixture.color.IsConverged() && fixture.bridge->IsConverged();
    }, "the render never converged");
    fixture.thread.StopRender();
    RequireConvergedCurrent(fixture, "after the render");
}

void MoveCamera(Fixture &fixture, double z) { fixture.camera.worldToView.SetTranslate(GfVec3d(0, 0, z)); }

// One host frame's Prepare, without rendering.
void PrepareOnce(Fixture &fixture)
{
    fixture.bridge->Prepare(fixture.camera, fixture.bindings, Tags(), Fixture::Size, Fixture::Size);
}

// One host frame, as the render pass makes it.
void HostFrame(Fixture &fixture)
{
    if (fixture.bridge->Prepare(fixture.camera, fixture.bindings, Tags(), Fixture::Size, Fixture::Size))
        fixture.thread.StartRender();
}

// Restarts the accumulation and leaves its run in flight, paused before the
// first pass, until thread.ResumeRender().
void StartHeldRun(Fixture &fixture)
{
    fixture.thread.PauseRender();
    fixture.bridge->RestartAccumulation();
    HostFrame(fixture);
    Wait([&] { return VtDictionaryGet<double>(fixture.bridge->GetStats(), "elapsedSeconds") > 0.0; },
         "the held run did not start");
}

// A renderer over a filled scene reports no converged render before its first
// host frame.
void FirstStatsChecks()
{
    HdRenderThread thread;
    auto scene = HdRetainedSceneIndex::New();
    scene->AddPrims({{SdfPath("/Plane"), HdPrimTypeTokens->mesh, Plane()}});
    SceneBridge bridge(scene, &thread);
    const auto stats = bridge.GetStats();
    Require(!BoolStat(stats, "converged") && VtDictionaryGet<double>(stats, "percentDone") == 0.0,
            "the statistics report a converged render before anything rendered");
}

void RenderErrorChecks(Fixture &fixture)
{
    // 1. A failure is reported for its own camera, and no longer once the
    // host has set another camera, before any run of that camera.
    SetEnvironment("PRISM_TEST_RENDER_FAILURE", "0");
    MoveCamera(fixture, -3.1);
    RenderAt(fixture);
    auto stats = fixture.bridge->GetStats();
    Require(!StringStat(stats, "renderError").empty(), "the failure is not reported by renderError");
    Require(Contains(StringStat(stats, "prismError"), "render failed"), "the failure is not reported by prismError");
    Require(!Current(fixture), "a failed render's camera counts as displayed");
    Require(fixture.bridge->IsConverged(), "a failed render does not converge: a host would wait for ever");
    SetEnvironment("PRISM_TEST_RENDER_FAILURE", nullptr);
    MoveCamera(fixture, -3.0);
    PrepareOnce(fixture);
    stats = fixture.bridge->GetStats();
    Require(StringStat(stats, "renderError").empty(),
            ("the previous camera's failure is reported for the new camera: " + StringStat(stats, "renderError"))
                .c_str());
    Require(Contains(StringStat(stats, "prismError"), "render failed"),
            "prismError dropped the failure before a run succeeded");
    // 2. A successful run clears both.
    RenderAt(fixture);
    stats = fixture.bridge->GetStats();
    Require(StringStat(stats, "renderError").empty(), "renderError after a successful run");
    Require(StringStat(stats, "prismError").empty(),
            ("prismError after a successful run: " + StringStat(stats, "prismError")).c_str());
    Require(Current(fixture), "the successful render is not current");
}

void ConversionErrorChecks(Fixture &fixture)
{
    // A render failure, then edits whose conversion fails. Renders keep
    // failing meanwhile: the background preparation can start one, and a
    // successful render clears the earlier failure.
    SetEnvironment("PRISM_TEST_RENDER_FAILURE", "0");
    MoveCamera(fixture, -3.1);
    RenderAt(fixture);
    SetEnvironment("PRISM_TEST_SNAPSHOT_FAILURE", "1");
    fixture.scene->AddPrims({{SdfPath("/Second"), HdPrimTypeTokens->mesh, Plane(2.0f)}});
    fixture.bridge->MarkSceneDirty();
    PrepareSettled(fixture);
    auto stats = fixture.bridge->GetStats();
    Require(!StringStat(stats, "snapshotError").empty(),
            ("the forced conversion failure is not reported: prismError '" + StringStat(stats, "prismError") +
             "' generations " + std::to_string(Stat(stats, "displayedGeneration")) + "/" +
             std::to_string(Stat(stats, "preparationGeneration")) + " reason " +
             StringStat(stats, "lastRebuildReason")).c_str());
    std::string error = StringStat(stats, "prismError");
    Require(Contains(error, "scene conversion failed") && Contains(error, "render failed"),
            ("prismError does not hold both failures: " + error).c_str());
    Require(!Current(fixture), "a frame of a scene older than the edits counts as current");

    // A successful run of the last good scene clears the render part only.
    SetEnvironment("PRISM_TEST_RENDER_FAILURE", nullptr);
    SetEnvironment("PRISM_TEST_SNAPSHOT_FAILURE", nullptr);
    MoveCamera(fixture, -3.0);
    RenderAt(fixture);
    stats = fixture.bridge->GetStats();
    error = StringStat(stats, "prismError");
    Require(Contains(error, "scene conversion failed") && !Contains(error, "render failed"),
            ("prismError after a successful run over a failed conversion: " + error).c_str());
    Require(StringStat(stats, "renderError").empty(), "renderError after a successful run");
    Require(!Current(fixture), "the last good scene's frame counts as current while edits failed");
    Require(fixture.bridge->IsConverged(),
            "the render does not converge while the edits cannot be prepared: a host would wait for ever");

    // The next good conversion clears the rest.
    fixture.scene->RemovePrims({SdfPath("/Second")});
    fixture.bridge->MarkSceneDirty();
    RenderAt(fixture);
    stats = fixture.bridge->GetStats();
    Require(StringStat(stats, "prismError").empty(),
            ("prismError after a good conversion: " + StringStat(stats, "prismError")).c_str());
    Require(StringStat(stats, "snapshotError").empty(), "snapshotError after a good conversion");
    Require(Current(fixture), "the render after a good conversion is not current");
}

void CurrentFrameChecks(Fixture &fixture)
{
    // An edit: the displayed frame predates it until its scene renders.
    fixture.scene->AddPrims({{SdfPath("/Third"), HdPrimTypeTokens->mesh, Plane(-2.0f)}});
    fixture.bridge->MarkSceneDirty();
    Require(!Current(fixture), "the frame is current right after an edit");
    // A new camera in the same host frame: the rebuild runs and the
    // displayed frame is of the previous camera.
    MoveCamera(fixture, -3.2);
    PrepareOnce(fixture);
    {
        const auto stats = fixture.bridge->GetStats();
        Require(Stat(stats, "requestedCameraRevision") > Stat(stats, "displayedCameraRevision"),
                "the new camera is not requested");
    }
    Require(!Current(fixture), "the frame is current during the rebuild, before the new camera rendered");
    RenderAt(fixture);
    Require(Current(fixture), "the frame of the edited scene and new camera is not current");
    // An edit alone: once its scene is installed, the image on show is still
    // the old scene's until the new one renders.
    fixture.scene->RemovePrims({SdfPath("/Third")});
    fixture.bridge->MarkSceneDirty();
    PrepareSettled(fixture);
    {
        const auto stats = fixture.bridge->GetStats();
        Require(Stat(stats, "displayedGeneration") == Stat(stats, "preparationGeneration") &&
                    Stat(stats, "displayedCameraRevision") == Stat(stats, "requestedCameraRevision"),
                "the edit is not installed under the same camera");
    }
    Require(!Current(fixture), "the old scene's frame is current once the edited scene is installed");
    Require(!fixture.bridge->IsConverged(), "converged before the edited scene rendered");
    RenderAt(fixture);
    Require(Current(fixture), "the frame of the edited scene is not current");
    // A render of an edit that fails before its first image ends the wait,
    // and the old scene's frame does not count as the edit's.
    SetEnvironment("PRISM_TEST_RENDER_FAILURE", "0");
    fixture.scene->AddPrims({{SdfPath("/Third"), HdPrimTypeTokens->mesh, Plane(-2.0f)}});
    fixture.bridge->MarkSceneDirty();
    RenderAt(fixture);
    SetEnvironment("PRISM_TEST_RENDER_FAILURE", nullptr);
    Require(!StringStat(fixture.bridge->GetStats(), "renderError").empty(), "the failed render of the edit is not reported");
    Require(!Current(fixture), "the old scene's frame is current after the edited scene's render failed");
    Require(fixture.bridge->IsConverged(), "the failed render of the edit does not converge: a host would wait for ever");
    fixture.bridge->RestartAccumulation();
    RenderAt(fixture);
    Require(Current(fixture), "the frame of the edited scene is not current after the failure");
    // A camera change alone.
    MoveCamera(fixture, -3.0);
    PrepareOnce(fixture);
    Require(!Current(fixture), "the frame is current before the new camera rendered");
    Require(!fixture.bridge->IsConverged(), "converged before the new camera rendered");
    RenderAt(fixture);
    Require(Current(fixture), "the frame of the new camera is not current");
}

// A failed render of the view on show empties the buffers: nothing is current
// until a later run's first image.
void FailedRerenderChecks(Fixture &fixture)
{
    RenderAt(fixture);
    Require(Current(fixture), "the render before the failure is not current");
    // It fails before its first image, then after it.
    for (const char *images : {"0", "1"}) {
        SetEnvironment("PRISM_TEST_RENDER_FAILURE", images);
        fixture.bridge->RestartAccumulation();
        RenderAt(fixture);
        Require(!Current(fixture), "the buffers a failed render emptied count as current");
    }
    SetEnvironment("PRISM_TEST_RENDER_FAILURE", nullptr);
    // Without a preview, the held run has no image yet.
    auto settings = fixture.bridge->GetSettings();
    settings.previewEnabled = false;
    fixture.bridge->SetSettings(settings);
    StartHeldRun(fixture);
    Require(!Current(fixture), "the emptied buffers count as current before the next run's first image");
    fixture.thread.ResumeRender();
    RenderAt(fixture);
    Require(Current(fixture), "the render after the failure is not current");
    settings.previewEnabled = true;
    fixture.bridge->SetSettings(settings);
}

// Restart() prepares a scene again whose preparation failed, and does nothing
// to a scene that is fine.
void RestartRetryChecks(Fixture &fixture)
{
    // Nothing failed: Restart prepares nothing again.
    PrepareSettled(fixture);
    const int64_t generation = Stat(fixture.bridge->GetStats(), "preparationGeneration");
    fixture.bridge->RestartAccumulation();
    PrepareSettled(fixture);
    Require(Stat(fixture.bridge->GetStats(), "preparationGeneration") == generation,
            "Restart prepared the scene again with no failure pending");

    // Two forced failures (the attempt and its automatic retry), then
    // success: the scene stays failed until the host's Restart.
    SetEnvironment("PRISM_TEST_SNAPSHOT_FAILURE_COUNT", "2");
    fixture.scene->AddPrims({{SdfPath("/RetryA"), HdPrimTypeTokens->mesh, Plane(3.0f)}});
    fixture.bridge->MarkSceneDirty();
    PrepareSettled(fixture);
    Require(!StringStat(fixture.bridge->GetStats(), "snapshotError").empty(), "the forced failures are not reported");
    fixture.bridge->RestartAccumulation();
    Require(StringStat(fixture.bridge->GetStats(), "snapshotError").empty(),
            "snapshotError stays after Restart while the retry runs");
    RenderAt(fixture);
    auto stats = fixture.bridge->GetStats();
    Require(StringStat(stats, "snapshotError").empty(),
            ("Restart did not recover the scene: " + StringStat(stats, "snapshotError")).c_str());
    Require(Current(fixture), "the retried scene's render is not current");
    SetEnvironment("PRISM_TEST_SNAPSHOT_FAILURE_COUNT", nullptr);

    // A failure that persists: Restart retries, fails again and reports it.
    SetEnvironment("PRISM_TEST_SNAPSHOT_FAILURE", "1");
    fixture.scene->AddPrims({{SdfPath("/RetryB"), HdPrimTypeTokens->mesh, Plane(-3.0f)}});
    fixture.bridge->MarkSceneDirty();
    PrepareSettled(fixture);
    Require(!StringStat(fixture.bridge->GetStats(), "snapshotError").empty(), "the persistent failure is not reported");
    fixture.bridge->RestartAccumulation();
    PrepareSettled(fixture);
    Require(!StringStat(fixture.bridge->GetStats(), "snapshotError").empty(),
            "the persistent failure disappeared after Restart");
    fixture.thread.StartRender();
    Wait([&] { return fixture.bridge->IsConverged(); }, "a scene that cannot be prepared keeps a host waiting");
    fixture.thread.StopRender();
    // The cause goes; the next Restart recovers.
    SetEnvironment("PRISM_TEST_SNAPSHOT_FAILURE", nullptr);
    fixture.bridge->RestartAccumulation();
    RenderAt(fixture);
    Require(StringStat(fixture.bridge->GetStats(), "snapshotError").empty(), "Restart did not recover after the cause went");
    Require(Current(fixture), "the recovered scene's render is not current");
}

// A first scene that could not be prepared is prepared again once a setting
// or a render tag that its build reads changes.
void FirstSceneFailureChecks()
{
    for (const bool setting : {true, false}) {
        SetEnvironment("PRISM_TEST_SNAPSHOT_FAILURE", "1");
        Fixture fixture;
        fixture.scene->AddPrims({{SdfPath("/Plane"), HdPrimTypeTokens->mesh, Plane()}});
        PrepareSettled(fixture);
        Require(!StringStat(fixture.bridge->GetStats(), "snapshotError").empty(),
                "the first scene's failure is not reported");
        SetEnvironment("PRISM_TEST_SNAPSHOT_FAILURE", nullptr);
        if (setting) {
            auto settings = fixture.bridge->GetSettings();
            settings.defaultCurveWidth = 0.3;
            fixture.bridge->SetSettings(settings);
        } else fixture.tags.push_back(HdRenderTagTokens->proxy);
        Wait([&] {
            fixture.bridge->Prepare(fixture.camera, fixture.bindings, fixture.tags, Fixture::Size, Fixture::Size);
            return Stat(fixture.bridge->GetStats(), "displayedGeneration") > 0;
        }, setting ? "a setting does not prepare the failed first scene again"
                   : "a render tag does not prepare the failed first scene again");
    }
}

// A preparation that fails for good while the earlier scene renders: the
// render still converges, without another host frame.
void FailureWhileRenderingChecks(Fixture &fixture)
{
    SetEnvironment("PRISM_TEST_SNAPSHOT_FAILURE", "1");
    for (const bool edit : {true, false}) {
        if (edit) {
            fixture.scene->AddPrims({{SdfPath("/Fails"), HdPrimTypeTokens->mesh, Plane(4.0f)}});
            fixture.bridge->MarkSceneDirty();
        }
        // Without an edit, the Restart in here prepares the failed one again.
        StartHeldRun(fixture);
        Wait([&] {
            HostFrame(fixture);
            return !StringStat(fixture.bridge->GetStats(), "snapshotError").empty();
        }, "the failure during a render is not reported");
        fixture.thread.ResumeRender();
        Wait([&] { return fixture.bridge->IsConverged(); }, edit
            ? "a render never converges after an edit that cannot be prepared"
            : "a render never converges after a Restart that cannot prepare the scene");
    }
    SetEnvironment("PRISM_TEST_SNAPSHOT_FAILURE", nullptr);
    fixture.scene->RemovePrims({SdfPath("/Fails")});
    fixture.bridge->MarkSceneDirty();
    RenderAt(fixture);
    Require(Current(fixture), "the render after the failures is not current");
}

// The allocation of a buffer outside the bindings stops the render: the next
// host frame continues it. After the host's Stop only a change does.
void InterruptedRenderChecks(Fixture &fixture)
{
    PrismRenderBuffer unbound(SdfPath("/unbound"), &fixture.thread);
    StartHeldRun(fixture);
    unbound.Allocate(GfVec3i(8, 8, 1), HdFormatFloat32Vec4, false);
    Require(!fixture.thread.IsRendering(), "the allocation did not stop the render");
    fixture.thread.ResumeRender();
    HostFrame(fixture);
    Wait([&] { return fixture.bridge->IsConverged(); }, "a render that an allocation stopped never converges");
    Require(Current(fixture), "the continued render is not current");

    StartHeldRun(fixture);
    fixture.bridge->Stop();
    HostFrame(fixture);
    Require(!fixture.thread.IsRendering(), "a host frame without a change ended the host's Stop");
    fixture.thread.ResumeRender();
    fixture.bridge->RestartAccumulation();
    RenderAt(fixture);
    Require(Current(fixture), "the render after Stop and Restart is not current");
}

// passScratchBytes: 0 while keepPassScratch is off, the held storage (at
// least 20 bytes per pixel) while it is on.
void PassScratchChecks(Fixture &fixture)
{
    auto settings = fixture.bridge->GetSettings();
    settings.keepPassScratch = false;
    fixture.bridge->SetSettings(settings);
    MoveCamera(fixture, -3.1);
    RenderAt(fixture);
    Require(Stat(fixture.bridge->GetStats(), "passScratchBytes") == 0, "storage is held with keepPassScratch off");
    settings.keepPassScratch = true;
    fixture.bridge->SetSettings(settings);
    MoveCamera(fixture, -3.0);
    RenderAt(fixture);
    const int64_t held = Stat(fixture.bridge->GetStats(), "passScratchBytes");
    Require(held >= int64_t(Fixture::Size) * Fixture::Size * 20,
            ("passScratchBytes is " + std::to_string(held) + " with keepPassScratch on").c_str());
    settings.keepPassScratch = false;
    fixture.bridge->SetSettings(settings);
    MoveCamera(fixture, -3.1);
    RenderAt(fixture);
    Require(Stat(fixture.bridge->GetStats(), "passScratchBytes") == 0, "storage is still held after keepPassScratch went off");
}

void PreviewChecks(Fixture &fixture)
{
    // The refinement delay would hold the full-resolution passes after a
    // preview; without a preview there is neither.
    auto settings = fixture.bridge->GetSettings();
    settings.refinementDelayMs = 2000;
    settings.previewEnabled = true;
    fixture.bridge->SetSettings(settings);
    // Only a new camera previews: leave the one an earlier check ended on.
    MoveCamera(fixture, -3.0);
    PrepareSettled(fixture);
    MoveCamera(fixture, -3.1);
    PrepareSettled(fixture);
    int64_t previews = Stat(fixture.bridge->GetStats(), "previewPublishes");
    fixture.thread.StartRender();
    try {
        Wait([&] { return Stat(fixture.bridge->GetStats(), "previewPublishes") > previews; }, "");
    } catch (std::exception const &) {
        const auto failed = fixture.bridge->GetStats();
        throw std::runtime_error("the default settings published no preview: previews " + std::to_string(previews) +
            " -> " + std::to_string(Stat(failed, "previewPublishes")) + ", samples " +
            std::to_string(Stat(failed, "completedSamples")) + ", delays " +
            std::to_string(Stat(failed, "refinementDelays")) + ", converged " +
            std::to_string(fixture.bridge->IsConverged()));
    }
    fixture.thread.StopRender();

    settings.previewEnabled = false;
    fixture.bridge->SetSettings(settings);
    MoveCamera(fixture, -3.0);
    PrepareSettled(fixture);
    auto stats = fixture.bridge->GetStats();
    previews = Stat(stats, "previewPublishes");
    const int64_t delays = Stat(stats, "refinementDelays");
    fixture.thread.StartRender();
    // The first frame published is a full-resolution pass: no preview is
    // published before it.
    Wait([&] { return Current(fixture); }, "no frame was published without a preview");
    stats = fixture.bridge->GetStats();
    Require(Stat(stats, "previewPublishes") == previews, "a preview was published with prism:preview:enabled off");
    Wait([&] { return fixture.color.IsConverged() && fixture.bridge->IsConverged(); },
         "the render without a preview never converged");
    fixture.thread.StopRender();
    stats = fixture.bridge->GetStats();
    Require(Stat(stats, "previewPublishes") == previews, "a preview was published with prism:preview:enabled off");
    Require(Stat(stats, "refinementDelays") == delays, "the refinement delay ran without a preview");
    Require(Stat(stats, "completedSamples") >= 1, "no full-resolution pass completed");
    const auto color = Read<float>(fixture.color);
    const size_t centre = (Fixture::Size / 2) * Fixture::Size + Fixture::Size / 2;
    Require(color.size() > centre * 4 + 3 && color[centre * 4 + 3] > 0.5f, "the render without a preview has no image");

    // Hydra's enableInteractive false (a batch host) skips the preview too.
    settings.previewEnabled = true;
    settings.enableInteractive = false;
    fixture.bridge->SetSettings(settings);
    MoveCamera(fixture, -3.1);
    PrepareSettled(fixture);
    previews = Stat(fixture.bridge->GetStats(), "previewPublishes");
    fixture.thread.StartRender();
    Wait([&] { return fixture.color.IsConverged() && fixture.bridge->IsConverged(); },
         "the render with enableInteractive false never converged");
    fixture.thread.StopRender();
    Require(Stat(fixture.bridge->GetStats(), "previewPublishes") == previews,
            "a preview was published with enableInteractive false");
    settings.enableInteractive = true;
    settings.refinementDelayMs = 0;
    fixture.bridge->SetSettings(settings);
}

} // namespace

int RunHostStatsTests()
{
    try {
        FirstStatsChecks();
        FirstSceneFailureChecks();
        Fixture fixture;
        auto settings = fixture.bridge->GetSettings();
        settings.device = prism::device::DevicePreference::Cpu;
        settings.samples = 4;
        fixture.bridge->SetSettings(settings);
        fixture.scene->AddPrims({{SdfPath("/Plane"), HdPrimTypeTokens->mesh, Plane()},
                                 {SdfPath("/Dome"), HdPrimTypeTokens->domeLight, Dome()}});
        SetEnvironment("PRISM_TEST_RENDER_FAILURE", nullptr);
        SetEnvironment("PRISM_TEST_SNAPSHOT_FAILURE", nullptr);
        Require(!Current(fixture), "a frame is current before anything rendered");
        RenderAt(fixture);
        Require(Current(fixture), "the first render is not current");
        RenderErrorChecks(fixture);
        ConversionErrorChecks(fixture);
        CurrentFrameChecks(fixture);
        FailedRerenderChecks(fixture);
        RestartRetryChecks(fixture);
        FailureWhileRenderingChecks(fixture);
        InterruptedRenderChecks(fixture);
        PassScratchChecks(fixture);
        PreviewChecks(fixture);
    } catch (std::exception const &error) {
        SetEnvironment("PRISM_TEST_RENDER_FAILURE", nullptr);
        SetEnvironment("PRISM_TEST_SNAPSHOT_FAILURE", nullptr);
        SetEnvironment("PRISM_TEST_SNAPSHOT_FAILURE_COUNT", nullptr);
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    std::cout << "host statistics tests passed\n";
    return 0;
}
