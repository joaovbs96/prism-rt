// prism:paths:transparentBackground in a live view (CPU device): it applies
// without converting the scene again, gives the image of a fresh render with
// it, and set back gives the first image again.
#include "integration_fixture.h"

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

void Populate(Fixture& fixture)
{
    fixture.scene->AddPrims({{SdfPath("/Plane"), HdPrimTypeTokens->mesh, Plane()},
                             {SdfPath("/Dome"), HdPrimTypeTokens->domeLight, Dome()}});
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
        std::cout << "Transparent background edit tests passed\n";
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
