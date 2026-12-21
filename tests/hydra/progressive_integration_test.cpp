#include "integration_fixture.h"
#include "session/refinement_tiles.h"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <optional>
#include <thread>

int RunProgressiveIntegrationTests()
{
    using namespace pxr;
    using namespace prism::hydra::test;
    try {
        // An odd viewport exercises clipped tiles. Coverage and early spatial
        // distribution are observable scheduling requirements, not timings.
        const auto schedule = prism::session::MakeRefinementTiles(1001, 733);
        std::vector<unsigned char> coverage(1001 * 733, 0);
        unsigned quadrants = 0;
        for (size_t i = 0; i < schedule.size(); ++i) {
            auto const &tile = schedule[i];
            if (i < 4) quadrants |= 1u << ((tile.x >= 500) + 2 * (tile.y >= 366));
            for (unsigned y = tile.y; y < tile.y + tile.height; ++y)
                for (unsigned x = tile.x; x < tile.x + tile.width; ++x)
                    ++coverage[y * 1001 + x];
        }
        Require(quadrants == 15 && std::all_of(coverage.begin(), coverage.end(),
                    [](unsigned char count) { return count == 1; }),
                "Refinement tiles failed spatial distribution or exact coverage");
        Fixture fixture;
        fixture.scene->AddPrims({{SdfPath("/Dome"), HdPrimTypeTokens->domeLight, Dome()},
                                 {SdfPath("/Mesh"), HdPrimTypeTokens->mesh, Plane()}});
        constexpr unsigned size = 2048;
        fixture.color.Allocate(GfVec3i(size,size,1), HdFormatFloat32Vec4,false);
        fixture.prim.Allocate(GfVec3i(size,size,1), HdFormatInt32,false);
        auto settings = fixture.bridge->GetSettings(); settings.samples = 2;
        // Pausing mid-pass needs a pass that outlasts the display cadence; GPU
        // devices finish this plane too quickly. The protocol under test is
        // the same for every device.
        settings.device = prism::device::DevicePreference::Cpu;
        // After a direct-light preview the first pass's tiles are held for a
        // handover window, which a fast first pass can finish within: no
        // tile would be presented. The path-traced preview has no handover.
        settings.previewMode = decltype(settings.previewMode)::PathTraced;
        fixture.bridge->SetSettings(settings);
        TfTokenVector tags{HdRenderTagTokens->geometry};
        Wait([&] {
            fixture.bridge->Prepare(fixture.camera,fixture.bindings,tags,size,size);
            const auto stats = fixture.bridge->GetStats();
            const auto pending = stats.find("preparationPending");
            return pending != stats.end() && pending->second.IsHolding<bool>() &&
                   !pending->second.UncheckedGet<bool>() &&
                   Stat(stats,"displayedGeneration") >= Stat(stats,"preparationGeneration");
        }, "Progressive fixture preparation timed out");
        fixture.thread.StartRender();
        // Pause once the presentation shows 4 * (threads + 1) tiles. The CPU
        // device claims tiles in schedule order, so all but at most `threads`
        // tiles (those in flight) of the claimed prefix are done, and every
        // four consecutive schedule positions span the four quadrants: each
        // quadrant then has a displayed tile, however the threads are timed.
        const size_t enough = 4 * (size_t(std::max(1u, std::thread::hardware_concurrency())) + 1);
        auto shownTiles = [&] {
            const auto state = fixture.color.CapturePresentationState();
            if (!state.snapshot) return size_t(0);
            return size_t(std::count_if(state.snapshot->tiles.begin(), state.snapshot->tiles.end(),
                                        [](auto const &value) { return bool(value); }));
        };
        Wait([&] {
            return shownTiles() >= enough ||
                   Stat(fixture.bridge->GetStats(),"completedSamples") > 0;
        }, "No intermediate display was published");
        fixture.thread.PauseRender();
        const auto stats = fixture.bridge->GetStats();
        Require(Stat(stats,"completedSamples") == 0,
                "Intermediate presentation waited for a completed sample");
        const auto raw = fixture.color.Capture();
        const auto shown = fixture.color.CapturePresentationState();
        Require(shown.snapshot && raw.frame == shown.raw.frame &&
                    raw.pixels == shown.raw.pixels,
                "Intermediate presentation was not isolated from raw pixels");
        unsigned displayedQuadrants = 0;
        for (auto const &completed : shown.snapshot->tiles)
            if (completed)
                displayedQuadrants |= 1u << ((completed->x >= size/2) +
                                             2 * (completed->y >= size/2));
        Require(displayedQuadrants == 15,
                "Intermediate completed tiles did not cover all four screen quadrants");
        const auto tile = std::find_if(shown.snapshot->tiles.begin(),
            shown.snapshot->tiles.end(), [](auto const &value) { return bool(value); });
        Require(tile != shown.snapshot->tiles.end(), "Partial packet has no completed tiles");
        const auto held = (*tile)->rgba;
        fixture.thread.StopRender();
        fixture.thread.ResumeRender();
        Require(Stat(fixture.bridge->GetStats(),"completedSamples") == 0,
                "Canceled intermediate pass committed a partial sample");
        Require(fixture.color.Capture().pixels == raw.pixels &&
                fixture.color.CapturePresentation().pixels == raw.pixels &&
                (*tile)->rgba == held,
                "Cancellation changed raw pixels or retained presentation");
        Require(Stat(stats,"firstPassPrimaryScratchBytes") ==
                static_cast<int64_t>(size)*size*sizeof(int),
                "Prim-ID staging retained unused geometric attributes");
        // Approximate mode (the interactive default) with a half-second hold
        // (prism:preview:holdMs): after the direct-light preview the first
        // pass's tiles are held for a handover window that starts once the
        // preview is published. The preview stays
        // until the window ends or the pass does, whichever comes first.
        {
            Fixture held;
            held.scene->AddPrims({{SdfPath("/Dome"), HdPrimTypeTokens->domeLight, Dome()},
                                  {SdfPath("/Mesh"), HdPrimTypeTokens->mesh, Plane()}});
            held.color.Allocate(GfVec3i(size,size,1), HdFormatFloat32Vec4,false);
            held.prim.Allocate(GfVec3i(size,size,1), HdFormatInt32,false);
            auto heldSettings = held.bridge->GetSettings();
            heldSettings.samples = 2;
            heldSettings.device = prism::device::DevicePreference::Cpu;
            heldSettings.previewMode = decltype(heldSettings.previewMode)::Approximate;
            heldSettings.previewHoldMs = 500;
            // The pass starts right after the preview, inside the window.
            heldSettings.refinementDelayMs = 0;
            held.bridge->SetSettings(heldSettings);
            Wait([&] {
                held.bridge->Prepare(held.camera,held.bindings,tags,size,size);
                const auto heldStats = held.bridge->GetStats();
                const auto pending = heldStats.find("preparationPending");
                return pending != heldStats.end() && pending->second.IsHolding<bool>() &&
                       !pending->second.UncheckedGet<bool>() &&
                       Stat(heldStats,"displayedGeneration") >= Stat(heldStats,"preparationGeneration");
            }, "Handover fixture preparation timed out");
            auto heldTiles = [&] {
                const auto state = held.color.CapturePresentationState();
                if (!state.snapshot) return size_t(0);
                return size_t(std::count_if(state.snapshot->tiles.begin(), state.snapshot->tiles.end(),
                                            [](auto const &value) { return bool(value); }));
            };
            using Clock = std::chrono::steady_clock;
            held.thread.StartRender();
            Wait([&] { return Stat(held.bridge->GetStats(),"previewPublishes") > 0; },
                 "Approximate mode published no preview");
            const auto previewShown = Clock::now();
            const auto preview = held.color.Capture();
            // The clock is read after each capture, so a tile seen before
            // `heldUntil` was certainly shown inside the window.
            const auto heldUntil = previewShown + std::chrono::milliseconds(400);
            // Pausing the workers partway through the window keeps a pass
            // still running then from ending, so the window must release its
            // finished tiles. A pause before the pass starts would hold it at
            // its boundary with nothing to release: on a loaded machine the
            // pass can start late, so the pause waits until it is tracing.
            const auto pauseAt = previewShown + std::chrono::milliseconds(300);
            const auto tracedAtPreview = Stat(held.bridge->GetStats(),"colorTracedPixels");
            std::optional<Clock::time_point> passTracing;
            bool paused = false;
            Clock::duration released{};
            for (;;) {
                if (!passTracing && Stat(held.bridge->GetStats(),"colorTracedPixels") > tracedAtPreview)
                    passTracing = Clock::now();
                if (!paused && passTracing && Clock::now() >= pauseAt) { held.thread.PauseRender(); paused = true; }
                const size_t tilesShown = heldTiles();
                const bool replaced = held.color.Capture().pixels != preview.pixels;
                const auto now = Clock::now();
                Require(!(tilesShown > 0 && now < heldUntil),
                        "First-pass tiles replaced the preview inside the handover window");
                // Inside the window only the finished pass replaces the preview.
                if (tilesShown > 0 || replaced) { released = now - std::max(previewShown, passTracing.value_or(now)); break; }
                Require(now < previewShown + std::chrono::seconds(20),
                        "The preview was never replaced");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            // The window plus one 100 ms tile publication interval, with room
            // for a loaded machine; from the pass's start when it began late.
            Require(released < std::chrono::milliseconds(1000),
                    "First-pass tiles waited past the handover window");
            held.thread.StopRender();
            held.thread.ResumeRender();
        }
        // Changing only the color background must preserve accumulation.
        Fixture small; small.scene->AddPrims({{SdfPath("/Dome"),HdPrimTypeTokens->domeLight,Dome()}});
        auto smallSettings=small.bridge->GetSettings(); smallSettings.samples=2;
        small.bridge->SetSettings(smallSettings); small.Render();
        auto before=small.color.Capture();
        small.bindings[0].clearValue=VtValue(GfVec4f(.2f,.3f,.4f,1));
        small.Prepare();
        Require(Stat(small.bridge->GetStats(),"completedSamples")==2 &&
                small.color.Capture().pixels==before.pixels,
                "Presentation background reset traced accumulation");
        std::cout << "Progressive display isolation and cancellation tests passed\n";
        return 0;
    } catch(std::exception const &e) { std::cerr << e.what() << '\n'; return 1; }
}
