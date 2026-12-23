// Displacement by a geometry subset's material: after an edit of the subset, the points, a binding
// or the material, the mesh is the one a fresh load of the edited scene has (vertex counts and
// images, bit for bit).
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

struct State {
    VtIntArray raised{0};
    bool subset = true;
    SdfPath meshMaterial{"/Flat"}, subsetMaterial{"/Raised"};
    GfVec3f color{.8f, .5f, .2f};
    float height = .3f, bend = 0.f;
    bool preview = false;  // /Raised is a preview surface, whose displacement moves nothing
    bool moving = false;  // the points bend further over the shutter
    bool glowing = false;  // double-sided, and /Raised has a back-surface variant (an emissive gltf_pbr)
    bool faceless = false;  // the mesh has no faces yet
};

// Four quads around the origin; `bend` moves their middle point.
VtVec3fArray Points(float bend)
{
    VtVec3fArray points;
    for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i)
            points.push_back(GfVec3f(.6f * float(i - 1), .6f * float(j - 1), i == 1 && j == 1 ? bend : 0.f));
    return points;
}

Entry Panel(State const &state)
{
    HdSampledDataSource::Time times[] = {0.f, 1.f};
    VtVec3fArray samples[] = {Points(state.bend), Points(state.bend + .4f)};
    HdSampledDataSourceHandle const points = state.moving
        ? HdSampledDataSourceHandle(HdRetainedTypedMultisampledDataSource<VtVec3fArray>::New(2, times, samples))
        : HdSampledDataSourceHandle(HdRetainedTypedSampledDataSource<VtVec3fArray>::New(samples[0]));
    auto pointsPv = HdPrimvarSchema::Builder().SetPrimvarValue(points).SetInterpolation(
        HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->vertex)).Build();
    auto topology = HdMeshTopologySchema::Builder()
        .SetFaceVertexCounts(HdRetainedTypedSampledDataSource<VtIntArray>::New(
            state.faceless ? VtIntArray{} : VtIntArray{4, 4, 4, 4}))
        .SetFaceVertexIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(
            state.faceless ? VtIntArray{} : VtIntArray{0, 1, 4, 3, 1, 2, 5, 4, 3, 4, 7, 6, 4, 5, 8, 7})).Build();
    auto xform = HdXformSchema::Builder().SetMatrix(
        HdRetainedTypedSampledDataSource<GfMatrix4d>::New(GfMatrix4d(1))).Build();
    return {SdfPath("/Panel"), HdPrimTypeTokens->mesh, BoundTo(state.meshMaterial, HdRetainedContainerDataSource::New(
        HdPrimvarsSchemaTokens->primvars, HdRetainedContainerDataSource::New(TfToken("points"), pointsPv),
        HdMeshSchemaTokens->mesh, HdMeshSchema::Builder().SetTopology(topology)
            .SetDoubleSided(HdRetainedTypedSampledDataSource<bool>::New(state.glowing)).Build(),
        HdXformSchemaTokens->xform, xform))};
}

Entry Subset(State const &state)
{
    return {SdfPath("/Panel/Subset"), HdPrimTypeTokens->geomSubset, BoundTo(state.subsetMaterial,
        HdRetainedContainerDataSource::New(HdGeomSubsetSchemaTokens->geomSubset, HdGeomSubsetSchema::Builder()
            .SetType(HdGeomSubsetSchema::BuildTypeDataSource(HdGeomSubsetSchemaTokens->typeFaceSet))
            .SetIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(state.raised)).Build()))};
}

