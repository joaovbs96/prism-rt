// Lights, settings and render tags that change while the first scene is
// captured or built (CPU device): the image that settles is the one of a
// session that had the change from the start, and a light alone keeps neither
// the capture nor the build from finishing.
#include "integration_fixture.h"
#include "job_hold.h"

#include <pxr/imaging/hd/basisCurvesSchema.h>
#include <pxr/imaging/hd/basisCurvesTopologySchema.h>
#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <pxr/imaging/hd/purposeSchema.h>

#include <atomic>
#include <functional>
#include <iostream>

namespace {

using namespace prism::hydra;
using namespace prism::hydra::test;
using namespace pxr;

HdContainerDataSourceHandle Primvar(TfToken const& name, HdSampledDataSourceHandle const& value,
                                    TfToken const& interpolation)
{
    auto primvar = HdPrimvarSchema::Builder()
                       .SetPrimvarValue(value)
                       .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(interpolation))
                       .Build();
    return HdRetainedContainerDataSource::New(HdPrimvarsSchemaTokens->primvars,
                                              HdRetainedContainerDataSource::New(name, primvar));
}

// Takes longer to read than the first step of a capture lasts.
class SlowPoints final : public HdTypedSampledDataSource<VtVec3fArray> {
public:
    HD_DECLARE_DATASOURCE(SlowPoints);
    VtValue GetValue(Time time) override { return VtValue(GetTypedValue(time)); }
    VtVec3fArray GetTypedValue(Time) override
    {
        ++reads;
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        return {{-.6f, -.6f, 0}, {.6f, -.6f, 0}, {.6f, .6f, 0}, {-.6f, .6f, 0}};
    }
    bool GetContributingSampleTimesForInterval(Time, Time, std::vector<Time>*) override { return false; }
    std::atomic<int> reads{0};

private:
    SlowPoints() = default;
};

// A line without widths, which a setting gives it.
HdContainerDataSourceHandle Line()
{
    auto topology = HdBasisCurvesTopologySchema::Builder()
                        .SetCurveVertexCounts(HdRetainedTypedSampledDataSource<VtIntArray>::New({2}))
                        .SetType(HdRetainedTypedSampledDataSource<TfToken>::New(HdTokens->linear))
                        .SetWrap(HdRetainedTypedSampledDataSource<TfToken>::New(HdTokens->nonperiodic))
                        .Build();
    return HdOverlayContainerDataSource::New(
        Primvar(HdPrimvarsSchemaTokens->points,
                HdRetainedTypedSampledDataSource<VtVec3fArray>::New({{0, -1, 0}, {0, 1, 0}}), HdPrimvarSchemaTokens->vertex),
        HdRetainedContainerDataSource::New(HdBasisCurvesSchemaTokens->basisCurves,
                                           HdBasisCurvesSchema::Builder().SetTopology(topology).Build()));
}

// The line, a plane, one of the proxy purpose beside it, and a dome. JobHold
// stops the build of this scene.
void AddScene(Fixture& fixture)
{
    auto purpose = HdRetainedContainerDataSource::New(
        HdPurposeSchemaTokens->purpose,
        HdPurposeSchema::Builder().SetPurpose(HdRetainedTypedSampledDataSource<TfToken>::New(HdRenderTagTokens->proxy)).Build());
    fixture.scene->AddPrims(
        {{SdfPath("/Curves"), TfToken("nurbsCurves"), HdRetainedContainerDataSource::New()},
         {SdfPath("/Dome"), HdPrimTypeTokens->domeLight, Dome()},
         {SdfPath("/Line"), HdPrimTypeTokens->basisCurves, Line()},
         {SdfPath("/Plane"), HdPrimTypeTokens->mesh, Plane(-.7f)},
         {SdfPath("/Proxy"), HdPrimTypeTokens->mesh, HdOverlayContainerDataSource::New(purpose, Plane(.7f))}});
}

void Prepare(Fixture& fixture)
{
    fixture.bridge->Prepare(fixture.camera, fixture.bindings, fixture.tags, Fixture::Size, Fixture::Size);
}

