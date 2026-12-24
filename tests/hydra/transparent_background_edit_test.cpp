// prism:paths:transparentBackground in a live view (CPU device): it applies
// without converting the scene again, gives the image of a fresh render with
// it, and set back gives the first image again. A denoised preview cleans the
// alpha too.
#include "integration_fixture.h"
#include "device/denoiser.h"

#include <cmath>
#include <iostream>
#include <vector>

namespace {

using namespace prism::hydra;
using namespace prism::hydra::test;
using namespace pxr;

void Set(Fixture& fixture, bool transparent)
{
    auto settings = fixture.bridge->GetSettings();
    settings.transparentBackground = transparent;
    settings.domeLightCameraVisibility = !transparent;
    fixture.bridge->SetSettings(settings);
}

void Populate(Fixture& fixture, float opacity = 1.0f)
{
    fixture.scene->AddPrims({{SdfPath("/Plane"), HdPrimTypeTokens->mesh, Plane(0.0f, opacity)},
                             {SdfPath("/Dome"), HdPrimTypeTokens->domeLight, Dome()}});
}

// The spread of the alpha in the middle of a half transparent plane's preview.
float PreviewSpread(Fixture& fixture, bool denoise)
{
    auto settings = fixture.bridge->GetSettings();
    // Only a direct preview is denoised.
    settings.previewMode = std::decay_t<decltype(settings)>::PreviewMode::Direct;
    settings.previewDenoise = denoise;
    fixture.bridge->SetSettings(settings);
    fixture.Preview();
    const auto stats = fixture.bridge->GetStats();
    const auto denoised = stats.find("previewDenoised");
    Require(denoised != stats.end() && denoised->second == VtValue(denoise),
            "The preview is not denoised as set");
    const auto image = Read<float>(fixture.color);
    float sum = 0.0f, squares = 0.0f;
    int count = 0;
    for (int y = Fixture::Size * 3 / 8; y < Fixture::Size * 5 / 8; ++y)
        for (int x = Fixture::Size * 3 / 8; x < Fixture::Size * 5 / 8; ++x, ++count) {
            const float alpha = image[(size_t(y) * Fixture::Size + x) * 4 + 3];
            sum += alpha;
            squares += alpha * alpha;
        }
    const float mean = sum / float(count);
    Require(mean > 0.1f && mean < 0.9f, "The half transparent plane is not in the preview");
    return std::sqrt(std::max(squares / float(count) - mean * mean, 0.0f));
}

} // namespace

int RunTransparentBackgroundEditTests()
{
    try {
        std::vector<float> fresh;
        {
            Fixture fixture;
            Populate(fixture);
            Set(fixture, true);
            fixture.Render();
            fresh = Read<float>(fixture.color);
        }
        Fixture fixture;
        Populate(fixture);
        fixture.Render();
        const auto opaque = Read<float>(fixture.color);
        const auto builds = [&] {
            auto const stats = fixture.bridge->GetStats();
            return Stat(stats, "snapshotBuilds") + Stat(stats, "conservativeRebuilds");
        };
        const int64_t before = builds();
        Set(fixture, true);
        fixture.Render();
        const auto transparent = Read<float>(fixture.color);
        // The corner is background, the centre the plane.
        const size_t centre = (size_t(Fixture::Size) * (Fixture::Size / 2) + Fixture::Size / 2) * 4;
        Require(opaque[3] == 1.0f && opaque[0] > 0.0f, "The dome is not the background");
        for (int c = 0; c < 4; ++c) Require(transparent[c] == 0.0f, "The background is not empty");
        for (int c = 0; c < 4; ++c)
            Require(transparent[centre + c] == opaque[centre + c], "The plane changes with its background");
        Require(transparent == fresh, "The setting changed live differs from a fresh render with it");
        Set(fixture, false);
        fixture.Render();
        Require(Read<float>(fixture.color) == opaque, "The setting set back differs from the first render");
        Require(builds() == before, "The setting converted the scene again");
        if (prism::device::DenoisingAvailable()) {
            Fixture half;
            Populate(half, 0.5f);
            Set(half, true);
            const float raw = PreviewSpread(half, false), clean = PreviewSpread(half, true);
            Require(clean < 0.6f * raw, "The denoised preview's alpha is as noisy as the raw one's");
        }
        std::cout << "Transparent background edit tests passed\n";
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
