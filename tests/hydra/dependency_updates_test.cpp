#include "integration_fixture.h"
#include "hydra/task_delegate.h"
#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <iostream>

namespace {
using namespace pxr;
using namespace prism::hydra;
using namespace prism::hydra::test;
HdContainerDataSourceHandle Triangle(float offset) {
    auto topology=HdMeshTopologySchema::Builder()
        .SetFaceVertexCounts(HdRetainedTypedSampledDataSource<VtIntArray>::New({3}))
        .SetFaceVertexIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New({0,1,2})).Build();
    return HdOverlayContainerDataSource::New(HdRetainedContainerDataSource::New(
        HdMeshSchemaTokens->mesh,HdMeshSchema::Builder().SetTopology(topology).Build()),Plane(offset));
}
HdContainerDataSourceHandle InstancedMesh() {
    auto by=HdInstancedBySchema::Builder().SetPaths(
        HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New({SdfPath("/Instancer")})).Build();
    return HdOverlayContainerDataSource::New(Plane(),HdRetainedContainerDataSource::New(
        HdInstancedBySchemaTokens->instancedBy,by));
}
HdContainerDataSourceHandle Instances(VtIntArray indices,float first=-.5f) {
    HdDataSourceBaseHandle arrays[]={HdRetainedTypedSampledDataSource<VtIntArray>::New(indices)};
    auto topology=HdInstancerTopologySchema::Builder()
        .SetPrototypes(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New({SdfPath("/Proto")}))
        .SetInstanceIndices(HdRetainedSmallVectorDataSource::New(1,arrays)).Build();
    auto translations=HdPrimvarSchema::Builder().SetPrimvarValue(
        HdRetainedTypedSampledDataSource<VtVec3fArray>::New({{first,0,0},{.5f,0,0},{.8f,0,0}}))
        .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->instance)).Build();
    return HdRetainedContainerDataSource::New(HdInstancerTopologySchemaTokens->instancerTopology,topology,
        HdPrimvarsSchemaTokens->primvars,HdRetainedContainerDataSource::New(
            HdInstancerTokens->instanceTranslations,translations));
}
HdContainerDataSourceHandle NestedInstances(VtIntArray indices,bool outer,float first=-.5f) {
    auto data=Instances(indices,first);
    if(!outer) {
        auto by=HdInstancedBySchema::Builder().SetPaths(
            HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New({SdfPath("/Outer")})).Build();
        return HdOverlayContainerDataSource::New(data,HdRetainedContainerDataSource::New(
            HdInstancedBySchemaTokens->instancedBy,by));
    }
    HdDataSourceBaseHandle arrays[]={HdRetainedTypedSampledDataSource<VtIntArray>::New(indices)};
    auto topology=HdInstancerTopologySchema::Builder()
        .SetPrototypes(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New({SdfPath("/Instancer")}))
        .SetInstanceIndices(HdRetainedSmallVectorDataSource::New(1,arrays)).Build();
    return HdOverlayContainerDataSource::New(HdRetainedContainerDataSource::New(
        HdInstancerTopologySchemaTokens->instancerTopology,topology),data);
}
HdContainerDataSourceHandle InstancedBy(char const* instancer,char const* root) {
    auto by=HdInstancedBySchema::Builder()
        .SetPaths(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New({SdfPath(instancer)}))
        .SetPrototypeRoots(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New({SdfPath(root)})).Build();
    return HdRetainedContainerDataSource::New(HdInstancedBySchemaTokens->instancedBy,by);
}
HdContainerDataSourceHandle Xform(GfMatrix4d const& matrix) {
    auto xform=HdXformSchema::Builder().SetMatrix(HdRetainedTypedSampledDataSource<GfMatrix4d>::New(matrix))
        .SetResetXformStack(HdRetainedTypedSampledDataSource<bool>::New(true)).Build();
    return HdRetainedContainerDataSource::New(HdXformSchemaTokens->xform,xform);
}
// A native instance listed as /Instancer's prototype, as UsdImaging delivers it: the instancer
// inserted for it has no xform, and its instance transform is the prototype root's.
HdContainerDataSourceHandle NativeInstancer(GfMatrix4d const& root) {
    HdDataSourceBaseHandle arrays[]={HdRetainedTypedSampledDataSource<VtIntArray>::New({0})};
    auto topology=HdInstancerTopologySchema::Builder()
        .SetPrototypes(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New({SdfPath("/Proto/Native/Card")}))
        .SetInstanceIndices(HdRetainedSmallVectorDataSource::New(1,arrays))
        .SetInstanceLocations(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New({SdfPath("/Proto")})).Build();
    auto transforms=HdPrimvarSchema::Builder().SetPrimvarValue(
        HdRetainedTypedSampledDataSource<VtArray<GfMatrix4d>>::New({root}))
        .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->instance)).Build();
    return HdOverlayContainerDataSource::New(HdRetainedContainerDataSource::New(
        HdInstancerTopologySchemaTokens->instancerTopology,topology,
        HdPrimvarsSchemaTokens->primvars,HdRetainedContainerDataSource::New(
            HdInstancerTokens->instanceTransforms,transforms)),InstancedBy("/Instancer","/Proto"));
}
HdContainerDataSourceHandle ManyInstances(int count, int moved=-1) {
    VtIntArray indices; VtVec3fArray positions;
    for(int i=0;i<count;++i) {
        indices.push_back(i);
        positions.push_back(GfVec3f(i == 0 ? -.5f : 10.f+i, i == moved ? .2f : 0.f, 0));
    }
    HdDataSourceBaseHandle arrays[]={HdRetainedTypedSampledDataSource<VtIntArray>::New(indices)};
    auto topology=HdInstancerTopologySchema::Builder()
        .SetPrototypes(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New({SdfPath("/Proto")}))
        .SetInstanceIndices(HdRetainedSmallVectorDataSource::New(1,arrays)).Build();
    auto translations=HdPrimvarSchema::Builder().SetPrimvarValue(
        HdRetainedTypedSampledDataSource<VtVec3fArray>::New(positions))
        .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->instance)).Build();
    return HdRetainedContainerDataSource::New(HdInstancerTopologySchemaTokens->instancerTopology,topology,
        HdPrimvarsSchemaTokens->primvars,HdRetainedContainerDataSource::New(
            HdInstancerTokens->instanceTranslations,translations));
}
}