std::vector<float> Image(Fixture& fixture)
{
    fixture.Render();
    return Read<float>(fixture.color);
}

using Change = std::function<void(Fixture&)>;

// The image of a session that had the change from the start.
std::vector<float> Fresh(Change const& addScene, Change const& change)
{
    Fixture fixture;
    addScene(fixture);
    change(fixture);
    return Image(fixture);
}

void EditDome(Fixture& fixture)
{
    fixture.scene->AddPrims({{SdfPath("/Dome"), HdPrimTypeTokens->domeLight, Dome({}, 2)}});
    fixture.bridge->MarkSceneDirty(SceneDirtyKind::Environment, SdfPath("/Dome"));
}

void ShowProxies(Fixture& fixture) { fixture.tags.push_back(HdRenderTagTokens->proxy); }

void LightAfterTag(Fixture& fixture)
{
    ShowProxies(fixture);
    Prepare(fixture);
    EditDome(fixture);
}

void WidenLine(Fixture& fixture)
{
    RenderSettings settings = fixture.bridge->GetSettings();
    settings.defaultCurveWidth = .3;
    fixture.bridge->SetSettings(settings);
}

void SetUpAxis(Fixture& fixture)
{
    RenderSettings settings = fixture.bridge->GetSettings();
    settings.backdropUpAxis = prism::UpAxis::Z;
    fixture.bridge->SetSettings(settings);
}

void TestDuringCapture(std::string const& name, Change const& change)
{
    // The mesh ends the step that reads it, after the dome: what is below it
    // waits for the next one.
    auto points = SlowPoints::New();
    auto addScene = [&](Fixture& fixture) {
        AddScene(fixture);
        fixture.scene->AddPrims(
            {{SdfPath("/Slow"), HdPrimTypeTokens->mesh,
              HdOverlayContainerDataSource::New(Primvar(HdPrimvarsSchemaTokens->points, points, HdPrimvarSchemaTokens->vertex),
                                                Plane())},
             {SdfPath("/Slow/Below"), HdPrimTypeTokens->mesh, Plane(.2f)}});
    };
    const std::vector<float> expected = Fresh(addScene, change);
    const int once = points->reads.exchange(0);
    Fixture fixture;
    addScene(fixture);
    Wait([&] { Prepare(fixture); return points->reads > 0; }, "The first capture did not start");
    Require(Stat(fixture.bridge->GetStats(), "captureQueueRemaining") > 0, "The first capture ended too early");
    change(fixture);
    Require(Image(fixture) == expected, (name + " during the first capture is lost").c_str());
    Require(points->reads == once, (name + " restarts the first capture").c_str());
}

void TestDuringBuild(std::string const& name, Change const& change, int64_t discardedBuilds, bool visible = true)
{
    const std::vector<float> expected = Fresh(AddScene, change);
    Require((expected != Fresh(AddScene, [](Fixture&) {})) == visible,
            (name + (visible ? " does not change the image" : " changes the image")).c_str());
    JobHold hold(1);
    Fixture fixture;
    AddScene(fixture);
    Wait([&] { Prepare(fixture); return hold.Holding(); }, "The first build was not held");
    change(fixture);
    Prepare(fixture);
    Require(hold.Release(), "The first build did not wait");
    Require(Image(fixture) == expected, (name + " during the first build is lost").c_str());
    Require(Stat(fixture.bridge->GetStats(), "discardedSnapshotBuilds") == discardedBuilds,
            (name + " discards the wrong number of builds").c_str());
}

} // namespace

int RunFirstSceneEditTests()
{
    try {
        TestDuringCapture("A light", EditDome);
        TestDuringCapture("A setting", WidenLine);
        TestDuringCapture("A render tag", ShowProxies);
        TestDuringBuild("A light", EditDome, 0);
        TestDuringBuild("A setting", WidenLine, 1);
        TestDuringBuild("A render tag", ShowProxies, 1);
        TestDuringBuild("A light after a render tag", LightAfterTag, 1);
        TestDuringBuild("The up axis of no backdrop", SetUpAxis, 0, false);
    } catch (std::exception const& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
