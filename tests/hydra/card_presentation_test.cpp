// Previews that stay on the graphics card (prism:hydra:gpuPresentation) in viewports that draw with the
// platform's Hgi, without a window. Each preview copied on the card is compared with what Map returns
// for it (PRISM_TEST_PRESENTATION=1), the finished pictures with those of a host that keeps none.
#include "hgi_objects.h"
#include "viewport_highlight.h"

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/range1d.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/tf/setenv.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/gprim.h>
#include <pxr/usd/usdLux/domeLight.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const TfToken kPresentation("prism:hydra:gpuPresentation"), kDevice("prism:device:type");
const VtValue kOnCard(true), kThroughHost(false);
const TfToken kPrism("HdPrismRendererPlugin"), kStorm("HdStormRendererPlugin");
// Of a preview on the card against the one Map gives, relative.
constexpr double kLargestColour = 1e-3, kLargestDepth = 1e-5;
constexpr size_t kMemories = 3; // that the pictures of one size take turns in
const char* const kLightStep = "a light edited between moves";

void Require(bool condition, std::string const& message)
{
    if (!condition) throw std::runtime_error(message);
}

class Viewport {
public:
    Viewport(UsdStageRefPtr const& stage, std::string const& camera, std::string const& device, VtValue presentation)
        : m_stage(stage), m_device(device), m_presentation(std::move(presentation))
    {
        const GfCamera view =
            UsdGeomCamera(stage->GetPrimAtPath(SdfPath(camera))).GetCamera(UsdTimeCode::EarliestTime());
        m_transform = view.GetTransform();
        // The scene's own range is so wide that every depth is 1.
        m_frustum = view.GetFrustum();
        m_frustum.SetNearFar(GfRange1d(100, 3000));
        m_projection = m_frustum.ComputeProjectionMatrix();
        UsdImagingGLEngine::Parameters parameters;
        parameters.rendererPluginId = kPrism;
        m_engine = std::make_unique<UsdImagingGLEngine>(parameters);
        m_params.enableSceneMaterials = true;
        m_params.enableSceneLights = true;
        Resize(480, 360);
        Prism();
    }
    void Prism()
    {
        Require(m_engine->SetRendererPlugin(kPrism) && m_engine->GetCurrentRendererId() == kPrism, "no PrismRT");
        // A new renderer presents again, which needs a window, and has lost the size.
        m_engine->SetEnablePresentation(false);
        Resize(m_width, m_height);
        Set(kDevice, VtValue(TfToken(m_device)));
        Set(TfToken("prism:sampling:samples"), VtValue(4));
        Set(TfToken("prism:sampling:seed"), VtValue(1));
        Set(TfToken("prism:sampling:adaptiveThreshold"), VtValue(0.0f));
        Set(TfToken("prism:denoise:enabled"), VtValue(false));
        Set(TfToken("prism:preview:maxDimension"), VtValue(200));
        Set(kPresentation, m_presentation);
        m_engine->SetRendererAovs({HdAovTokens->color});
    }
    void Storm()
    {
        Require(m_engine->SetRendererPlugin(kStorm) && m_engine->GetCurrentRendererId() == kStorm, "no Storm");
        m_engine->SetEnablePresentation(false);
        Resize(m_width, m_height);
        m_engine->SetRendererAovs({HdAovTokens->color});
    }
    void Set(TfToken const& name, VtValue const& value) { m_engine->SetRendererSetting(name, value); }
    void Resize(int width, int height)
    {
        m_width = width;
        m_height = height;
        m_engine->SetRenderViewport(GfVec4d(0, 0, width, height));
    }
    void Select(SdfPathVector const& paths)
    {
        m_engine->SetSelectionColor(GfVec4f(1, 1, 0, 0.5f));
        m_engine->SetSelected(paths);
        m_params.highlight = !paths.empty();
    }
    void Draw() { m_engine->Render(m_stage->GetPseudoRoot(), m_params); }
    // The Hgi objects that this many draws of a finished picture make.
    uint64_t ObjectsMade(int draws)
    {
        auto draw = [&](int count) {
            for (int i = 0; i < count; ++i) Draw();
        };
        draw(3);
        return HgiObjectsMade(m_engine->GetHgi(), [&] { draw(draws); });
    }
    // Draws the next view of the move.
    void Move()
    {
        const double turn = 4.0 * std::sin(0.2 * ++m_step);
        const GfMatrix4d turned = GfMatrix4d().SetRotate(GfRotation(GfVec3d::YAxis(), turn)) * m_transform;
        m_engine->SetCameraState(turned.GetInverse(), m_projection);
        Draw();
    }
    // The finished picture of the scene's own view: what Map returns, then what the viewport shows.
    std::vector<float> Finish()
    {
        m_engine->SetCameraState(m_transform.GetInverse(), m_projection);
        const auto limit = std::chrono::steady_clock::now() + std::chrono::minutes(5);
        do {
            Draw();
            Require(std::chrono::steady_clock::now() < limit, "the render did not converge");
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } while (!m_engine->IsConverged() || Statistic("devicePreparing") == "1" ||
                 Statistic("prismGpuPreview") == "1");
        HdRenderBuffer* buffer = m_engine->GetAovRenderBuffer(HdAovTokens->color);
        Require(buffer && buffer->GetFormat() == HdFormatFloat32Vec4, "no float colour");
        auto const* pixels = static_cast<const float*>(buffer->Map());
        std::vector<float> picture;
        if (pixels) picture.assign(pixels, pixels + size_t(buffer->GetWidth()) * buffer->GetHeight() * 4);
        buffer->Unmap();
        const std::vector<float> shown = Shown();
        Require(picture.size() == shown.size(), "no picture of the view's size");
        picture.insert(picture.end(), shown.begin(), shown.end());
        return picture;
    }
    std::vector<float> Shown()
    {
        std::vector<float> shown = ShownPicture(*m_engine, m_width, m_height);
        Require(!shown.empty(), "the viewport shows no float colour of its size");
        return shown;
    }
    // Compares the highlight of each prim in the finished picture with what clicks select; the number of
    // pixels that were compared inside the prims.
    int CompareHighlights(SdfPathVector const& prims)
    {
        const TfToken outline("prism:selection:outline");
        Select({});
        Finish();
        const std::vector<float> plain = Shown();
        int selected = 0;
        for (SdfPath const& prim : prims) {
            Select({prim});
            Set(outline, VtValue(false));
            Draw();
            const std::vector<float> filled = Shown();
            const HighlightedPixels pixels = CompareHighlight(*m_engine, m_stage->GetPseudoRoot(), m_params, m_frustum,
                                                              m_width, m_height, prim, plain, filled);
            Set(outline, VtValue(true));
            Draw();
            const int outlined = WrongOutlinePixels(plain, filled, Shown(), m_width, m_height, 2);
            std::cout << prim << ": " << pixels.selected << " pixels, " << pixels.wrong << " wrong, " << outlined
                      << " wrong with the outline" << std::endl;
            Require(pixels.wrong == 0, "the highlight of " + prim.GetString() + " is not where clicks select it");
            Require(outlined == 0, "the outline of " + prim.GetString() + " is not around it");
            selected += pixels.selected;
        }
        Select({});
        return selected;
    }
    std::string Statistic(char const* name) const
    {
        const VtDictionary stats = m_engine->GetRenderStats();
        auto const found = stats.find(name);
        return found == stats.end() ? std::string() : TfStringify(found->second);
    }
    int64_t Copies() const { return std::atoll(Statistic("presentationCardCopies").c_str()); }
    std::string Path() const
    {
        return Statistic("presentationPath") + " (" + Statistic("presentationFallbackReason") + "), " +
            Statistic("presentationCardPreviews") + " kept, " + Statistic("presentationCardCopies") + " copied, on " +
            Statistic("prismDevice");
    }
    // Moves until `count` more previews were copied on the card.
    void MoveOnCard(int count, std::string const& when)
    {
        const int64_t before = Copies();
        const auto limit = std::chrono::steady_clock::now() + std::chrono::minutes(4);
        while (Copies() < before + count) {
            Require(std::chrono::steady_clock::now() < limit, when + ": no preview on the card: " + Path());
            Move();
        }
    }

private:
    UsdStageRefPtr m_stage;
    std::string m_device;
    VtValue m_presentation;
    std::unique_ptr<UsdImagingGLEngine> m_engine;
    UsdImagingGLRenderParams m_params;
    GfFrustum m_frustum;
    GfMatrix4d m_transform, m_projection;
    int m_width = 0, m_height = 0, m_step = 0;
};

