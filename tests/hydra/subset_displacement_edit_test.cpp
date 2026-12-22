// Displacement by a geometry subset's material: a mesh whose subset or points are edited
// converts as a fresh load of the edited scene does (vertex counts and images, bit for bit).
#include <pxr/imaging/hd/geomSubsetSchema.h>
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialBindingSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <pxr/imaging/hd/utils.h>
#include "integration_fixture.h"

#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pxr;
using namespace prism::hydra;
using namespace prism::hydra::test;

using Entry = HdRetainedSceneIndex::AddedPrimEntry;

HdContainerDataSourceHandle BoundTo(SdfPath const &material, HdContainerDataSourceHandle const &prim)
{
    HdDataSourceBaseHandle binding = HdMaterialBindingSchema::Builder()
        .SetPath(HdRetainedTypedSampledDataSource<SdfPath>::New(material)).Build();
    TfToken purpose = HdMaterialBindingsSchemaTokens->allPurpose;
    return HdOverlayContainerDataSource::New(HdRetainedContainerDataSource::New(
        HdMaterialBindingsSchemaTokens->materialBindings,
        HdMaterialBindingsSchema::BuildRetained(1, &purpose, &binding)), prim);
}

// Four quads around the origin; `bend` moves their middle point.
HdContainerDataSourceHandle Panel(float bend)
{
    VtVec3fArray points;
    for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i)
            points.push_back(GfVec3f(.6f * float(i - 1), .6f * float(j - 1), i == 1 && j == 1 ? bend : 0.f));
    auto pointsPv = HdPrimvarSchema::Builder().SetPrimvarValue(
        HdRetainedTypedSampledDataSource<VtVec3fArray>::New(points)).SetInterpolation(
        HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->vertex)).Build();
    auto topology = HdMeshTopologySchema::Builder()
        .SetFaceVertexCounts(HdRetainedTypedSampledDataSource<VtIntArray>::New({4, 4, 4, 4}))
        .SetFaceVertexIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(
            {0, 1, 4, 3, 1, 2, 5, 4, 3, 4, 7, 6, 4, 5, 8, 7})).Build();
    auto xform = HdXformSchema::Builder().SetMatrix(
        HdRetainedTypedSampledDataSource<GfMatrix4d>::New(GfMatrix4d(1))).Build();
    return BoundTo(SdfPath("/Flat"), HdRetainedContainerDataSource::New(
        HdPrimvarsSchemaTokens->primvars, HdRetainedContainerDataSource::New(TfToken("points"), pointsPv),
        HdMeshSchemaTokens->mesh, HdMeshSchema::Builder().SetTopology(topology).Build(),
        HdXformSchemaTokens->xform, xform));
}

HdContainerDataSourceHandle RaisedSubset(VtIntArray const &faces)
{
    return BoundTo(SdfPath("/Raised"), HdRetainedContainerDataSource::New(HdGeomSubsetSchemaTokens->geomSubset,
        HdGeomSubsetSchema::Builder()
            .SetType(HdGeomSubsetSchema::BuildTypeDataSource(HdGeomSubsetSchemaTokens->typeFaceSet))
            .SetIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(faces)).Build()));
}

// A diffuse material that moves the surface by `height`.
HdContainerDataSourceHandle Diffuse(SdfPath const &path, GfVec3f const &color, float height)
{
    HdMaterialNetworkMap networks;
    HdMaterialNode surface;
    surface.path = path.AppendChild(TfToken("Surface"));
    surface.identifier = TfToken("ND_standard_surface_surfaceshader");
    surface.parameters[TfToken("base_color")] = VtValue(color);
    surface.parameters[TfToken("specular")] = VtValue(0.f);
    networks.map[TfToken("surface")].nodes = {surface};
    if (height != 0.f) {
        HdMaterialNode displace;
        displace.path = path.AppendChild(TfToken("Displace"));
        displace.identifier = TfToken("ND_displacement_float");
        displace.parameters[TfToken("displacement")] = VtValue(1.f);
        displace.parameters[TfToken("scale")] = VtValue(height);
        networks.map[TfToken("displacement")].nodes = {displace};
    }
    HdDataSourceBaseHandle network = HdUtils::ConvertHdMaterialNetworkToHdMaterialNetworkSchema(networks);
    TfToken context("mtlx");
    return HdRetainedContainerDataSource::New(HdMaterialSchemaTokens->material,
        HdMaterialSchema::BuildRetained(1, &context, &network));
}

