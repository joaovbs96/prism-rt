// primvars:prism:shadowCatcher in a live view (CPU device): the primvar set,
// cleared and set per instance gives the image of a fresh render each time,
// and a studio backdrop leaves the shadow catchers out.
#include "hydra/backdrop_scene_index.h"
#include "integration_fixture.h"

#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/overlayContainerDataSource.h>

#include <iostream>
#include <optional>
#include <vector>

namespace {

using namespace prism::hydra;
using namespace prism::hydra::test;
using namespace pxr;

const TfToken kCatcher("prism:shadowCatcher");

// A constant or inherited bool, as UsdImaging delivers the primvar.
HdContainerDataSourceHandle Marked(HdContainerDataSourceHandle const& prim, std::optional<bool> catcher)
{
    if (!catcher) return prim;
    auto primvar = HdPrimvarSchema::Builder()
                       .SetPrimvarValue(HdRetainedTypedSampledDataSource<bool>::New(*catcher))
                       .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->constant))
                       .Build();
    return HdOverlayContainerDataSource::New(
        HdRetainedContainerDataSource::New(HdPrimvarsSchemaTokens->primvars,
                                           HdRetainedContainerDataSource::New(kCatcher, primvar)),
        prim);
}

HdContainerDataSourceHandle Placed(double scale, GfVec3d const& position)
{
    GfMatrix4d matrix(1);
    matrix.SetScale(scale);
    matrix.SetTranslateOnly(position);
    return HdOverlayContainerDataSource::New(
        HdRetainedContainerDataSource::New(
            HdXformSchemaTokens->xform,
            HdXformSchema::Builder().SetMatrix(HdRetainedTypedSampledDataSource<GfMatrix4d>::New(matrix)).Build()),
        Plane());
}

// Two instances of /Proto beside each other, with a value of the primvar each,
// or the first one for both.
HdContainerDataSourceHandle Instances(VtBoolArray const& catchers, bool constant = false)
{
    HdDataSourceBaseHandle arrays[] = {HdRetainedTypedSampledDataSource<VtIntArray>::New({0, 1})};
    auto topology = HdInstancerTopologySchema::Builder()
                        .SetPrototypes(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New({SdfPath("/Proto")}))
                        .SetInstanceIndices(HdRetainedSmallVectorDataSource::New(1, arrays))
                        .Build();
    auto primvar = [](HdSampledDataSourceHandle const& values, TfToken const& interpolation) {
        return HdPrimvarSchema::Builder()
            .SetPrimvarValue(values)
            .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(interpolation))
            .Build();
    };
    const auto marked =
        constant ? primvar(HdRetainedTypedSampledDataSource<bool>::New(catchers[0]), HdPrimvarSchemaTokens->constant)
                 : primvar(HdRetainedTypedSampledDataSource<VtBoolArray>::New(catchers), HdPrimvarSchemaTokens->instance);
    return HdRetainedContainerDataSource::New(
        HdInstancerTopologySchemaTokens->instancerTopology, topology, HdPrimvarsSchemaTokens->primvars,
        HdRetainedContainerDataSource::New(
            HdInstancerTokens->instanceTranslations,
            primvar(HdRetainedTypedSampledDataSource<VtVec3fArray>::New({{-0.6f, 0, 0}, {0.6f, 0, 0}}),
                    HdPrimvarSchemaTokens->instance),
            kCatcher, marked));
}

HdContainerDataSourceHandle InstancedPlane()
{
    auto by = HdInstancedBySchema::Builder()
                  .SetPaths(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New({SdfPath("/Instancer")}))
                  .Build();
    return HdOverlayContainerDataSource::New(Plane(),
                                             HdRetainedContainerDataSource::New(HdInstancedBySchemaTokens->instancedBy, by));
}

// A plane facing the camera, a smaller one before it at the left, and a sun
// from the left that throws its shadow on the middle of the first.
void AddFloor(Fixture& fixture, std::optional<bool> catcher)
{
    fixture.scene->AddPrims({{SdfPath("/Floor"), HdPrimTypeTokens->mesh, Marked(Plane(), catcher)},
                             {SdfPath("/Object"), HdPrimTypeTokens->mesh, Placed(0.4, {-0.35, 0, 0.5})},
                             {SdfPath("/Sun"), HdPrimTypeTokens->distantLight, Dome({}, 3, -45)}});
}

std::vector<float> Image(Fixture& fixture)
{
    fixture.Render();
    return Read<float>(fixture.color);
}

float const* Pixel(std::vector<float> const& rgba, unsigned x, unsigned y = Fixture::Size / 2)
{
    return &rgba[(size_t(y) * Fixture::Size + x) * 4];
}

std::vector<float> Fresh(std::optional<bool> catcher)
{
    Fixture fixture;
    AddFloor(fixture, catcher);
    return Image(fixture);
}