// The comparisons the viewport tasks wrote; the number of them.
int CheckComparisons(char const* file)
{
    std::fflush(stderr);
    std::FILE* lines = std::fopen(file, "r");
    Require(lines != nullptr, "no file with the comparisons");
    int compared = 0, wrong = 0;
    double colour = 0, depth = 0;
    std::string step;
    std::set<unsigned long long> memories; // of the pictures while a light was edited
    char line[4096];
    while (std::fgets(line, sizeof(line), lines)) {
        std::cout << line;
        if (line[0] == '-') step = std::string(line + 2, std::strcspn(line + 2, "\n"));
        unsigned width = 0, height = 0, colourAbove = 0, depthAbove = 0;
        unsigned long long memory = 0;
        double c = 0, d = 0;
        if (std::sscanf(line,
                        "card preview %ux%u: largest difference %lg (%u above) colour, %lg (%u above) depth, "
                        "memory %llu",
                        &width, &height, &c, &colourAbove, &d, &depthAbove, &memory) != 7)
            continue;
        ++compared;
        colour = std::max(colour, c);
        depth = std::max(depth, d);
        // Below 0: the card did not give the picture to compare with.
        wrong += !(c >= 0 && c <= kLargestColour && d >= 0 && d <= kLargestDepth);
        if (step == kLightStep) memories.insert(memory);
    }
    std::fclose(lines);
    std::cout << "compared " << compared << " previews; largest difference " << colour << " colour, " << depth
              << " depth; " << memories.size() << " pieces of memory while a light was edited\n";
    Require(wrong == 0, std::to_string(wrong) + " previews on the card differ from those that Map gives");
    Require(!memories.empty() && memories.size() <= kMemories,
            std::to_string(memories.size()) + " pieces of memory for the pictures while a light was edited");
    return compared;
}

} // namespace

