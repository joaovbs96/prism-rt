#include "integration_fixture.h"
#include "hydra/task_delegate.h"
#include <pxr/base/tf/diagnosticMgr.h>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <vector>

int RunCoverageIntegrationTests() {
    using namespace prism::hydra;
    using namespace prism::hydra::test;
    using namespace pxr;
    try {
        PrismTaskDelegate delegate;
        delegate.SetTerminalSceneIndex(HdRetainedSceneIndex::New());
        const TfToken visibility("domeLightCameraVisibility");
        Require(delegate.GetRenderSetting(visibility)==VtValue(true),"Dome visibility default is not true");
        delegate.SetRenderSetting(visibility,VtValue(false));
        Require(delegate.GetRenderSetting(visibility)==VtValue(false),"Standard dome visibility setting ignored");
        {
            Fixture fixture;
            fixture.scene->AddPrims({{SdfPath("/Dome"),HdPrimTypeTokens->domeLight,Dome()}});
            fixture.Render();
            const auto visible=Read<float>(fixture.color);
            for(float component:visible) Require(component==1,"Default visible dome changed RGBA");
            auto settings=fixture.bridge->GetSettings(); settings.domeLightCameraVisibility=false;
            fixture.bridge->SetSettings(settings); fixture.Preview();
            for(float component:Read<float>(fixture.color))
                Require(component==0,"Hidden dome primary miss is not black transparent in preview");
            fixture.Render();
            for(float component:Read<float>(fixture.color))
                Require(component==0,"Hidden dome primary miss is not black transparent at full resolution");
        }
        {
            Fixture fixture;
            fixture.scene->AddPrims({{SdfPath("/Mesh"),HdPrimTypeTokens->mesh,Plane()}});
            fixture.Render(); const auto rgba=Read<float>(fixture.color);
            bool fractional=false,opaque=false,empty=false;
            for(size_t pixel=0;pixel<rgba.size()/4;++pixel) {
                const float alpha=rgba[pixel*4+3];
                fractional|=alpha>0 && alpha<1; opaque|=alpha==1; empty|=alpha==0;
                if(alpha==0) Require(rgba[pixel*4]==0 && rgba[pixel*4+1]==0 && rgba[pixel*4+2]==0,
                                     "No-dome escaped RGB is nonzero");
            }
            Require(fractional && opaque && empty,"Silhouette does not accumulate fractional coverage");
        }
        {
            Fixture fixture;
            fixture.scene->AddPrims({{SdfPath("/Mesh"),HdPrimTypeTokens->mesh,Plane()},
                                     {SdfPath("/Dome"),HdPrimTypeTokens->domeLight,Dome()}});
            fixture.Render(); const auto visible=Read<float>(fixture.color);
            auto settings=fixture.bridge->GetSettings(); settings.domeLightCameraVisibility=false;
            fixture.bridge->SetSettings(settings); fixture.Render();
            const auto hidden=Read<float>(fixture.color);
            const size_t center=(Fixture::Size/2*Fixture::Size+Fixture::Size/2)*4;
            Require(hidden[center+3]==1 && hidden[center]>0,"Hidden dome no longer lights accepted surfaces");
            for(int channel=0;channel<3;++channel)
                Require(hidden[center+channel]==visible[center+channel],"Dome camera toggle changed secondary lighting");
            fixture.scene->AddPrims({{SdfPath("/Mesh"),HdPrimTypeTokens->mesh,Plane(0,.5f)}});
            fixture.bridge->MarkSceneDirty(SceneDirtyKind::Prototype,SdfPath("/Mesh")); fixture.Render();
            const auto cutout=Read<float>(fixture.color);
            Require(cutout[center+3]>.2f && cutout[center+3]<.8f,
                    "Stochastic display-opacity cutout has opaque primary coverage");
        }
        {
            // The denoised colour of a hidden dome: the denoiser filters the
            // premultiplied RGB and keeps the coverage alpha, so its RGB is
            // bounded by the coverage. Empty pixels stay black; partly
            // covered ones keep at most their alpha or their own noisy RGB;
            // opaque ones may differ from the noisy colour.
            Fixture fixture;
            fixture.scene->AddPrims({{SdfPath("/Mesh"),HdPrimTypeTokens->mesh,Plane()},
                                     {SdfPath("/Dome"),HdPrimTypeTokens->domeLight,Dome()}});
            auto settings=fixture.bridge->GetSettings();
            settings.domeLightCameraVisibility=false; settings.denoise=true; settings.samples=8;
            settings.denoiseInterval=1;
            fixture.bridge->SetSettings(settings);
            fixture.Prepare(); fixture.thread.StartRender();
            Wait([&]{ auto stats=fixture.bridge->GetStats();
                      return fixture.bridge->IsConverged() && Stat(stats,"denoisedSamples")==8; },
                 "The hidden-dome denoise did not finish");
            fixture.thread.StopRender();
            const auto noisy=Read<float>(fixture.color);
            const auto shown=fixture.color.CapturePresentation();
            Require(shown.pixels && shown.pixels->size()==noisy.size()*sizeof(float),"No denoised presentation");
            std::vector<float> denoised(noisy.size());
            std::memcpy(denoised.data(),shown.pixels->data(),shown.pixels->size());
            bool empty=false,changed=false;
            for(size_t pixel=0;pixel<noisy.size()/4;++pixel) {
                const float alpha=noisy[pixel*4+3];
                Require(denoised[pixel*4+3]==alpha,"Denoising changed the coverage alpha");
                float limit=alpha;
                for(int c=0;c<3;++c) limit=std::max(limit,noisy[pixel*4+c]);
                for(int c=0;c<3;++c) {
                    changed|=denoised[pixel*4+c]!=noisy[pixel*4+c];
                    if(alpha==0) Require(denoised[pixel*4+c]==0,"Denoised colour leaked into an empty pixel");
                    else if(alpha<1) Require(denoised[pixel*4+c]<=limit,
                                             "Denoised colour exceeds a partly covered pixel's coverage");
                }
                empty|=alpha==0;
            }
            Require(empty && changed,"The hidden-dome denoise fixture has no empty pixel or was not denoised");
        }
        {
            // usdview's default dome light is an engine prim; it lights a scene
            // and is applied whatever lights the scene has: it adds to them.
            const SdfPath engineDome("/_UsdImaging_Test_0/lights/light_1");
            const SdfPath cameraLight("/_UsdImaging_Test_0/lights/light_0");
            const size_t center=(Fixture::Size/2*Fixture::Size+Fixture::Size/2)*4;
            enum Lights { EngineDome=1, StageDome=2, CameraLight=4, StageDistant=8 };
            auto litCenter=[&](int lights) {
                Fixture fixture;
                HdRetainedSceneIndex::AddedPrimEntries prims{{SdfPath("/Mesh"),HdPrimTypeTokens->mesh,Plane()}};
                if(lights&EngineDome) prims.push_back({engineDome,HdPrimTypeTokens->domeLight,Dome({},1)});
                if(lights&StageDome) prims.push_back({SdfPath("/Dome"),HdPrimTypeTokens->domeLight,Dome({},3)});
                if(lights&CameraLight) prims.push_back({cameraLight,HdPrimTypeTokens->distantLight,Dome({},3)});
                if(lights&StageDistant) prims.push_back({SdfPath("/Sun"),HdPrimTypeTokens->distantLight,Dome({},3)});
                fixture.scene->AddPrims(prims); fixture.Render();
                auto rgba=Read<float>(fixture.color);
                return std::vector<float>(rgba.begin()+center,rgba.begin()+center+4);
            };
            const auto none=litCenter(0), engineOnly=litCenter(EngineDome);
            Require(none[0]==0,"A scene without lights is lit");
            Require(engineOnly[0]>0,"The default dome does not light a scene without lights");
            const auto stageDome=litCenter(StageDome), stageDomeAndEngine=litCenter(StageDome|EngineDome);
            Require(stageDome[0]>engineOnly[0]*1.5f,"Test stage dome is not brighter than the default dome");
            const auto sun=litCenter(StageDistant), sunAndEngine=litCenter(StageDistant|EngineDome);
            Require(sun[0]>0,"The test scene's own light does not light it");
            for(int channel=0;channel<3;++channel) {
                Require(stageDomeAndEngine[channel]>stageDome[channel],
                        "The default dome does not add to the scene's own dome");
                Require(sunAndEngine[channel]>sun[channel],
                        "The default dome does not add to the scene's own light");
            }
            // usdview's camera light is not the scene's light: the dome still applies.
            const auto camera=litCenter(CameraLight), cameraAndEngine=litCenter(CameraLight|EngineDome);
            Require(cameraAndEngine[0]>camera[0],"The camera light stops the default dome");
        }
        std::cout << "Primary coverage integration tests passed\n";
        return 0;
    } catch(std::exception const& error) { std::cerr << error.what() << '\n'; return 1; }
}

