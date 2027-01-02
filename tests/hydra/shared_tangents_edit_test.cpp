// prism:geometry:sharedTangents auto: an edited scene converts its meshes the way a fresh load of
// the edited scene does, after an edit of their geometry, material binding, material network or
// structure. Every mesh merges, whether or not its material reads the tangent frame.
//
// Each step edits the scene through the bridge and compares vertex counts and the image
// (bit for bit) with a fresh bridge that loads the scene in its edited state.
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialBindingSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <pxr/imaging/hd/utils.h>
#include "integration_fixture.h"

#include <algorithm>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pxr;
using namespace prism::hydra;
using namespace prism::hydra::test;

using Entry = HdRetainedSceneIndex::AddedPrimEntry;

// A 3x3-point bumpy grid with UVs (non-planar, so unmerged tangents differ per triangle and
// a merge changes the vertex count), with authored smooth vertex normals (a polygon mesh
// without normals is faceted). `variant` changes the points; `x` moves it by its xform,
// which does not enter the geometry.
HdContainerDataSourceHandle Grid(float x, int variant, SdfPath const &material)
{
    VtVec3fArray points;
    VtVec2fArray st;
    for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i) {
            const float z = .3f * float((i * 3 + j * 5 + variant * 7) % 4) / 3.f;
            points.push_back(GfVec3f(.4f * float(i - 1), .4f * float(j - 1), z));
            st.push_back(GfVec2f(.5f * float(i), .5f * float(j)));
        }
    VtIntArray indices;
    for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i) {
            const int a = j * 3 + i;
            for (int corner : {a, a + 1, a + 4, a + 3}) indices.push_back(corner);
        }
    // The area-weighted normal of the faces around each point.
    VtVec3fArray normals(points.size(), GfVec3f(0.f));
    for (size_t face = 0; face < 4; ++face) {
        const int *corner = &indices[4 * face];
        const GfVec3f n = GfCross(points[corner[1]] - points[corner[0]], points[corner[2]] - points[corner[0]]);
        for (int k = 0; k < 4; ++k) normals[corner[k]] += n;
    }
    for (GfVec3f &n : normals) n.Normalize();
    auto vertex = HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->vertex);
    auto pointsPv = HdPrimvarSchema::Builder().SetPrimvarValue(
        HdRetainedTypedSampledDataSource<VtVec3fArray>::New(points)).SetInterpolation(vertex).Build();
    auto stPv = HdPrimvarSchema::Builder().SetPrimvarValue(
        HdRetainedTypedSampledDataSource<VtVec2fArray>::New(st)).SetInterpolation(vertex).Build();
    auto normalsPv = HdPrimvarSchema::Builder().SetPrimvarValue(
        HdRetainedTypedSampledDataSource<VtVec3fArray>::New(normals)).SetInterpolation(vertex).Build();
    auto topology = HdMeshTopologySchema::Builder()
        .SetFaceVertexCounts(HdRetainedTypedSampledDataSource<VtIntArray>::New({4, 4, 4, 4}))
        .SetFaceVertexIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(indices)).Build();
    GfMatrix4d matrix(1);
    matrix.SetTranslate(GfVec3d(x, 0, 0));
    auto xform = HdXformSchema::Builder().SetMatrix(
        HdRetainedTypedSampledDataSource<GfMatrix4d>::New(matrix)).Build();
    auto mesh = HdRetainedContainerDataSource::New(
        HdPrimvarsSchemaTokens->primvars,
        HdRetainedContainerDataSource::New(TfToken("points"), pointsPv, TfToken("st"), stPv,
                                           HdPrimvarsSchemaTokens->normals, normalsPv),
        HdMeshSchemaTokens->mesh, HdMeshSchema::Builder().SetTopology(topology).Build(),
        HdXformSchemaTokens->xform, xform);
    if (material.IsEmpty()) return mesh;
    HdDataSourceBaseHandle binding = HdMaterialBindingSchema::Builder()
        .SetPath(HdRetainedTypedSampledDataSource<SdfPath>::New(material)).Build();
    TfToken purpose = HdMaterialBindingsSchemaTokens->allPurpose;
    return HdOverlayContainerDataSource::New(HdRetainedContainerDataSource::New(
        HdMaterialBindingsSchemaTokens->materialBindings,
        HdMaterialBindingsSchema::BuildRetained(1, &purpose, &binding)), mesh);
}