int main(int argc, char** argv)
{
    // <device> <scene> <camera> <file for the comparisons> <cache folder, emptied first>
    if (argc != 6) return 2;
    const std::string device = argv[1], camera = argv[3];
    std::string step;
    try {
        Require(std::freopen(argv[4], "w", stderr) != nullptr, "cannot write the comparisons");
        // The kernels compile while the camera moves.
        std::filesystem::remove_all(argv[5]);
        TfSetenv("PRISM_CACHE_DIR", argv[5]);
        const UsdStageRefPtr stage = UsdStage::Open(argv[2]);
        Require(bool(stage), "cannot open the scene");
        SdfPathVector meshes;
        for (UsdPrim const& prim : stage->Traverse())
            if (prim.IsA<UsdGeomGprim>()) meshes.push_back(prim.GetPath());
        auto begin = [&](char const* name) {
            std::cout << "- " << (step = name) << std::endl;
            std::fprintf(stderr, "- %s\n", name);
        };
        auto same = [&](std::vector<float> const& a, std::vector<float> const& b) {
            Require(a == b, "the finished picture is not the one of a host that keeps no preview on the card");
        };

        // First, while no kernel is compiled yet.
        begin("from the CPU to the graphics card during a move");
        auto view = std::make_unique<Viewport>(stage, camera, "cpu", kOnCard);
        for (int i = 0; i < 10; ++i) view->Move();
        Require(view->Copies() == 0, "a preview of the CPU stayed on the card");
        view->Set(kDevice, VtValue(TfToken(device)));
        view->Move();
        Require(view->Copies() == 0, "the kernels were compiled already");
        view->MoveOnCard(10, step);
        const std::vector<float> finished = view->Finish();
        {
            Viewport host(stage, camera, device, kThroughHost);
            for (int i = 0; i < 10; ++i) host.Move();
            same(finished, host.Finish());
            Require(host.Copies() == 0, "a preview stayed on the card with the setting off");
        }

        begin("the setting switched during a move");
        view.reset();
        view = std::make_unique<Viewport>(stage, camera, device, kOnCard);
        for (int round = 0; round < 3; ++round) {
            view->MoveOnCard(5, step);
            view->Set(kPresentation, kThroughHost);
            // A preview that was under way may still lie there.
            for (int i = 0; i < 5; ++i) view->Move();
            const int64_t copies = view->Copies();
            for (int i = 0; i < 10; ++i) view->Move();
            Require(view->Copies() == copies, "previews stay on the card with the setting off: " + view->Path());
            view->Set(kPresentation, kOnCard);
        }
        view->MoveOnCard(5, step);
        same(finished, view->Finish());

        begin("resized views");
        for (auto [width, height] : {std::pair{301, 203}, {800, 450}, {64, 64}, {150, 480}, {480, 360}}) {
            view->Resize(width, height);
            view->MoveOnCard(5, step);
        }
        same(finished, view->Finish());

        Require(!meshes.empty(), "nothing to select");
        begin("a view at rest");
        for (SdfPathVector const& selected : {SdfPathVector(), {meshes.front()}}) {
            view->Select(selected);
            const uint64_t made = view->ObjectsMade(20);
            Require(made == 0, "20 draws with " + std::to_string(selected.size()) + " prims selected make " +
                                   std::to_string(made) + " Hgi objects");
        }
        view->Select({});

        begin("the highlight of a selection");
        Require(view->CompareHighlights(meshes) > 1000, "too few pixels show the prims");

        begin("a selection during a move");
        for (int round = 0; round < 2; ++round) {
            view->Select({meshes.front()});
            for (int i = 0; i < 10; ++i) view->Move();
            view->Select({});
            view->MoveOnCard(5, step);
        }
        same(finished, view->Finish());

        // The pictures stay in the memory that the viewport has checked.
        begin(kLightStep);
        {
            stage->SetEditTarget(stage->GetSessionLayer());
            UsdLuxDomeLight dome;
            for (UsdPrim const& prim : stage->Traverse())
                if (prim.IsA<UsdLuxDomeLight>()) dome = UsdLuxDomeLight(prim);
            Require(bool(dome), "no light to edit");
            for (int i = 1; i <= 8; ++i) {
                const std::string prepared = view->Statistic("prismScenePreparations");
                dome.CreateColorAttr().Set(GfVec3f(0.02f * float(i)));
                // Edits of lights wait until the camera rests.
                const auto limit = std::chrono::steady_clock::now() + std::chrono::minutes(1);
                do {
                    Require(std::chrono::steady_clock::now() < limit, "the device did not take the edit");
                    view->Draw();
                } while (view->Statistic("prismScenePreparations") == prepared);
                view->MoveOnCard(1, step);
            }
            stage->GetSessionLayer()->Clear();
            stage->SetEditTarget(stage->GetRootLayer());
        }
        same(finished, view->Finish());

        begin("Storm and back during a move");
        for (int round = 0; round < 2; ++round) {
            view->Storm();
            for (int i = 0; i < 5; ++i) view->Move();
            view->Prism();
            view->MoveOnCard(5, step);
        }
        same(finished, view->Finish());

        begin("a second viewport");
        {
            Viewport second(stage, camera, device, kOnCard);
            second.Resize(320, 200);
            for (int i = 0; i < 3; ++i) {
                view->MoveOnCard(3, step);
                second.MoveOnCard(3, step);
            }
        }
        view->MoveOnCard(5, step);
        same(finished, view->Finish());

        // Found before a wrong picture shows, and gone once the setting is turned on again.
        for (std::string const fault : {"colour", "depth", "stale", "late"}) {
            begin(("a fault of the copies: " + fault).c_str());
            view = std::make_unique<Viewport>(stage, camera, device, kOnCard);
            TfSetenv("PRISM_TEST_GPU_PRESENTATION_FAULT", fault);
            const std::string reason = fault == "late" ? "late" : fault == "stale" ? "the depth" : "the " + fault;
            const auto limit = std::chrono::steady_clock::now() + std::chrono::minutes(2);
            while (view->Statistic("presentationFallbackReason").find(reason) == std::string::npos) {
                Require(std::chrono::steady_clock::now() < limit, "the fault was not found: " + view->Path());
                view->Move();
            }
            const int64_t copies = view->Copies();
            // Only the depth of a second picture can be stale.
            Require(fault == "stale" ? copies >= 1 : copies == 0, "copies with a fault: " + view->Path());
            for (int i = 0; i < 10; ++i) view->Move();
            Require(view->Copies() == copies, "copies after the fault was found: " + view->Path());
            TfSetenv("PRISM_TEST_GPU_PRESENTATION_FAULT", "");
            same(finished, view->Finish());
            view->Set(kPresentation, kThroughHost);
            view->Move();
            view->Set(kPresentation, kOnCard);
            view->MoveOnCard(5, step);
        }

        begin("a host that ends during a move");
        for (int i = 0; i < 3; ++i) {
            view = std::make_unique<Viewport>(stage, camera, device, kOnCard);
            view->MoveOnCard(2 + i, step);
        }
        view.reset();
        step = "the comparisons";
        Require(CheckComparisons(argv[4]) >= 50, "too few previews were compared");
        std::cout << "card presentation tests passed\n";
        return 0;
    } catch (std::exception const& error) {
        try {
            if (step != "the comparisons") CheckComparisons(argv[4]);
        } catch (std::exception const&) {}
        std::cout << "FAILED: " << step << ": " << error.what() << '\n';
        return 1;
    }
}
