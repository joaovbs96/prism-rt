// prism:geometry:sharedTangents auto and meshes evicted by the hidden-geometry budget: an evicted
// mesh that comes back is converted as a full load of the scene converts it.
//
// A (visible, a material that is free of the tangent frame) and B (hidden, a material that
// reads it, other uvs) share their points and topology. B's storage is over the 1 MiB budget
// while it is hidden, so it is evicted. The scene is then loaded again (a full rebuild, B
// still evicted) or not, B becomes visible, and the vertex counts and the image (bit for bit)
// are compared with a fresh load of the scene with both visible.
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialBindingSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <pxr/imaging/hd/utils.h>
#include <pxr/imaging/hd/visibilitySchema.h>
#include "integration_fixture.h"

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pxr;
using namespace prism::hydra;
using namespace prism::hydra::test;

using Entry = HdRetainedSceneIndex::AddedPrimEntry;

constexpr int kCells = 120;

// A bumpy cells x cells grid with uvs (non-planar, so unmerged tangents differ per triangle
// and a merge changes the vertex count). `uvShift` changes the uvs only (not the points or
// the topology: the geometry key of the group rule).
HdContainerDataSourceHandle Grid(float x, float uvShift, SdfPath const &material, bool visible)
{
    VtVec3fArray points;
    VtVec2fArray st;
    for (int j = 0; j <= kCells; ++j)
        for (int i = 0; i <= kCells; ++i) {
            const float z = .02f * float((i * 3 + j * 5) % 4);
            points.push_back(GfVec3f(.8f * float(i) / kCells - .4f, .8f * float(j) / kCells - .4f, z));
            st.push_back(GfVec2f(float(i) / kCells + uvShift, float(j) / kCells));
        }
    VtIntArray counts, indices;
    for (int j = 0; j < kCells; ++j)
        for (int i = 0; i < kCells; ++i) {
            const int a = j * (kCells + 1) + i;
            counts.push_back(4);
            for (int corner : {a, a + 1, a + kCells + 2, a + kCells + 1}) indices.push_back(corner);
        }
    auto vertex = HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->vertex);
    auto pointsPv = HdPrimvarSchema::Builder().SetPrimvarValue(
        HdRetainedTypedSampledDataSource<VtVec3fArray>::New(points)).SetInterpolation(vertex).Build();
    auto stPv = HdPrimvarSchema::Builder().SetPrimvarValue(
        HdRetainedTypedSampledDataSource<VtVec2fArray>::New(st)).SetInterpolation(vertex).Build();
    auto topology = HdMeshTopologySchema::Builder()
        .SetFaceVertexCounts(HdRetainedTypedSampledDataSource<VtIntArray>::New(counts))
        .SetFaceVertexIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(indices)).Build();
    GfMatrix4d matrix(1);
    matrix.SetTranslate(GfVec3d(x, 0, 0));
    auto xform = HdXformSchema::Builder().SetMatrix(
        HdRetainedTypedSampledDataSource<GfMatrix4d>::New(matrix)).Build();
    HdContainerDataSourceHandle mesh = HdRetainedContainerDataSource::New(
        HdPrimvarsSchemaTokens->primvars,
        HdRetainedContainerDataSource::New(TfToken("points"), pointsPv, TfToken("st"), stPv),
        HdMeshSchemaTokens->mesh, HdMeshSchema::Builder().SetTopology(topology).Build(),
        HdXformSchemaTokens->xform, xform,
        HdVisibilitySchemaTokens->visibility,
        HdVisibilitySchema::Builder().SetVisibility(
            HdRetainedTypedSampledDataSource<bool>::New(visible)).Build());
    HdDataSourceBaseHandle binding = HdMaterialBindingSchema::Builder()
        .SetPath(HdRetainedTypedSampledDataSource<SdfPath>::New(material)).Build();
    TfToken purpose = HdMaterialBindingsSchemaTokens->allPurpose;
    return HdOverlayContainerDataSource::New(HdRetainedContainerDataSource::New(
        HdMaterialBindingsSchemaTokens->materialBindings,
        HdMaterialBindingsSchema::BuildRetained(1, &purpose, &binding)), mesh);
}

// A UsdPreviewSurface; `reading`: its normal comes from a texture, so it reads the tangent frame.
HdContainerDataSourceHandle PreviewSurface(SdfPath const &path, bool reading, float tint)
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