// A UsdPreviewSurface. `reading`: its normal comes from a texture, so the material reads the
// tangent frame; `tint` tells two edits of a material apart.
HdContainerDataSourceHandle PreviewSurface(SdfPath const &path, bool reading, float tint = .6f)
{
    HdMaterialNode preview;
    preview.path = path.AppendChild(TfToken("Preview"));
    preview.identifier = TfToken("UsdPreviewSurface");
    preview.parameters[TfToken("diffuseColor")] = VtValue(GfVec3f(tint, .4f, .2f));
    preview.parameters[TfToken("roughness")] = VtValue(.5f);
    HdMaterialNetwork network;
    if (reading) {
        HdMaterialNode texture;
        texture.path = path.AppendChild(TfToken("Normals"));
        texture.identifier = TfToken("UsdUVTexture");
        texture.parameters[TfToken("file")] = VtValue(SdfAssetPath("shared_tangents_normals.png"));
        HdMaterialNode uv;
        uv.path = path.AppendChild(TfToken("UV"));
        uv.identifier = TfToken("UsdPrimvarReader_float2");
        uv.parameters[TfToken("varname")] = VtValue(TfToken("st"));
        HdMaterialRelationship toTexture, toNormal;
        toTexture.inputId = uv.path; toTexture.inputName = TfToken("result");
        toTexture.outputId = texture.path; toTexture.outputName = TfToken("st");
        toNormal.inputId = texture.path; toNormal.inputName = TfToken("rgb");
        toNormal.outputId = preview.path; toNormal.outputName = TfToken("normal");
        network.nodes = {uv, texture, preview};
        network.relationships = {toTexture, toNormal};
    } else {
        network.nodes = {preview};
    }
    HdMaterialNetworkMap networkMap;
    networkMap.map[TfToken("surface")] = network;
    HdDataSourceBaseHandle networkDs = HdUtils::ConvertHdMaterialNetworkToHdMaterialNetworkSchema(networkMap);
    TfToken context = HdMaterialSchemaTokens->universalRenderContext;
    return HdRetainedContainerDataSource::New(HdMaterialSchemaTokens->material,
        HdMaterialSchema::BuildRetained(1, &context, &networkDs));
}

// The scene's state: which material each mesh uses, whether the Reading material reads the
// frame, and the variant of B's geometry. A and A2 share their geometry (points, topology).
struct State {
    SdfPath materialA{"/Free"}, materialA2{"/Free"}, materialB{"/Free"};
    bool readingReads = true;
    int variantB = 2;
    bool withA2 = true;
};

std::vector<Entry> Prims(State const &state)
{
    std::vector<Entry> prims{
        {SdfPath("/Free"), HdPrimTypeTokens->material, PreviewSurface(SdfPath("/Free"), false)},
        {SdfPath("/Reading"), HdPrimTypeTokens->material,
         PreviewSurface(SdfPath("/Reading"), state.readingReads, .8f)},
        {SdfPath("/A"), HdPrimTypeTokens->mesh, Grid(-.9f, 1, state.materialA)},
        {SdfPath("/B"), HdPrimTypeTokens->mesh, Grid(.9f, state.variantB, state.materialB)},
        {SdfPath("/Dome"), HdPrimTypeTokens->domeLight, Dome()}};
    if (state.withA2) prims.push_back({SdfPath("/A2"), HdPrimTypeTokens->mesh, Grid(0.f, 1, state.materialA2)});
    return prims;
}

void Configure(Fixture &fixture)
{
    auto settings = fixture.bridge->GetSettings();
    settings.device = prism::device::DevicePreference::Cpu;
    settings.samples = 16;
    settings.sharedTangents = prism::SharedTangents::Auto;
    fixture.bridge->SetSettings(settings);
}

// A bridge that loads `state` from scratch: counts and image.
struct Reference {
    int64_t vertices = 0;
    std::vector<float> image;
};

Reference Fresh(State const &state)
{
    Fixture fixture;
    Configure(fixture);
    fixture.scene->AddPrims(Prims(state));
    fixture.Render();
    return {Stat(fixture.bridge->GetStats(), "vertexCount"), Read<float>(fixture.color)};
}

void Check(Fixture &edited, State const &state, char const *step)
{
    int64_t unchanged = Stat(edited.bridge->GetStats(), "vertexCount");
    const Reference fresh = Fresh(state);
    const std::string what = step;
    Require(unchanged == fresh.vertices,
            (what + ": the edited scene holds " + std::to_string(unchanged) + " vertices, a fresh load of it " +
             std::to_string(fresh.vertices)).c_str());
    Require(Read<float>(edited.color) == fresh.image, (what + ": the edited image differs from a fresh load's").c_str());
}

} // namespace