// A diffuse material, or an emissive one (`glowing`), that moves the surface by `height`.
HdContainerDataSourceHandle Diffuse(SdfPath const &path, GfVec3f const &color, float height, bool glowing = false)
{
    HdMaterialNetworkMap networks;
    HdMaterialNode surface;
    surface.path = path.AppendChild(TfToken("Surface"));
    surface.identifier = TfToken("ND_standard_surface_surfaceshader");
    surface.parameters[TfToken("base_color")] = VtValue(color);
    surface.parameters[TfToken("specular")] = VtValue(0.f);
    if (glowing) {
        surface.identifier = TfToken("ND_gltf_pbr_surfaceshader");
        surface.parameters = {{TfToken("emissive"), VtValue(color)}};
    }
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

// A preview surface with a displacement terminal, as many exporters write it.
HdContainerDataSourceHandle Preview(SdfPath const &path, GfVec3f const &color, float height)
{
    HdMaterialNode surface;
    surface.path = path.AppendChild(TfToken("Preview"));
    surface.identifier = TfToken("UsdPreviewSurface");
    surface.parameters[TfToken("diffuseColor")] = VtValue(color);
    surface.parameters[TfToken("displacement")] = VtValue(height);
    HdMaterialNetworkMap networks;
    networks.map[TfToken("surface")].nodes = {surface};
    networks.map[TfToken("displacement")].nodes = {surface};
    HdDataSourceBaseHandle network = HdUtils::ConvertHdMaterialNetworkToHdMaterialNetworkSchema(networks);
    TfToken context = HdMaterialSchemaTokens->universalRenderContext;
    return HdRetainedContainerDataSource::New(HdMaterialSchemaTokens->material,
        HdMaterialSchema::BuildRetained(1, &context, &network));
}

Entry Raised(State const &state)
{
    SdfPath const path("/Raised");
    return {path, HdPrimTypeTokens->material, state.preview ? Preview(path, state.color, state.height)
                                                            : Diffuse(path, state.color, state.height, state.glowing)};
}

std::vector<Entry> Prims(State const &state)
{
    std::vector<Entry> prims{
        {SdfPath("/Flat"), HdPrimTypeTokens->material, Diffuse(SdfPath("/Flat"), {.2f, .4f, .7f}, 0.f)},
        Raised(state), Panel(state), {SdfPath("/Dome"), HdPrimTypeTokens->domeLight, Dome()}};
    if (state.subset) prims.push_back(Subset(state));
    return prims;
}

void Load(Fixture &fixture, State const &state)
{
    auto settings = fixture.bridge->GetSettings();
    settings.device = prism::device::DevicePreference::Cpu;
    settings.samples = 16;
    fixture.bridge->SetSettings(settings);
    fixture.camera.shutterClose = state.moving ? 1. : 0.;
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
        // `recount`: the edit also changes the number of vertices.
        auto check = [&](std::string const &step, bool recount = true) {
            edited.Render();
            const Result now(edited);
            Fixture fixture;
            Load(fixture, state);
            const Result fresh(fixture);
            Require(now.vertices == fresh.vertices, (step + ": " + std::to_string(now.vertices) +
                " vertices, a fresh load has " + std::to_string(fresh.vertices)).c_str());
            Require(now.image == fresh.image, (step + ": the image differs from a fresh load's").c_str());
            Require((now.vertices != before.vertices || !recount) && now.image != before.image,
                    (step + ": the edit changed nothing").c_str());
            before = now;
        };
        SdfPath const panel("/Panel"), subset("/Panel/Subset"), raised("/Raised");
        auto raise = [&](VtIntArray const &faces, char const *step) {
            state.raised = faces;
            edited.scene->AddPrims({Subset(state)});
            edited.bridge->MarkScenePathsDirty(SceneDirtyKind::Prototype, {subset, panel});
            check(step);
        };
        raise({0, 1}, "a subset with one more face");
        state.bend = .2f;
        edited.scene->AddPrims({Panel(state)});
        edited.bridge->MarkSceneDirty(SceneDirtyKind::Prototype, panel);
        check("other points", false);
        raise({0, 1, 2, 3}, "a subset of every face");
        raise({}, "an empty subset");
        const int64_t plain = before.vertices;
        raise({3}, "a subset of one face");
        Require(before.vertices > plain, "the subset's face is not diced");

        // The material: its height displaces the mesh again, in place; its colour alone does not.
        // (With motion blur, the other bank first loads the scene again for the new shutter.)
        auto material = [&](float height, GfVec3f const &color, char const *step) {
            const int64_t builds = Stat(edited.bridge->GetStats(), "topLevelSceneBuilds");
            state.height = height;
            state.color = color;
            edited.scene->AddPrims({Raised(state)});
            edited.bridge->MarkSceneDirty(SceneDirtyKind::Material, raised);
            check(step, false);
            const VtDictionary stats = edited.bridge->GetStats();
            Require(state.moving || Stat(stats, "topLevelSceneBuilds") == builds,
                    (std::string(step) + ": rebuilt the scene").c_str());
            return Stat(stats, "lastPrototypePathsUpdated");
        };
        Require(material(.15f, state.color, "another height") > 0, "another height: the mesh was not converted again");
        material(.15f, {.3f, .8f, .3f}, "another colour");  // the other bank sees the height here
        Require(material(.15f, {.8f, .3f, .3f}, "a third colour") == 0, "a third colour: the mesh was converted again");

        // Bindings.
        auto bind = [&](SdfPath const &meshMaterial, SdfPath const &subsetMaterial, char const *step) {
            const bool ofSubset = subsetMaterial != state.subsetMaterial;
            state.meshMaterial = meshMaterial;
            state.subsetMaterial = subsetMaterial;
            edited.scene->AddPrims({ofSubset ? Subset(state) : Panel(state)});
            edited.bridge->MarkScenePathsDirty(SceneDirtyKind::Material,
                ofSubset ? SdfPathVector{subset, panel} : SdfPathVector{panel});
            check(step);
        };
        SdfPath const flat("/Flat");
        bind(flat, flat, "a subset bound to a material without displacement");
        Require(before.vertices == plain, "the mesh is diced without a displacing material");
        bind(raised, flat, "a mesh bound to the displacing material, but not its subset");
        bind(flat, flat, "a mesh bound to a material without displacement");
        bind(flat, raised, "a subset bound to the displacing material");

        // Subsets that go and come.
        auto structure = [&](StructuralChange::Operation operation, char const *step) {
            const bool add = operation == StructuralChange::Operation::Add;
            state.subset = add;
            if (add) edited.scene->AddPrims({Subset(state)});
            else edited.scene->RemovePrims({subset});
            TfToken const &type = HdPrimTypeTokens->geomSubset;
            edited.bridge->MarkSceneDirtyBatch({{SceneDirtyKind::Structure, {subset}, {},
                {{operation, subset, add ? TfToken() : type, add ? type : TfToken()}}}});
            check(step);
        };
        structure(StructuralChange::Operation::Remove, "a removed subset");
        structure(StructuralChange::Operation::Add, "an added subset");

        // A displacement terminal that displaces nothing: edits convert nothing until it does.
        state.preview = true;
        material(.3f, {.8f, .5f, .2f}, "a preview surface");
        Require(before.vertices == plain, "the mesh is diced for a preview surface");
        material(.3f, {.3f, .8f, .3f}, "another colour of a preview surface");  // as above: the other bank
        Require(material(.3f, {.8f, .3f, .3f}, "a third colour of a preview surface") == 0,
                "a third colour of a preview surface: the mesh was converted again");
        state.preview = false;
        Require(material(.3f, state.color, "a displacement in place of the preview surface") > 0 &&
                before.vertices > plain, "a displacement in place of the preview surface: not displaced");

        // Points and height at once: the mesh converts before the materials refresh.
        auto both = [&](float bend, float height, char const *step) {
            state.bend = bend;
            state.height = height;
            edited.scene->AddPrims({Panel(state), Raised(state)});
            edited.bridge->MarkSceneDirtyBatch(
                {{SceneDirtyKind::Prototype, {panel}}, {SceneDirtyKind::Material, {raised}}});
            check(step, false);
        };
        both(.1f, .25f, "other points and another height");

        // Motion blur: the steps of an edited mesh are displaced as the mesh is.
        state.moving = true;
        edited.camera.shutterClose = 1.;
        both(.1f, .25f, "moving points");
        material(.35f, state.color, "another height of a moving mesh");
        material(.35f, {.4f, .4f, .8f}, "another colour of a moving mesh");

        // A mesh that gets its faces rebuilds the scene, then the edited material refreshes. The second
        // snapshot must still find what displaces the subset of a double-sided mesh.
        State glow;
        glow.glowing = glow.faceless = true;
        Fixture rebuilt;
        Load(rebuilt, glow);
        const VtDictionary loaded = rebuilt.bridge->GetStats();
        glow.faceless = false;
        glow.color = {.3f, .8f, .3f};
        rebuilt.scene->AddPrims({Panel(glow), Raised(glow)});
        rebuilt.bridge->MarkSceneDirtyBatch(
            {{SceneDirtyKind::Prototype, {panel}}, {SceneDirtyKind::Material, {raised}}});
        rebuilt.Render();
        const VtDictionary stats = rebuilt.bridge->GetStats();
        Require(Stat(stats, "prototypeUpdateFallbacks") > Stat(loaded, "prototypeUpdateFallbacks"),
                "a mesh that gets its faces: the scene was not rebuilt");
        Require(Stat(stats, "spareSnapshotsInstalled") > Stat(loaded, "spareSnapshotsInstalled") &&
                Stat(stats, "spareSnapshotsDiscarded") == Stat(loaded, "spareSnapshotsDiscarded"),
                "a rebuilt scene lost its second snapshot");
        std::cout << "Subset displacement edit tests passed\n";
        return 0;
    } catch (std::exception const &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