std::vector<Entry> Prims(bool bVisible)
{
    return {
        {SdfPath("/Free"), HdPrimTypeTokens->material, PreviewSurface(SdfPath("/Free"), false, .6f)},
        {SdfPath("/Reading"), HdPrimTypeTokens->material, PreviewSurface(SdfPath("/Reading"), true, .8f)},
        {SdfPath("/A"), HdPrimTypeTokens->mesh, Grid(-.5f, 0.f, SdfPath("/Free"), true)},
        {SdfPath("/B"), HdPrimTypeTokens->mesh, Grid(.5f, .1f, SdfPath("/Reading"), bVisible)},
        {SdfPath("/Dome"), HdPrimTypeTokens->domeLight, Dome()}};
}

void Configure(Fixture &fixture, int budgetMiB)
{
    auto settings = fixture.bridge->GetSettings();
    settings.device = prism::device::DevicePreference::Cpu;
    settings.samples = 16;
    settings.sharedTangents = prism::SharedTangents::Auto;
    settings.hiddenGeometryBudgetMiB = budgetMiB;
    fixture.bridge->SetSettings(settings);
}

struct Reference {
    int64_t vertices = 0, evicted = 0;
    std::vector<float> image;
};

Reference Fresh(bool bVisible, int budgetMiB)
{
    Fixture fixture;
    Configure(fixture, budgetMiB);
    fixture.scene->AddPrims(Prims(bVisible));
    fixture.Render();
    auto const stats = fixture.bridge->GetStats();
    return {Stat(stats, "vertexCount"), Stat(stats, "evictedPrototypeCount"), Read<float>(fixture.color)};
}

// B comes back (placement edit) and the scene is compared with a fresh load of it.
void RestoreAndCompare(Fixture &edited, char const *what)
{
    edited.scene->AddPrims({{SdfPath("/B"), HdPrimTypeTokens->mesh,
                             Grid(.5f, .1f, SdfPath("/Reading"), true)}});
    edited.bridge->MarkSceneDirty(SceneDirtyKind::Placement, SdfPath("/B"));
    edited.Render();
    const Reference fresh = Fresh(true, 0);
    auto const stats = edited.bridge->GetStats();
    Require(Stat(stats, "evictedPrototypeCount") == 0, (std::string(what) + ": B was not restored").c_str());
    Require(Stat(stats, "vertexCount") == fresh.vertices,
            (std::string(what) + ": after the restore the scene holds " +
             std::to_string(Stat(stats, "vertexCount")) + " vertices, a fresh load of it " +
             std::to_string(fresh.vertices)).c_str());
    Require(Read<float>(edited.color) == fresh.image,
            (std::string(what) + ": the restored image differs from a fresh load's").c_str());
}

} // namespace

int RunSharedTangentsEvictionTests()
{
    try {
        // 1. Eviction, then B comes back, with no rebuild in between.
        {
            Fixture edited;
            Configure(edited, 1);
            edited.scene->AddPrims(Prims(false));
            edited.Render();
            Require(Stat(edited.bridge->GetStats(), "evictedPrototypeCount") == 1,
                    "B was not evicted by the 1 MiB budget (the check is vacuous)");
            RestoreAndCompare(edited, "eviction and restore");
        }

        // 2. Eviction, a full rebuild of the scene while B is evicted, then B comes back.
        {
            Fixture edited;
            Configure(edited, 1);
            edited.scene->AddPrims(Prims(false));
            edited.Render();
            Require(Stat(edited.bridge->GetStats(), "evictedPrototypeCount") == 1,
                    "B was not evicted by the 1 MiB budget (the check is vacuous)");
            const int64_t builds = Stat(edited.bridge->GetStats(), "topLevelSceneBuilds");
            edited.bridge->MarkSceneDirtyBatch({{SceneDirtyKind::Unknown, {}, "full rebuild requested by the test", {}}});
            edited.Render();
            auto const stats = edited.bridge->GetStats();
            Require(Stat(stats, "topLevelSceneBuilds") > builds, "the edit did not rebuild the scene");
            Require(Stat(stats, "evictedPrototypeCount") == 1, "B did not stay evicted over the rebuild");
            RestoreAndCompare(edited, "eviction, rebuild and restore");
        }
        std::cout << "Shared tangents eviction tests passed\n";
        return 0;
    } catch (std::exception const &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