// usdview's default dome names a texture by absolute path. One that does not
// resolve or cannot be read lights and shows a white dome, warned once across
// snapshot rebuilds.
int RunDefaultDomeTextureTests() {
    using namespace prism::hydra;
    using namespace prism::hydra::test;
    using namespace pxr;
    try {
        struct Warnings final : TfDiagnosticMgr::Delegate {
            Warnings() { TfDiagnosticMgr::GetInstance().AddDelegate(this); }
            ~Warnings() override { TfDiagnosticMgr::GetInstance().RemoveDelegate(this); }
            void IssueError(TfError const&) override {}
            void IssueFatalError(TfCallContext const&,std::string const&) override {}
            void IssueStatus(TfStatus const&) override {}
            void IssueWarning(TfWarning const& warning) override {
                std::lock_guard lock(mutex); messages.push_back(warning.GetCommentary());
            }
            size_t Count(std::string const& text) {
                std::lock_guard lock(mutex); size_t n=0;
                for(auto const& message:messages) n+=message.find(text)!=std::string::npos;
                return n;
            }
            std::mutex mutex; std::vector<std::string> messages;
        };
        const std::filesystem::path directory=std::filesystem::temp_directory_path()/"prism_default_dome_texture_test";
        std::filesystem::create_directories(directory);
        const std::filesystem::path unreadable=directory/"not_an_image.hdr";
        { std::ofstream file(unreadable,std::ios::binary); file<<"not an image"; }
        const SdfPath engineDome("/_UsdImaging_Test_0/lights/light_1");
        const size_t center=(Fixture::Size/2*Fixture::Size+Fixture::Size/2)*4;
        for(std::string const& texture:{(directory/"missing.hdr").generic_string(),unreadable.generic_string()}) {
            Warnings warnings;
            Fixture fixture;
            fixture.scene->AddPrims({{SdfPath("/Mesh"),HdPrimTypeTokens->mesh,Plane()},
                                     {engineDome,HdPrimTypeTokens->domeLight,Dome(texture)}});
            fixture.Render();
            const auto first=Read<float>(fixture.color);
            auto rebuilds=[&]{ auto stats=fixture.bridge->GetStats();
                               return Stat(stats,"snapshotBuilds")+Stat(stats,"environmentInvalidations"); };
            const int64_t builds=rebuilds();
            fixture.bridge->MarkSceneDirty(SceneDirtyKind::Environment,engineDome); fixture.Render();
            Require(rebuilds()>builds,"The dome edit did not rebuild the dome");
            const auto rgba=Read<float>(fixture.color);
            Require(rgba[center]>0,"A default dome whose texture fails does not light the scene");
            Require(rgba[0]==1 && rgba[1]==1 && rgba[2]==1 && rgba[3]==1,
                    "A default dome whose texture fails is not a visible white dome");
            Require(first[0]==rgba[0],"The rebuilt dome differs");
            Require(warnings.Count("dome texture")==1,"A failing dome texture is not warned exactly once");
        }
        std::filesystem::remove_all(directory);
        std::cout << "Default dome texture tests passed\n";
        return 0;
    } catch(std::exception const& error) { std::cerr << error.what() << '\n'; return 1; }
}
