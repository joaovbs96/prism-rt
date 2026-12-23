// Which edits preview (CPU device): a single edit of material values keeps the
// image on display and refines at once; material values edited faster than the
// refinement delay (a slider drag) preview and wait for the delay as camera
// moves do, and refine once the edits stop. Dome edits (rotation, intensity,
// exposure, texture) always preview.
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialBindingSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <pxr/imaging/hd/utils.h>
#include <OpenImageIO/imagebuf.h>
#include "integration_fixture.h"

#include <filesystem>
#include <iostream>
#include <string>

namespace {
using namespace pxr;
using namespace prism::hydra;
using namespace prism::hydra::test;

const SdfPath kLook("/Look");

HdContainerDataSourceHandle Look(float tint)
{
    HdMaterialNode preview;
    preview.path = kLook.AppendChild(TfToken("Preview"));
    preview.identifier = TfToken("UsdPreviewSurface");
    preview.parameters[TfToken("diffuseColor")] = VtValue(GfVec3f(tint, .4f, .2f));
    preview.parameters[TfToken("roughness")] = VtValue(.5f);
    HdMaterialNetwork network;
    network.nodes = {preview};
    HdMaterialNetworkMap networkMap;
    networkMap.map[TfToken("surface")] = network;
    HdDataSourceBaseHandle networkDs = HdUtils::ConvertHdMaterialNetworkToHdMaterialNetworkSchema(networkMap);
    TfToken context = HdMaterialSchemaTokens->universalRenderContext;
    return HdRetainedContainerDataSource::New(HdMaterialSchemaTokens->material,
        HdMaterialSchema::BuildRetained(1, &context, &networkDs));
}

HdContainerDataSourceHandle BoundPlane()
{
    HdDataSourceBaseHandle binding = HdMaterialBindingSchema::Builder()
        .SetPath(HdRetainedTypedSampledDataSource<SdfPath>::New(kLook)).Build();
    TfToken purpose = HdMaterialBindingsSchemaTokens->allPurpose;
    return HdOverlayContainerDataSource::New(HdRetainedContainerDataSource::New(
        HdMaterialBindingsSchemaTokens->materialBindings,
        HdMaterialBindingsSchema::BuildRetained(1, &purpose, &binding)), Plane());
}

// Dome() with an exposure.
HdContainerDataSourceHandle ExposedDome(std::string const &path, float intensity, float rotation, float exposure)
{
    auto light = HdRetainedContainerDataSource::New(HdLightTokens->color,
        HdRetainedTypedSampledDataSource<GfVec3f>::New(GfVec3f(1)), HdLightTokens->intensity,
        HdRetainedTypedSampledDataSource<float>::New(intensity), HdLightTokens->exposure,
        HdRetainedTypedSampledDataSource<float>::New(exposure), HdLightTokens->textureFile,
        HdRetainedTypedSampledDataSource<SdfAssetPath>::New(SdfAssetPath(path, path)));
    GfMatrix4d matrix(1);
    matrix.SetRotate(GfRotation(GfVec3d(0, 1, 0), rotation));
    auto xform = HdXformSchema::Builder().SetMatrix(
        HdRetainedTypedSampledDataSource<GfMatrix4d>::New(matrix)).Build();
    return HdRetainedContainerDataSource::New(HdLightSchemaTokens->light, light,
        HdXformSchemaTokens->xform, xform);
}

std::string Texture(char const *name, unsigned width, float scale)
{
    const auto path = std::filesystem::temp_directory_path() / name;
    const unsigned height = width / 2;
    OIIO::ImageBuf image(OIIO::ImageSpec(int(width), int(height), 3, OIIO::TypeDesc::FLOAT));
    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < width; ++x) {
            const float color[3] = {scale * float(x) / float(width), scale * float(y) / float(height), scale * .5f};
            image.setpixel(int(x), int(y), color);
        }
    Require(image.write(path.string()), "Cannot write a dome texture");
    return path.string();
}

struct Counts {
    int64_t previews, delays;
};
Counts Read(Fixture &fixture)
{
    const auto stats = fixture.bridge->GetStats();
    return {Stat(stats, "previewPublishes"), Stat(stats, "refinementDelays")};
}

void EditLook(Fixture &fixture, float tint)
{
    fixture.scene->AddPrims({{kLook, HdPrimTypeTokens->material, Look(tint)}});
    fixture.bridge->MarkScenePathsDirty(SceneDirtyKind::Material, {kLook});
}

void RequireRefined(Fixture &fixture, char const *reason)
{
    const auto stats = fixture.bridge->GetStats();
    Require(Stat(stats, "completedSamples") == int64_t(fixture.bridge->GetSettings().samples), reason);
}

