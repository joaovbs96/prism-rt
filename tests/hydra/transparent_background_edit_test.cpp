// Glass before a dome hidden live (CPU device): the image of a fresh render, without converting
// the scene again, and back. An output without alpha and the denoised preview.
#include "integration_fixture.h"
#include "device/denoiser.h"

#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialBindingSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <pxr/imaging/hd/utils.h>

#include <cmath>
#include <cstring>
#include <iostream>
#include <vector>

namespace {

using namespace prism::hydra;
using namespace prism::hydra::test;
using namespace pxr;

const SdfPath kGlass("/Glass");

void HideDome(Fixture& fixture, bool hidden)
{
    auto settings = fixture.bridge->GetSettings();
    settings.domeLightCameraVisibility = !hidden;
    fixture.bridge->SetSettings(settings);
}

// A pane, half of it diffuse and half coloured glass.
HdContainerDataSourceHandle Glass()
{
    HdMaterialNode surface;
    surface.path = kGlass.AppendChild(TfToken("Surface"));
    surface.identifier = TfToken("ND_open_pbr_surface_surfaceshader");
    surface.parameters[TfToken("transmission_weight")] = VtValue(0.5f);
    surface.parameters[TfToken("transmission_color")] = VtValue(GfVec3f(0.9f, 0.5f, 0.3f));
    surface.parameters[TfToken("specular_roughness")] = VtValue(0.0f);
    surface.parameters[TfToken("geometry_thin_walled")] = VtValue(true);
    HdMaterialNetworkMap networkMap;
    networkMap.map[TfToken("surface")].nodes = {surface};
    HdDataSourceBaseHandle const network = HdUtils::ConvertHdMaterialNetworkToHdMaterialNetworkSchema(networkMap);
    TfToken context("mtlx");
    return HdRetainedContainerDataSource::New(HdMaterialSchemaTokens->material,
                                              HdMaterialSchema::BuildRetained(1, &context, &network));
}

void Populate(Fixture& fixture)
{
    HdDataSourceBaseHandle const binding =
        HdMaterialBindingSchema::Builder().SetPath(HdRetainedTypedSampledDataSource<SdfPath>::New(kGlass)).Build();
    TfToken purpose = HdMaterialBindingsSchemaTokens->allPurpose;
    auto const plane = HdOverlayContainerDataSource::New(
        HdRetainedContainerDataSource::New(HdMaterialBindingsSchemaTokens->materialBindings,
                                           HdMaterialBindingsSchema::BuildRetained(1, &purpose, &binding)),
        Plane());
    fixture.scene->AddPrims({{kGlass, HdPrimTypeTokens->material, Glass()},
                             {SdfPath("/Plane"), HdPrimTypeTokens->mesh, plane},
                             {SdfPath("/Dome"), HdPrimTypeTokens->domeLight, Dome()}});
}

// The spread of the alpha in the middle of the pane's preview.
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
    Require(mean > 0.1f && mean < 0.9f, "The preview does not see through the pane");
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
            HideDome(fixture, true);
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
        HideDome(fixture, true);
        fixture.Render();
        const auto transparent = Read<float>(fixture.color);
        // The corner is background, the centre the pane.
        const size_t centre = (size_t(Fixture::Size) * (Fixture::Size / 2) + Fixture::Size / 2) * 4;
        Require(opaque[3] == 1.0f && opaque[0] > 0.0f, "The dome is not the background");
        for (int c = 0; c < 4; ++c) Require(transparent[c] == 0.0f, "The background is not empty");
        // The dome is white: over white the pane is the first image's.
        const float alpha = transparent[centre + 3];
        Require(alpha > 0.4f && alpha < 0.95f && opaque[centre + 3] == 1.0f, "The background is not seen through the pane");
        for (int c = 0; c < 3; ++c)
            Require(std::abs(transparent[centre + c] + 1.0f - alpha - opaque[centre + c]) < 1e-3f,
                    "The pane over white differs from the first render");
        Require(transparent == fresh, "The dome hidden live differs from a fresh render");
        {
            // Without an alpha in the output only the dome disappears.
            Fixture rgb;
            Populate(rgb);
            HideDome(rgb, true);
            rgb.color.Allocate(GfVec3i(Fixture::Size, Fixture::Size, 1), HdFormatFloat32Vec3, false);
            rgb.Render();
            const auto image = Read<float>(rgb.color);
            for (int c = 0; c < 3; ++c)
                Require(image[c] == 0.0f && image[centre / 4 * 3 + c] == opaque[centre + c],
                        "The glass is see-through in an output without an alpha");
        }
        HideDome(fixture, false);
        fixture.Render();
        Require(Read<float>(fixture.color) == opaque, "The dome shown again differs from the first render");
        Require(builds() == before, "The dome's visibility converted the scene again");
        if (prism::device::DenoisingAvailable()) {
            Fixture pane;
            Populate(pane);
            HideDome(pane, true);
            const float raw = PreviewSpread(pane, false), clean = PreviewSpread(pane, true);
            Require(clean < 0.6f * raw, "The denoised preview's alpha is as noisy as the raw one's");

            // Other denoise settings denoise a finished image again, without another sample.
            const auto denoised = [](Fixture& target, bool prefilter) {
                auto settings = target.bridge->GetSettings();
                settings.denoise = true;
                settings.denoiseSettings.prefilter = prefilter;
                target.bridge->SetSettings(settings);
                target.Render();
                // As a host reads it: Read() returns the raw colour.
                std::vector<float> image(size_t(Fixture::Size) * Fixture::Size * 4);
                std::memcpy(image.data(), target.color.Map(), image.size() * sizeof(float));
                target.color.Unmap();
                return image;
            };
            Fixture live, once;
            Populate(live);
            HideDome(live, true);
            Populate(once);
            HideDome(once, true);
            const auto first = denoised(live, true);
            const int64_t traced = Stat(live.bridge->GetStats(), "colorTracedPixels");
            const auto again = denoised(live, false), want = denoised(once, false);
            Require(Stat(live.bridge->GetStats(), "colorTracedPixels") == traced, "The image was traced again");
            Require(first != again, "The denoise settings change nothing");
            Require(again == want, "A finished image denoised again differs from a fresh one");
        }
        std::cout << "Transparent background edit tests passed\n";
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