struct State {
    VtIntArray raised{0};
    float bend = 0.f;
};

std::vector<Entry> Prims(State const &state)
{
    return {{SdfPath("/Flat"), HdPrimTypeTokens->material, Diffuse(SdfPath("/Flat"), {.2f, .4f, .7f}, 0.f)},
            {SdfPath("/Raised"), HdPrimTypeTokens->material, Diffuse(SdfPath("/Raised"), {.8f, .5f, .2f}, .3f)},
            {SdfPath("/Panel"), HdPrimTypeTokens->mesh, Panel(state.bend)},
            {SdfPath("/Panel/Raised"), HdPrimTypeTokens->geomSubset, RaisedSubset(state.raised)},
            {SdfPath("/Dome"), HdPrimTypeTokens->domeLight, Dome()}};
}

void Load(Fixture &fixture, State const &state)
{
    auto settings = fixture.bridge->GetSettings();
    settings.device = prism::device::DevicePreference::Cpu;
    settings.samples = 16;
    fixture.bridge->SetSettings(settings);
    fixture.scene->AddPrims(Prims(state));
    fixture.Render();
}

struct Result {
    int64_t vertices = 0;
    std::vector<float> image;
    explicit Result(Fixture &fixture)
        : vertices(Stat(fixture.bridge->GetStats(), "vertexCount")), image(Read<float>(fixture.color)) {}
};

} // namespace

int RunSubsetDisplacementEditTests()
{
    try {
        State state;
        Fixture edited;
        Load(edited, state);
        Result before(edited);
        // After an edit: as a fresh load of the edited scene, and not as before it.
        auto check = [&](std::string const &step) {
            edited.Render();
            const Result now(edited);
            Fixture fixture;
            Load(fixture, state);
            const Result fresh(fixture);
            Require(now.vertices == fresh.vertices, (step + ": " + std::to_string(now.vertices) +
                " vertices, a fresh load has " + std::to_string(fresh.vertices)).c_str());
            Require(now.image == fresh.image, (step + ": the image differs from a fresh load's").c_str());
            Require(now.vertices != before.vertices && now.image != before.image,
                    (step + ": the edit changed nothing").c_str());
            before = now;
        };
        auto raise = [&](VtIntArray const &faces, char const *step) {
            state.raised = faces;
            edited.scene->AddPrims({{SdfPath("/Panel/Raised"), HdPrimTypeTokens->geomSubset, RaisedSubset(faces)}});
            edited.bridge->MarkScenePathsDirty(SceneDirtyKind::Prototype, {SdfPath("/Panel/Raised"), SdfPath("/Panel")});
            check(step);
        };
        raise({0, 1}, "a subset with one more face");
        state.bend = .2f;
        edited.scene->AddPrims({{SdfPath("/Panel"), HdPrimTypeTokens->mesh, Panel(state.bend)}});
        edited.bridge->MarkSceneDirty(SceneDirtyKind::Prototype, SdfPath("/Panel"));
        check("other points");
        raise({0, 1, 2, 3}, "a subset of every face");
        raise({}, "an empty subset");
        const int64_t plain = before.vertices;
        raise({3}, "a subset of one face");
        Require(before.vertices > plain, "the subset's face is not diced");
        std::cout << "Subset displacement edit tests passed\n";
        return 0;
    } catch (std::exception const &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
