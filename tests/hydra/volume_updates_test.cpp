// Transform and visibility edits in a scene with a volume: the volume's own
// and its ancestors' build the scene again, the others keep it, as does a mesh
// added or removed beside the volume. Each image must equal a new scene's, and
// the primId AOV never names the volume.
#include "integration_fixture.h"
#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <pxr/imaging/hd/visibilitySchema.h>
#include <pxr/imaging/hd/volumeFieldBindingSchema.h>
#include <pxr/imaging/hd/volumeFieldSchema.h>
#include <iostream>

namespace {
using namespace pxr;
using namespace prism::hydra;
using namespace prism::hydra::test;
// A plane beside a group that holds the volume.
struct State { float plane=.5f, group=-.5f, volume=0; bool groupVisible=true, beside=false; };
HdContainerDataSourceHandle Placement(float offset,bool visible=true) {
    GfMatrix4d matrix(1); matrix.SetTranslate(GfVec3d(offset,0,0));
    return HdRetainedContainerDataSource::New(
        HdXformSchemaTokens->xform,HdXformSchema::Builder().SetMatrix(
            HdRetainedTypedSampledDataSource<GfMatrix4d>::New(matrix)).Build(),
        HdVisibilitySchemaTokens->visibility,HdVisibilitySchema::Builder().SetVisibility(
            HdRetainedTypedSampledDataSource<bool>::New(visible)).Build());
}
const SdfPath Beside("/Group/Beside");
HdRetainedSceneIndex::AddedPrimEntries Scene(State const& state,std::string const& file) {
    const SdfPath volume("/Group/Volume"),density("/Group/Volume/density");
    auto binding=HdRetainedContainerDataSource::New(TfToken("density"),
        HdRetainedTypedSampledDataSource<SdfPath>::New(density));
    auto field=HdVolumeFieldSchema::Builder()
        .SetFilePath(HdRetainedTypedSampledDataSource<SdfAssetPath>::New(SdfAssetPath(file,file)))
        .SetFieldName(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken("density"))).Build();
    HdRetainedSceneIndex::AddedPrimEntries prims{{SdfPath("/Plane"),HdPrimTypeTokens->mesh,Plane(state.plane)},
        {SdfPath("/Group"),TfToken("xform"),Placement(state.group,state.groupVisible)},
        {volume,HdPrimTypeTokens->volume,HdOverlayContainerDataSource::New(Placement(state.volume),
            HdRetainedContainerDataSource::New(HdVolumeFieldBindingSchemaTokens->volumeFieldBinding,binding))},
        {density,TfToken("openvdbAsset"),
            HdRetainedContainerDataSource::New(HdVolumeFieldSchemaTokens->volumeField,field)},
        {SdfPath("/Dome"),HdPrimTypeTokens->domeLight,Dome()}};
    if(state.beside) prims.push_back({Beside,HdPrimTypeTokens->mesh,Plane(-.9f)});
    return prims;
}
struct VolumeFixture : Fixture {
    VolumeFixture(State const& state,std::string const& file) {
        auto settings=bridge->GetSettings(); settings.metersPerUnit=1; bridge->SetSettings(settings);
        scene->AddPrims(Scene(state,file)); Render();
    }
};
}

int RunVolumeUpdateTests(std::string const& file) {
    try {
        State state;
        VolumeFixture fixture(state,file);
        auto image=Read<float>(fixture.color);
        auto compare=[&] {
            VolumeFixture fresh(state,file);
            auto edited=Read<float>(fixture.color);
            Require(edited!=image,"The edit is not in the image");
            Require(edited==Read<float>(fresh.color),"The edited scene differs from a new one");
            image=std::move(edited);
        };
        auto edit=[&](SdfPath const& path,bool rebuilds) {
            const auto before=fixture.bridge->GetStats();
            for(auto const& entry:Scene(state,file))
                if(entry.primPath==path) fixture.scene->AddPrims({entry});
            fixture.bridge->MarkSceneDirty(SceneDirtyKind::Placement,path); fixture.Render();
            const auto after=fixture.bridge->GetStats();
            Require(Stat(after,"snapshotBuilds")==Stat(before,"snapshotBuilds")+rebuilds &&
                    Stat(after,"reusedSnapshotBuilds")==Stat(before,"reusedSnapshotBuilds")+!rebuilds,
                    rebuilds ? "An edit of the volume or its parent kept the scene"
                             : "An edit beside the volume rebuilt the scene");
            compare();
        };
        auto beside=[&](bool present) {
            const auto before=fixture.bridge->GetStats();
            state.beside=present;
            if(present) fixture.scene->AddPrims({{Beside,HdPrimTypeTokens->mesh,Plane(-.9f)}});
            else fixture.scene->RemovePrims({Beside});
            const TfToken mesh=HdPrimTypeTokens->mesh;
            fixture.bridge->MarkSceneDirtyBatch({{SceneDirtyKind::Structure,{Beside},{},
                {{present ? StructuralChange::Operation::Add : StructuralChange::Operation::Remove,Beside,
                  present ? TfToken() : mesh,present ? mesh : TfToken()}}}});
            fixture.Render();
            Require(Stat(fixture.bridge->GetStats(),"topLevelSceneBuilds")==Stat(before,"topLevelSceneBuilds"),
                    "A mesh added or removed beside the volume rebuilt the scene");
            compare();
        };
        const SdfPath plane("/Plane"),group("/Group"),volume("/Group/Volume");
        state.plane=.8f; edit(plane,false);
        state.group=-.2f; edit(group,true);
        state.volume=.3f; edit(volume,true);
        const auto ids=Read<int>(fixture.prim);
        state.groupVisible=false; edit(group,true);
        Require(Read<int>(fixture.prim)==ids,"The primId AOV changes with the volume");
        state.plane=.4f; edit(plane,false);
        state.groupVisible=true; edit(group,true);
        beside(true);
        state.plane=.7f; edit(plane,false);
        beside(false);
        state.plane=.5f; edit(plane,false);
        beside(true);
        state.volume=.1f; edit(volume,true);
        std::cout << "Volume update tests passed\n";
        return 0;
    } catch(std::exception const& error) { std::cerr << error.what() << '\n'; return 1; }
}
