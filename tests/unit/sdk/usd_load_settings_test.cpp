// The settings that every front end shares, through the public C++ API:
// - ColorOptions::outputSpace resolves in Renderer::color() (empty and
//   "working" are the working space; an unknown space is InvalidArgument);
// - usd::LoadOptions::cameras adds the stage's cameras to the scene and
//   returns them by prim path (Python's usd.load(cameras=)); false adds none;
// - usd::LoadOptions::cameraShutters reads motion over the cameras' authored
//   shutters (Python's usd.load(camera_shutters=));
// - curves that cannot be drawn are named and do not count as placements.
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/usd.h>

#include "../../hydra/cerr_capture.h"

#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/basisCurves.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/sphere.h>
#include <pxr/usd/usdGeom/xform.h>

#include <iostream>
#include <string>
#include <tuple>

namespace {

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

prism::RendererOptions Options(std::string const& outputSpace)
{
    prism::RendererOptions options = prism::RendererOptions::FromEnvironment();
    options.color = {};
    options.color.workingSpace = "lin_rec709";
    options.color.outputSpace = outputSpace;
    return options;
}

void OutputSpace()
{
    {
        prism::Renderer renderer(Options(""));
        check(renderer.color().outputSpace == renderer.color().workingSpace, "no output space is the working space");
    }
    {
        prism::Renderer renderer(Options("Working"));
        check(renderer.color().outputSpace == renderer.color().workingSpace, "'Working' is the working space");
    }
    {
        // The built-in config and no view: Un-tone-mapped, as in usdview; a view asked for wins.
        prism::Renderer renderer(Options(""));
        check(renderer.color().view == "Un-tone-mapped", "default view: " + renderer.color().view);
        prism::RendererOptions aces = Options("");
        aces.color.view = "ACES 2.0 - SDR 100 nits (Rec.709)";
        check(prism::Renderer(aces).color().view == aces.color.view, "an explicit view wins");
    }
    {
        prism::Renderer renderer(Options("acescg"));
        const prism::ColorInfo color = renderer.color();
        check(!color.outputSpace.empty() && color.outputSpace != color.workingSpace,
              "acescg is an output space other than lin_rec709: " + color.outputSpace);
    }
    {
        prism::Renderer renderer(Options("no_such_space"));
        bool threw = false;
        try {
            renderer.color();
        } catch (prism::Error const& error) {
            threw = error.code() == prism::ErrorCode::InvalidArgument;
        }
        check(threw, "an unknown output space is InvalidArgument");
    }
}

pxr::UsdStageRefPtr Stage()
{
    auto stage = pxr::UsdStage::CreateInMemory();
    pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
    pxr::UsdGeomSphere::Define(stage, pxr::SdfPath("/World/Ball"));
    for (const char* path : {"/World/CameraA", "/World/CameraB"}) {
        auto camera = pxr::UsdGeomCamera::Define(stage, pxr::SdfPath(path));
        camera.GetShutterOpenAttr().Set(-0.5);
        camera.GetShutterCloseAttr().Set(0.5);
    }
    return stage;
}

void LoadOptions()
{
    prism::Renderer renderer(Options(""));
    auto stage = Stage();
    {
        prism::Scene scene = renderer.createScene();
        const prism::usd::LoadResult result = prism::usd::Load(scene, stage);
        check(result.cameras.size() == 2 && result.cameras.count("/World/CameraA") == 1 &&
                  result.cameras.count("/World/CameraB") == 1,
              "the stage's cameras are added by default");
        for (auto const& [path, id] : result.cameras) (void)scene.camera(id);
    }
    {
        prism::Scene scene = renderer.createScene();
        prism::usd::LoadOptions options;
        options.cameras = false;
        const prism::usd::LoadResult result = prism::usd::Load(scene, stage, options);
        check(result.cameras.empty(), "cameras = false adds none");
        check(result.renderablePlacements() == 1, "the sphere loads either way");
    }
    // Curves that are refused are no placements: the reason names them.
    const pxr::VtVec3fArray apart{{0, 0, 0}, {1, 0, 0}, {2, 0, 0}}, coincident(4, pxr::GfVec3f(1, 2, 3));
    for (auto const& [counts, points, reason] :
         {std::tuple{pxr::VtIntArray{3}, apart, "invalid vertex count (3)"},
          std::tuple{pxr::VtIntArray{4}, apart, "add up to 4"},
          std::tuple{pxr::VtIntArray{4}, coincident, "has no length"}}) {
        auto curvesStage = pxr::UsdStage::CreateInMemory();
        auto curves = pxr::UsdGeomBasisCurves::Define(curvesStage, pxr::SdfPath("/Refused"));
        curves.GetCurveVertexCountsAttr().Set(counts);
        curves.GetPointsAttr().Set(points);
        prism::Scene scene = renderer.createScene();
        prism_test::ScopedCerrCapture capture;
        const prism::usd::LoadResult result = prism::usd::Load(scene, curvesStage);
        const std::string log = capture.End();
        check(result.renderablePlacements() == 0, "refused curves do not count as placements");
        check(log.find("curves </Refused> are skipped") != std::string::npos && log.find(reason) != std::string::npos,
              "refused curves are named with the reason: " + log);
        pxr::UsdGeomSphere::Define(curvesStage, pxr::SdfPath("/Ball"));
        prism::Scene both = renderer.createScene();
        check(prism::usd::Load(both, curvesStage).renderablePlacements() == 1, "the rest of the stage loads");
    }
    prism::usd::LoadOptions options;
    options.time = pxr::UsdTimeCode(1.0);
    const prism::Shutter over = prism::usd::MotionShutter(stage, options);
    check(over.open == -0.5 && over.close == 0.5, "motion is read over the cameras' shutters by default");
    options.cameraShutters = false;
    const prism::Shutter none = prism::usd::MotionShutter(stage, options);
    check(!(none.close > none.open), "cameraShutters = false reads the one instant");
}

} // namespace

int main()
{
    try {
        OutputSpace();
        LoadOptions();
    } catch (std::exception const& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    if (failures == 0) std::cout << "settings in every front end: ok\n";
    return failures == 0 ? 0 : 1;
}