int RunSharedTangentsEditTests()
{
    try {
        State state;
        Fixture edited;
        Configure(edited);
        edited.scene->AddPrims(Prims(state));
        edited.Render();
        int64_t vertices = Stat(edited.bridge->GetStats(), "vertexCount");
        {
            const Reference fresh = Fresh(state);
            Require(vertices == fresh.vertices && Read<float>(edited.color) == fresh.image,
                    "two loads of the same scene differ");
        }

        // 1. A geometry edit: B's points change.
        state.variantB = 3;
        edited.scene->AddPrims({{SdfPath("/B"), HdPrimTypeTokens->mesh, Grid(.9f, state.variantB, state.materialB)}});
        edited.bridge->MarkSceneDirty(SceneDirtyKind::Prototype, SdfPath("/B"));
        edited.Render();
        Check(edited, state, "geometry edit");
        vertices = Stat(edited.bridge->GetStats(), "vertexCount");

        // 2. B is bound to a material that reads the tangent frame.
        state.materialB = SdfPath("/Reading");
        edited.scene->AddPrims({{SdfPath("/B"), HdPrimTypeTokens->mesh, Grid(.9f, state.variantB, state.materialB)}});
        edited.bridge->MarkScenePathsDirty(SceneDirtyKind::Material, {SdfPath("/B")});
        edited.Render();
        Check(edited, state, "binding to a tangent-reading material");

        // 3. A geometry edit of B: it now has the geometry of A and A2.
        state.variantB = 1;
        edited.scene->AddPrims({{SdfPath("/B"), HdPrimTypeTokens->mesh, Grid(.9f, state.variantB, state.materialB)}});
        edited.bridge->MarkSceneDirty(SceneDirtyKind::Prototype, SdfPath("/B"));
        edited.Render();
        Check(edited, state, "geometry edit of a mesh whose material reads the frame");

        // 4. The material that read the frame stops reading it.
        state.readingReads = false;
        edited.scene->AddPrims({{SdfPath("/Reading"), HdPrimTypeTokens->material,
                                 PreviewSurface(SdfPath("/Reading"), false, .8f)}});
        edited.bridge->MarkScenePathsDirty(SceneDirtyKind::Material, {SdfPath("/Reading")});
        edited.Render();
        Check(edited, state, "material network edit");

        // 5. It reads the frame again, and A2 is bound to it.
        state.readingReads = true;
        state.materialA2 = SdfPath("/Reading");
        edited.scene->AddPrims({{SdfPath("/Reading"), HdPrimTypeTokens->material,
                                 PreviewSurface(SdfPath("/Reading"), true, .8f)},
                                {SdfPath("/A2"), HdPrimTypeTokens->mesh, Grid(0.f, 1, state.materialA2)}});
        edited.bridge->MarkScenePathsDirty(SceneDirtyKind::Material, {SdfPath("/Reading"), SdfPath("/A2")});
        edited.Render();
        Check(edited, state, "binding of a second mesh to it");

        // 6. One rebinding of B and A2, while A keeps its material.
        state.materialB = SdfPath("/Free");
        state.materialA2 = SdfPath("/Free");
        edited.scene->AddPrims({{SdfPath("/B"), HdPrimTypeTokens->mesh, Grid(.9f, state.variantB, state.materialB)},
                                {SdfPath("/A2"), HdPrimTypeTokens->mesh, Grid(0.f, 1, state.materialA2)}});
        edited.bridge->MarkScenePathsDirty(SceneDirtyKind::Material, {SdfPath("/B"), SdfPath("/A2")});
        edited.Render();
        Check(edited, state, "binding of both to another material");

        // 7. A structural removal of the mesh whose material reads the frame.
        state.materialB = SdfPath("/Reading");
        edited.scene->AddPrims({{SdfPath("/B"), HdPrimTypeTokens->mesh, Grid(.9f, state.variantB, state.materialB)}});
        edited.bridge->MarkScenePathsDirty(SceneDirtyKind::Material, {SdfPath("/B")});
        edited.Render();
        Check(edited, state, "binding to it again");
        edited.scene->RemovePrims({SdfPath("/B")});
        edited.bridge->MarkSceneDirtyBatch({{SceneDirtyKind::Structure, {SdfPath("/B")}, {},
            {{StructuralChange::Operation::Remove, SdfPath("/B"), HdPrimTypeTokens->mesh, {}}}}});
        edited.Render();
        {
            State removed = state;
            const Reference fresh = [&] {
                Fixture fixture;
                Configure(fixture);
                auto prims = Prims(removed);
                prims.erase(std::remove_if(prims.begin(), prims.end(),
                                           [](Entry const &e) { return e.primPath == SdfPath("/B"); }),
                            prims.end());
                fixture.scene->AddPrims(prims);
                fixture.Render();
                return Reference{Stat(fixture.bridge->GetStats(), "vertexCount"), Read<float>(fixture.color)};
            }();
            const int64_t count = Stat(edited.bridge->GetStats(), "vertexCount");
            Require(count == fresh.vertices,
                    ("structural removal: " + std::to_string(count) + " vertices against " +
                     std::to_string(fresh.vertices) + " in a fresh load").c_str());
            Require(Read<float>(edited.color) == fresh.image, "structural removal: image differs from a fresh load's");
            Require(count != vertices, "structural removal: the vertex count did not change (vacuous)");
        }
        std::cout << "Shared tangents edit tests passed\n";
        return 0;
    } catch (std::exception const &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