int RunDependencyUpdateTests() {
    try {
        for(int count : {16,128,1024,16384}) {
            Fixture fixture;
            fixture.scene->AddPrims({{SdfPath("/Proto"),HdPrimTypeTokens->mesh,InstancedMesh()},
                {SdfPath("/Instancer"),HdPrimTypeTokens->instancer,ManyInstances(count)},
                {SdfPath("/Dome"),HdPrimTypeTokens->domeLight,Dome()}});
            fixture.Render(); const auto before=fixture.bridge->GetStats();
            const auto oldPicking=fixture.prim.Capture().frame->picking;
            fixture.scene->AddPrims({{SdfPath("/Instancer"),HdPrimTypeTokens->instancer,ManyInstances(count,0)}});
            fixture.bridge->MarkSceneDirty(SceneDirtyKind::Placement,SdfPath("/Instancer")); fixture.Render();
            const auto moved=fixture.bridge->GetStats();
            Require(fixture.prim.Capture().frame->picking == oldPicking,
                    "Transform-only edit copied the immutable picking table");
            Require(Stat(moved,"lastPlacementRecordsVisited")==1 &&
                    Stat(moved,"lastPlacementTransformsUpdated")==1 &&
                    Stat(moved,"lastInstanceArrayElementsScanned")>=count &&
                    Stat(moved,"lastCanonicalRecordsVisited")==0 &&
                    Stat(moved,"lastPickingRecordsVisited")==0 &&
                    Stat(moved,"lastCountRecordsVisited")==0 &&
                    Stat(moved,"lastInputMetadataPrototypesVisited")==0 &&
                    Stat(moved,"lastDependencyPlacementsVisited")==0 &&
                    Stat(moved,"topLevelSceneBuilds")==Stat(before,"topLevelSceneBuilds") &&
                    Stat(moved,"prototypeBuilds")==Stat(before,"prototypeBuilds"),
                    "One source edit did not limit placement work to its changed instance");
            Fixture fresh;
            fresh.scene->AddPrims({{SdfPath("/Proto"),HdPrimTypeTokens->mesh,InstancedMesh()},
                {SdfPath("/Instancer"),HdPrimTypeTokens->instancer,ManyInstances(count,0)},
                {SdfPath("/Dome"),HdPrimTypeTokens->domeLight,Dome()}});
            fresh.Render();
            Require(Read<float>(fixture.color)==Read<float>(fresh.color) &&
                    Read<int>(fixture.prim)==Read<int>(fresh.prim),
                    "Sparse source-array update differs from a fresh scene");
            fixture.scene->AddPrims({{SdfPath("/Instancer"),HdPrimTypeTokens->instancer,ManyInstances(count+1,0)}});
            fixture.bridge->MarkSceneDirty(SceneDirtyKind::Placement,SdfPath("/Instancer")); fixture.Render();
            const auto added=fixture.bridge->GetStats();
            Require(Stat(added,"lastPlacementTopologyAttached")==1 &&
                    Stat(added,"lastPlacementTopologyDetached")==0 &&
                    Stat(added,"lastDependencyPlacementsVisited")==1 &&
                    Stat(added,"lastInputMetadataPrototypesVisited")==1 &&
                    Stat(added,"lastCountRecordsVisited")==0,
                    "One attachment rebuilt unrelated dependencies or geometry counts");
            Require(Read<float>(fixture.color)==Read<float>(fresh.color),
                    "Offscreen attachment changed the visible image");
        }
        {
            Fixture fixture;
            fixture.scene->AddPrims({{SdfPath("/Proto"),HdPrimTypeTokens->mesh,InstancedMesh()},
                {SdfPath("/Instancer"),HdPrimTypeTokens->instancer,Instances({0,0,1})}});
            fixture.Render();
            fixture.scene->AddPrims({{SdfPath("/Instancer"),HdPrimTypeTokens->instancer,Instances({0,0,1},-.4f)}});
            fixture.bridge->MarkSceneDirty(SceneDirtyKind::Placement,SdfPath("/Instancer")); fixture.Render();
            const auto moved=fixture.bridge->GetStats();
            Require(Stat(moved,"lastPlacementRecordsVisited")==2 &&
                    Stat(moved,"lastPlacementTransformsUpdated")==2,
                    "Sparse source update missed a duplicate occurrence or visited an unrelated placement");
        }
        {
            Fixture fixture;
            fixture.scene->AddPrims({{SdfPath("/A"),HdPrimTypeTokens->mesh,Plane(-.5f)},
                {SdfPath("/B"),HdPrimTypeTokens->mesh,Plane(.5f)},
                {SdfPath("/Dome"),HdPrimTypeTokens->domeLight,Dome()}});
            fixture.Render(); const auto before=fixture.bridge->GetStats();
            fixture.scene->AddPrims({{SdfPath("/A"),HdPrimTypeTokens->mesh,Triangle(-.2f)}});
            fixture.bridge->MarkSceneDirtyBatch({
                {SceneDirtyKind::Prototype,{SdfPath("/A")},{}},
                {SceneDirtyKind::Placement,{SdfPath("/A")},{}}});
            fixture.Render(); const auto edited=fixture.bridge->GetStats();
            Require(Stat(edited,"topLevelSceneBuilds")==Stat(before,"topLevelSceneBuilds") &&
                    Stat(edited,"topLevelSceneCommits")==Stat(before,"topLevelSceneCommits")+1 &&
                    Stat(edited,"lastPrototypePathsUpdated")==1 &&
                    Stat(edited,"lastPrototypePlacementsRepointed")==1 &&
                    Stat(edited,"lastPlacementTransformsUpdated")==1 && Stat(edited,"triangleCount")==3,
                    "Combined prototype/placement edit rebuilt TLAS or updated unrelated placements");
            Fixture fresh;
            fresh.scene->AddPrims({{SdfPath("/A"),HdPrimTypeTokens->mesh,Triangle(-.2f)},
                {SdfPath("/B"),HdPrimTypeTokens->mesh,Plane(.5f)},
                {SdfPath("/Dome"),HdPrimTypeTokens->domeLight,Dome()}});
            fresh.Render();
            Require(Read<int>(fixture.prim)==Read<int>(fresh.prim) &&
                    Read<float>(fixture.color)==Read<float>(fresh.color),
                    "Targeted prototype repoint differs from fresh scene geometry/materials");
            fixture.scene->AddPrims({{SdfPath("/B"),HdPrimTypeTokens->mesh,Plane(.3f)}});
            fixture.bridge->MarkSceneDirty(SceneDirtyKind::Placement,SdfPath("/B")); fixture.Render();
            const auto replayed=fixture.bridge->GetStats();
            Require(Stat(replayed,"topLevelSceneBuilds")==Stat(before,"topLevelSceneBuilds") &&
                    Stat(replayed,"lastPrototypePathsUpdated")==1,
                    "Alternate bank lost preceding prototype edit replay");
            for(int i=0;i<2;++i) {
                fixture.bridge->MarkSceneDirty(SceneDirtyKind::Placement,SdfPath("/B")); fixture.Render();
            }
            const auto unchanged=fixture.bridge->GetStats();
            Require(Stat(unchanged,"lastPlacementTransformsUpdated")==0 &&
                    Stat(unchanged,"lastVisibilityPlacementsUpdated")==0 &&
                    Stat(unchanged,"lastPrototypePathsUpdated")==0 &&
                    Stat(unchanged,"lastPrototypePlacementsRepointed")==0,
                    "Unchanged edit committed transforms or exposed stale work counters");
        }
        {
            Fixture fixture;
            fixture.scene->AddPrims({{SdfPath("/Proto"),HdPrimTypeTokens->mesh,InstancedMesh()},
                {SdfPath("/Instancer"),HdPrimTypeTokens->instancer,Instances({0,0,1})}});
            fixture.Render(); const auto before=fixture.bridge->GetStats();
            PublishedPickHit initial;
            Require(fixture.prim.Capture().frame->pickScene->PickPixel(24,16,&initial) && initial.instanceId==2,
                    "Initial duplicate-index fixture did not identify right instance ordinal");
            fixture.scene->AddPrims({{SdfPath("/Instancer"),HdPrimTypeTokens->instancer,Instances({0,1,0})}});
            fixture.bridge->MarkSceneDirty(SceneDirtyKind::Placement,SdfPath("/Instancer")); fixture.Render();
            const auto reordered=fixture.bridge->GetStats(); PublishedPickHit reorderedHit;
            Require(fixture.prim.Capture().frame->pickScene->PickPixel(24,16,&reorderedHit) && reorderedHit.instanceId==1 &&
                    Stat(reordered,"topLevelSceneBuilds")==Stat(before,"topLevelSceneBuilds") &&
                    Stat(reordered,"lastPlacementTransformsUpdated")==0 &&
                    Stat(reordered,"placementTopologyFallbacks")==Stat(before,"placementTopologyFallbacks"),
                    "Duplicate source reorder rebuilt stable placements or kept stale picking ordinal");
            fixture.scene->AddPrims({{SdfPath("/Instancer"),HdPrimTypeTokens->instancer,Instances({0,1,0},-.4f)}});
            fixture.bridge->MarkSceneDirty(SceneDirtyKind::Prototype,SdfPath("/Instancer")); fixture.Render();
            const auto moved=fixture.bridge->GetStats();
            Require(Stat(moved,"topLevelSceneBuilds")==Stat(before,"topLevelSceneBuilds") &&
                    Stat(moved,"prototypeBuilds")==Stat(before,"prototypeBuilds") &&
                    Stat(moved,"lastPlacementTransformsUpdated")==2 &&
                    Stat(moved,"lastPlacementRecordsVisited")>=2,
                    "Instancer primvars touched BLAS or failed to update both duplicate occurrences");
            fixture.scene->AddPrims({{SdfPath("/Instancer"),HdPrimTypeTokens->instancer,Instances({0,1})}});
            fixture.bridge->MarkSceneDirty(SceneDirtyKind::Placement,SdfPath("/Instancer")); fixture.Render();
            const auto count=fixture.bridge->GetStats();
            Require(Stat(count,"instanceCount")==2 &&
                    Stat(count,"placementTopologyFallbacks")==Stat(before,"placementTopologyFallbacks") &&
                    Stat(count,"prototypeBuilds")==Stat(before,"prototypeBuilds") &&
                    Stat(count,"topLevelSceneBuilds")==Stat(before,"topLevelSceneBuilds") &&
                    Stat(count,"lastPlacementTopologyDetached")==1,
                    "Instance count reconciliation lost instances or rebuilt geometry");
            fixture.scene->AddPrims({{SdfPath("/Instancer"),HdPrimTypeTokens->instancer,Instances({})}});
            fixture.bridge->MarkSceneDirty(SceneDirtyKind::Placement,SdfPath("/Instancer")); fixture.Render();
            Require(Stat(fixture.bridge->GetStats(),"instanceCount")==0,
                    "Empty instance topology left surviving placements");
            fixture.scene->AddPrims({{SdfPath("/Instancer"),HdPrimTypeTokens->instancer,Instances({1,0})}});
            fixture.bridge->MarkSceneDirty(SceneDirtyKind::Placement,SdfPath("/Instancer")); fixture.Render();
            const auto restored=fixture.bridge->GetStats();
            Require(Stat(restored,"instanceCount")==2 &&
                    Stat(restored,"topLevelSceneBuilds")==Stat(before,"topLevelSceneBuilds") &&
                    Stat(restored,"prototypeBuilds")==Stat(before,"prototypeBuilds"),
                    "Zero-instance prototype activation rebuilt geometry or lost placements");
        }
        {
            Fixture fixture;
            fixture.scene->AddPrims({{SdfPath("/Proto"),HdPrimTypeTokens->mesh,InstancedMesh()},
                {SdfPath("/Instancer"),HdPrimTypeTokens->instancer,NestedInstances({0,1},false)},
                {SdfPath("/Outer"),HdPrimTypeTokens->instancer,NestedInstances({0,1},true)}});
            fixture.Render(); const auto before=fixture.bridge->GetStats();
            std::vector<PublishedPickHit> oldHits(Fixture::Size*Fixture::Size);
            std::vector<bool> hadHit(oldHits.size());
            {
                auto frame=fixture.prim.Capture().frame;
                for(unsigned y=0;y<Fixture::Size;++y) for(unsigned x=0;x<Fixture::Size;++x)
                    hadHit[y*Fixture::Size+x]=frame->pickScene->PickPixel(x,y,&oldHits[y*Fixture::Size+x]);
            }
            fixture.scene->AddPrims({{SdfPath("/Instancer"),HdPrimTypeTokens->instancer,NestedInstances({1,0},false)}});
            fixture.bridge->MarkSceneDirty(SceneDirtyKind::Placement,SdfPath("/Instancer")); fixture.Render();
            const auto reordered=fixture.bridge->GetStats(); unsigned checked=0;
            {
                auto frame=fixture.prim.Capture().frame;
                for(unsigned y=0;y<Fixture::Size;++y) for(unsigned x=0;x<Fixture::Size;++x) {
                    const auto i=y*Fixture::Size+x; if(!hadHit[i]) continue;
                    PublishedPickHit hit;
                    Require(frame->pickScene->PickPixel(x,y,&hit) && hit.worldPoint==oldHits[i].worldPoint &&
                        hit.instanceId==(oldHits[i].instanceId^1),
                        "Nested source-chain reorder lost geometry or retained stale mixed-radix ordinal");
                    ++checked;
                }
            }
            Require(checked>0 && Stat(reordered,"instanceCount")==4 &&
                Stat(reordered,"topLevelSceneBuilds")==Stat(before,"topLevelSceneBuilds") &&
                Stat(reordered,"lastPlacementTransformsUpdated")==0,
                "Nested stable-chain reorder rebuilt TLAS or transformed unchanged placements");
            fixture.scene->AddPrims({{SdfPath("/Outer"),HdPrimTypeTokens->instancer,NestedInstances({0},true)}});
            fixture.bridge->MarkSceneDirty(SceneDirtyKind::Placement,SdfPath("/Outer")); fixture.Render();
            const auto count=fixture.bridge->GetStats();
            Require(Stat(count,"instanceCount")==2 &&
                Stat(count,"placementTopologyFallbacks")==Stat(before,"placementTopologyFallbacks") &&
                Stat(count,"prototypeBuilds")==Stat(before,"prototypeBuilds") &&
                Stat(count,"topLevelSceneBuilds")==Stat(before,"topLevelSceneBuilds"),
                "Nested count reconciliation lost child placements or rebuilt geometry");
        }
        {
            Fixture fixture;
            fixture.scene->AddPrims({{SdfPath("/Proto"),HdPrimTypeTokens->mesh,InstancedMesh()},
                {SdfPath("/Instancer"),HdPrimTypeTokens->instancer,NestedInstances({0,1},false)},
                {SdfPath("/Outer"),HdPrimTypeTokens->instancer,NestedInstances({0,1},true)},
                {SdfPath("/Dome"),HdPrimTypeTokens->domeLight,Dome()}});
            fixture.Render();
            auto oldFrame=fixture.prim.Capture().frame;
            PublishedPickHit oldHit; bool hadOld=oldFrame->pickScene->PickPixel(16,16,&oldHit);
            fixture.scene->AddPrims({{SdfPath("/Instancer"),HdPrimTypeTokens->instancer,NestedInstances({0,1},false,-.3f)}});
            fixture.bridge->MarkSceneDirty(SceneDirtyKind::Placement,SdfPath("/Instancer")); fixture.Render();
            const auto updated=fixture.bridge->GetStats();
            Require(Stat(updated,"lastPlacementRecordsVisited")==2 &&
                    Stat(updated,"lastPlacementTransformsUpdated")==2,
                    "Nested source update did not visit exactly its dependent descendants");
            Fixture fresh;
            fresh.scene->AddPrims({{SdfPath("/Proto"),HdPrimTypeTokens->mesh,InstancedMesh()},
                {SdfPath("/Instancer"),HdPrimTypeTokens->instancer,NestedInstances({0,1},false,-.3f)},
                {SdfPath("/Outer"),HdPrimTypeTokens->instancer,NestedInstances({0,1},true)},
                {SdfPath("/Dome"),HdPrimTypeTokens->domeLight,Dome()}});
            fresh.Render();
            Require(Read<float>(fixture.color)==Read<float>(fresh.color),
                    "Nested sparse transform composition differs from a fresh render");
            PublishedPickHit retained;
            Require(oldFrame->pickScene->PickPixel(16,16,&retained)==hadOld &&
                    (!hadOld || retained.worldPoint==oldHit.worldPoint),
                    "Sparse placement edit modified a retained frame");
        }
        {
            GfMatrix4d root(1); root.SetScale(GfVec3d(.5,.8,1)); root.SetTranslateOnly(GfVec3d(.2,.3,0));
            // The same copies of a plain mesh with the root's transform.
            auto expected=[&](float first) {
                Fixture plain;
                plain.scene->AddPrims({{SdfPath("/Proto"),HdPrimTypeTokens->mesh,HdOverlayContainerDataSource::New(
                        InstancedBy("/Instancer","/Proto"),Xform(root),Plane())},
                    {SdfPath("/Instancer"),HdPrimTypeTokens->instancer,Instances({0,1},first)},
                    {SdfPath("/Dome"),HdPrimTypeTokens->domeLight,Dome()}});
                plain.Render(); return Read<float>(plain.color);
            };
            Fixture fixture;
            fixture.scene->AddPrims({{SdfPath("/Proto"),TfToken(),HdOverlayContainerDataSource::New(
                    InstancedBy("/Instancer","/Proto"),Xform(root))},
                {SdfPath("/Proto/Native"),HdPrimTypeTokens->instancer,NativeInstancer(root)},
                {SdfPath("/Proto/Native/Card"),HdPrimTypeTokens->mesh,HdOverlayContainerDataSource::New(
                    InstancedBy("/Proto/Native","/Proto/Native/Card"),Xform(GfMatrix4d(1)),Plane())},
                {SdfPath("/Instancer"),HdPrimTypeTokens->instancer,Instances({0,1})},
                {SdfPath("/Dome"),HdPrimTypeTokens->domeLight,Dome()}});
            fixture.Render();
            Require(Read<float>(fixture.color)==expected(-.5f),
                    "A native instance listed as a prototype does not get its transform once");
            fixture.scene->AddPrims({{SdfPath("/Instancer"),HdPrimTypeTokens->instancer,Instances({0,1},-.4f)}});
            fixture.bridge->MarkSceneDirty(SceneDirtyKind::Placement,SdfPath("/Instancer")); fixture.Render();
            Require(Stat(fixture.bridge->GetStats(),"lastPlacementRecordsVisited")==1 &&
                    Read<float>(fixture.color)==expected(-.4f),
                    "A moved copy of a native instance listed as a prototype differs from a fresh scene");
        }
        {
            // The displayed scene has a name that lasts until it is edited: a device measures it once.
            Fixture fixture;
            fixture.scene->AddPrims({{SdfPath("/Plane"),HdPrimTypeTokens->mesh,Plane()},
                {SdfPath("/Dome"),HdPrimTypeTokens->domeLight,Dome()}});
            fixture.Render();
            const uint64_t first=PlacementCheck::SceneState(*fixture.bridge);
            fixture.camera.worldToView.SetTranslate(GfVec3d(.1,0,-3)); fixture.Render();
            const uint64_t moved=PlacementCheck::SceneState(*fixture.bridge);
            fixture.scene->AddPrims({{SdfPath("/Plane"),HdPrimTypeTokens->mesh,Plane(.2f)}});
            fixture.bridge->MarkSceneDirty(SceneDirtyKind::Placement,SdfPath("/Plane")); fixture.Render();
            const uint64_t edited=PlacementCheck::SceneState(*fixture.bridge);
            fixture.bridge->MarkSceneDirty(SceneDirtyKind::Prototype,SdfPath("/Plane")); fixture.Render();
            const uint64_t again=PlacementCheck::SceneState(*fixture.bridge);
            Require(first!=0 && moved==first,"A camera move does not keep the state of the scene");
            Require(edited!=0 && edited!=moved && again!=0 && again!=edited,
                    "An edit does not give the scene another state");
        }
        std::cout << "Dependency-local prototype and placement tests passed\n";
        return 0;
    } catch(std::exception const& error) { std::cerr << error.what() << '\n'; return 1; }
}
