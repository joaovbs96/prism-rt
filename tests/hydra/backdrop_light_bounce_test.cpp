// prism:geometry:backdropLightBounce in a live view (CPU device): it applies
// without converting the scene again, gives the image of a fresh render with
// it, and set back gives the first image again.
#include "hydra/backdrop_scene_index.h"
#include "integration_fixture.h"

#include <pxr/imaging/hd/overlayContainerDataSource.h>

#include <algorithm>
#include <iostream>
#include <vector>

namespace {

using namespace prism::hydra;
using namespace prism::hydra::test;
using namespace pxr;

// Plane() in a colour, placed by a matrix.
HdContainerDataSourceHandle ColoredPlane(GfVec3f const& color, GfMatrix4d const& matrix)
{
    auto displayColor = HdPrimvarSchema::Builder()
                            .SetPrimvarValue(HdRetainedTypedSampledDataSource<VtVec3fArray>::New({color}))
                            .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->constant))
                            .Build();
    return HdOverlayContainerDataSource::New(
        HdRetainedContainerDataSource::New(
            HdPrimvarsSchemaTokens->primvars,
            HdRetainedContainerDataSource::New(TfToken("displayColor"), displayColor),
            HdXformSchemaTokens->xform,
            HdXformSchema::Builder().SetMatrix(HdRetainedTypedSampledDataSource<GfMatrix4d>::New(matrix)).Build()),
        Plane());
}

// The backdrop facing the camera, and a red wall standing on it at its right.
void Populate(Fixture& fixture, prism::BackdropLightBounce bounce)
{
    GfMatrix4d wall(1);
    wall.SetRotate(GfRotation(GfVec3d(0, 1, 0), -90));
    wall.SetTranslateOnly(GfVec3d(0.4, 0, 0.65));
    fixture.scene->AddPrims({{PrismBackdropSceneIndex::RootPath().AppendChild(TfToken("Backdrop")),
                              HdPrimTypeTokens->mesh, Plane()},
                             {SdfPath("/Wall"), HdPrimTypeTokens->mesh, ColoredPlane(GfVec3f(0.9f, 0.05f, 0.05f), wall)},
                             {SdfPath("/Dome"), HdPrimTypeTokens->domeLight, Dome()}});
    auto settings = fixture.bridge->GetSettings();
    settings.backdropLightBounce = bounce;
    fixture.bridge->SetSettings(settings);
}

// The largest red over green of the backdrop's pixels left of the wall.
float Redness(std::vector<float> const& rgba)
{
    float most = 0.0f;
    for (unsigned y = Fixture::Size / 3; y < 2 * Fixture::Size / 3; ++y)
        for (unsigned x = Fixture::Size / 3; x < Fixture::Size / 2; ++x) {
            float const* pixel = &rgba[(size_t(y) * Fixture::Size + x) * 4];
            most = std::max(most, pixel[0] / pixel[1]);
        }
    return most;
}

} // namespace

int RunBackdropLightBounceTests()
{
    try {
        std::vector<float> fresh;
        {
            Fixture fixture;
            Populate(fixture, prism::BackdropLightBounce::Neutral);
            fixture.Render();
            fresh = Read<float>(fixture.color);
        }
        Fixture fixture;
        Populate(fixture, prism::BackdropLightBounce::Color);
        fixture.Render();
        const auto color = Read<float>(fixture.color);
        Require(Redness(color) > 1.05f, "The red wall does not colour the backdrop");
        const auto builds = [&] {
            auto const stats = fixture.bridge->GetStats();
            return Stat(stats, "snapshotBuilds") + Stat(stats, "conservativeRebuilds");
        };
        const int64_t before = builds();
        auto settings = fixture.bridge->GetSettings();
        settings.backdropLightBounce = prism::BackdropLightBounce::Neutral;
        fixture.bridge->SetSettings(settings);
        fixture.Render();
        const auto neutral = Read<float>(fixture.color);
        Require(Redness(neutral) < 1.005f, "The backdrop still takes the wall's colour");
        Require(neutral == fresh, "The setting changed live differs from a fresh render with it");
        settings.backdropLightBounce = prism::BackdropLightBounce::Color;
        fixture.bridge->SetSettings(settings);
        fixture.Render();
        Require(Read<float>(fixture.color) == color, "The setting set back differs from the first render");
        Require(builds() == before, "The setting converted the scene again");
        std::cout << "Backdrop light bounce tests passed\n";
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