void TestPrimvarEdits()
{
    const auto floor = Fresh({}), caught = Fresh(true);
    Require(Fresh(false) == floor, "A shadow catcher primvar of false changes the image");
    // The shadow at the centre, the lit floor at its right, the object at its left.
    Require(Pixel(caught, 18)[0] == 0 && Pixel(caught, 18)[3] > 0.99f, "No shadow in alpha");
    Require(Pixel(caught, 23)[0] == 0 && Pixel(caught, 23)[3] == 0, "The lit part of a shadow catcher shows");
    Require(Pixel(caught, 10)[0] == Pixel(floor, 10)[0] && Pixel(caught, 10)[3] == 1, "The object changed");
    Fixture fixture;
    AddFloor(fixture, {});
    Require(Image(fixture) == floor, "Two fresh renders differ");
    for (std::optional<bool> catcher : {std::optional(true), std::optional(false), std::optional(true),
                                        std::optional<bool>()}) {
        fixture.scene->AddPrims({{SdfPath("/Floor"), HdPrimTypeTokens->mesh, Marked(Plane(), catcher)}});
        fixture.bridge->MarkSceneDirty(SceneDirtyKind::Prototype, SdfPath("/Floor"));
        Require(Image(fixture) == (catcher.value_or(false) ? caught : floor),
                "An edit of the shadow catcher primvar differs from a fresh render");
    }
    // An edit of unknown prims finds a new catcher too.
    fixture.scene->AddPrims({{SdfPath("/Floor"), HdPrimTypeTokens->mesh, Marked(Plane(), true)}});
    fixture.bridge->MarkSceneDirty(SceneDirtyKind::Prototype);
    Require(Image(fixture) == caught, "An edit without a path misses the shadow catcher primvar");
    // Moved, the object casts its shadow elsewhere on the catcher.
    fixture.scene->AddPrims({{SdfPath("/Object"), HdPrimTypeTokens->mesh, Placed(0.4, {-5, 0, 0.5})}});
    fixture.bridge->MarkSceneDirty(SceneDirtyKind::Placement, SdfPath("/Object"));
    for (float value : Image(fixture)) Require(value == 0, "A shadow catcher without a shadow shows");
}

void TestInstances()
{
    auto render = [](Fixture& fixture, VtBoolArray const& catchers) {
        fixture.scene->AddPrims({{SdfPath("/Instancer"), HdPrimTypeTokens->instancer, Instances(catchers)}});
        fixture.bridge->MarkSceneDirty(SceneDirtyKind::Placement, SdfPath("/Instancer"));
        return Image(fixture);
    };
    Fixture fixture;
    fixture.scene->AddPrims({{SdfPath("/Proto"), HdPrimTypeTokens->mesh, InstancedPlane()},
                             {SdfPath("/Sun"), HdPrimTypeTokens->distantLight, Dome({}, 3)}});
    for (VtBoolArray const& catchers : {VtBoolArray{false, false}, VtBoolArray{true, false}, VtBoolArray{false, true}}) {
        const auto image = render(fixture, catchers);
        Require((Pixel(image, 9)[3] == 0) == catchers.AsConst()[0] && (Pixel(image, 23)[3] == 0) == catchers.AsConst()[1],
                "The primvar per instance marks other instances");
    }
}

// A prototype's own `false` holds over its instancer's values until it is
// cleared, which edits the prototype alone.
void TestClearedOverride()
{
    for (const bool constant : {true, false}) {
        auto start = [&](Fixture& fixture, std::optional<bool> own) {
            fixture.scene->AddPrims(
                {{SdfPath("/Proto"), HdPrimTypeTokens->mesh, Marked(InstancedPlane(), own)},
                 {SdfPath("/Instancer"), HdPrimTypeTokens->instancer, Instances({true, false}, constant)},
                 {SdfPath("/Sun"), HdPrimTypeTokens->distantLight, Dome({}, 3)}});
        };
        Fixture live;
        start(live, false);
        const auto plain = Image(live);
        Require(Pixel(plain, 9)[3] == 1 && Pixel(plain, 23)[3] == 1, "A prototype's own false does not hold");
        for (std::optional<bool> own : {std::optional<bool>(), std::optional(false), std::optional<bool>()}) {
            live.scene->AddPrims({{SdfPath("/Proto"), HdPrimTypeTokens->mesh, Marked(InstancedPlane(), own)}});
            live.bridge->MarkSceneDirty(SceneDirtyKind::Prototype, SdfPath("/Proto"));
            Fixture fresh;
            start(fresh, own);
            Require(Image(live) == Image(fresh), "A cleared or set override differs from a fresh render");
        }
        Require(Pixel(Image(live), 9)[3] == 0, "The instancer's value does not return");
    }
}

void TestBackdrop()
{
    // The catcher is wider than the object: with it, the backdrop's bounds
    // and so its image would differ.
    auto image = [](bool withFloor) {
        Fixture fixture;
        fixture.scene->AddPrims({{SdfPath("/Object"), HdPrimTypeTokens->mesh, Placed(0.4, {0, 0, 0.5})}});
        if (withFloor)
            fixture.scene->AddPrims({{SdfPath("/Floor"), HdPrimTypeTokens->mesh, Marked(Plane(), true)}});
        auto settings = fixture.bridge->GetSettings();
        settings.backdrop = prism::BackdropStyle::Light;
        auto const filter = PrismBackdropSceneIndex::New(fixture.scene);
        filter->SetBackdrop(settings.backdrop, settings.backdropUpAxis);
        fixture.bridge = std::make_unique<SceneBridge>(filter, &fixture.thread);
        fixture.bridge->SetSettings(settings);
        return Image(fixture);
    };
    Require(image(true) == image(false), "A shadow catcher shows on, or changes, the backdrop");
}

} // namespace

int RunShadowCatcherEditTests()
{
    try {
        TestPrimvarEdits();
        TestInstances();
        TestClearedOverride();
        TestBackdrop();
        std::cout << "Shadow catcher edit tests passed\n";
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