void MaterialEditChecks()
{
    Fixture fixture;
    fixture.scene->AddPrims({{SdfPath("/Dome"), HdPrimTypeTokens->domeLight, Dome()},
                             {kLook, HdPrimTypeTokens->material, Look(.6f)},
                             {SdfPath("/Mesh"), HdPrimTypeTokens->mesh, BoundPlane()}});
    auto settings = fixture.bridge->GetSettings();
    settings.samples = 8;
    // Material parameters stay arguments, so an edit of values compiles
    // nothing. (Folded parameters become arguments when a host that publishes
    // a frame edits them; this scene index publishes none.)
    settings.compileMode = prism::MaterialOptions::CompileMode::Class;
    fixture.bridge->SetSettings(settings);
    fixture.Render();
    // The longest delay: edits of this test that follow each other at once are
    // far inside it, and the pauses below far outside it.
    constexpr int delay = 2000;
    settings.refinementDelayMs = delay;
    fixture.bridge->SetSettings(settings);
    auto quiet = [] { std::this_thread::sleep_for(std::chrono::milliseconds(delay + 200)); };
    fixture.Render();

    // A single edit: the image on display stays until the refined passes.
    quiet();
    Counts before = Read(fixture);
    EditLook(fixture, .7f);
    fixture.Render();
    Counts after = Read(fixture);
    Require(after.previews == before.previews, "A single material value edit published a preview");
    Require(after.delays == before.delays, "A single material value edit waited for the refinement delay");
    RequireRefined(fixture, "A single material value edit did not refine");

    // Edits in consecutive host frames, well inside the delay (a slider drag):
    // previews, the refinement delay, then the refined render.
    before = after;
    const TfTokenVector tags{HdRenderTagTokens->geometry};
    for (float tint : {.75f, .8f, .85f}) {
        EditLook(fixture, tint);
        fixture.bridge->Prepare(fixture.camera, fixture.bindings, tags, Fixture::Size, Fixture::Size);
    }
    EditLook(fixture, .9f);
    fixture.Render();
    after = Read(fixture);
    Require(after.previews > before.previews, "Rapid material value edits published no preview");
    Require(after.delays > before.delays, "Rapid material value edits did not wait for the refinement delay");
    RequireRefined(fixture, "Rapid material value edits did not refine once they stopped");

    // Notices of one host frame are one edit, and the edits are single again
    // once they pause.
    quiet();
    before = after;
    EditLook(fixture, .5f);
    EditLook(fixture, .55f);
    fixture.Render();
    after = Read(fixture);
    Require(after.previews == before.previews, "Material value edits after a pause published a preview");
    RequireRefined(fixture, "A material value edit after a pause did not refine");
}

void DomeEditChecks()
{
    const std::string small = Texture("prism_edit_previews_small.exr", 64, 1.f);
    const std::string large = Texture("prism_edit_previews_large.exr", 4096, 2.f);
    Fixture fixture;
    fixture.scene->AddPrims({{SdfPath("/Dome"), HdPrimTypeTokens->domeLight, ExposedDome(small, 1, 0, 0)},
                             {SdfPath("/Mesh"), HdPrimTypeTokens->mesh, Plane()}});
    auto settings = fixture.bridge->GetSettings();
    settings.samples = 4;
    fixture.bridge->SetSettings(settings);
    fixture.Render();
    struct Step {
        char const *what;
        std::string texture;
        float intensity, rotation, exposure;
    };
    const Step steps[] = {{"rotation", small, 1, 90, 0},
                          {"intensity", small, 2, 90, 0},
                          {"exposure", small, 2, 90, 1},
                          {"texture", large, 2, 90, 1},
                          {"rotation after the texture", large, 2, 180, 1}};
    for (Step const &step : steps) {
        const Counts before = Read(fixture);
        fixture.scene->AddPrims({{SdfPath("/Dome"), HdPrimTypeTokens->domeLight,
                                  ExposedDome(step.texture, step.intensity, step.rotation, step.exposure)}});
        fixture.bridge->MarkSceneDirty(SceneDirtyKind::Environment, SdfPath("/Dome"));
        fixture.Render();
        const auto stats = fixture.bridge->GetStats();
        Require(Stat(stats, "previewPublishes") > before.previews,
                (std::string("A dome ") + step.what + " edit published no preview").c_str());
        auto number = [&](char const *name) {
            auto it = stats.find(name);
            return it != stats.end() && it->second.IsHolding<double>() ? it->second.UncheckedGet<double>() : -1.0;
        };
        std::cout << "dome " << step.what << ": snapshot build " << number("snapshotBuildSeconds")
                  << " s, device preparation " << number("devicePreparationSeconds") << " s, preview "
                  << number("previewMilliseconds") << " ms\n";
    }
    std::error_code ignored;
    std::filesystem::remove(small, ignored);
    std::filesystem::remove(large, ignored);
}
} // namespace

int RunEditPreviewTests()
{
    try {
        MaterialEditChecks();
        DomeEditChecks();
        std::cout << "Edit preview tests passed\n";
        return 0;
    } catch (std::exception const &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
