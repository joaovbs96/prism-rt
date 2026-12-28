// A free camera with a far plane that its projection matrix cannot hold, with and without a framing: the
// camera of the render pass, and the pictures of UsdImagingGLEngine and of HdxTaskController.
#include "hydra/pass_camera.h"

#include <pxr/base/gf/camera.h>
#include <pxr/base/gf/frustum.h>
#include <pxr/base/tf/hash.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hd/engine.h>
#include <pxr/imaging/hd/pluginRenderDelegateUniqueHandle.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/rendererPluginRegistry.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdx/taskController.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImaging/sceneIndices.h>
#include <pxr/usdImaging/usdImaging/stageSceneIndex.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include <chrono>
#include <cmath>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const TfToken kPrism("HdPrismRendererPlugin");
constexpr int kWidth = 48, kHeight = 32;
constexpr double kNear = 0.001;

void Require(bool value, std::string const& what)
{
    if (!value) throw std::runtime_error(what);
}

GfFrustum Frustum(double farPlane, bool orthographic = false)
{
    GfFrustum frustum;
    if (orthographic) frustum.SetOrthographic(-1.5, 1.5, -1.0, 1.0, kNear, farPlane);
    else frustum.SetPerspective(40.0, double(kWidth) / kHeight, kNear, farPlane);
    return frustum;
}

CameraUtilFraming Framing()
{
    return CameraUtilFraming(GfRect2i(GfVec2i(0, 0), kWidth, kHeight));
}

// The window of the left half and a part of the height, so that the framing also moves the image.
CameraUtilFraming Cropped()
{
    return CameraUtilFraming(GfRange2f(GfVec2f(0), GfVec2f(kWidth, kHeight)), GfRect2i(GfVec2i(0, 8), 24, 16), 1.0f);
}

// What a free camera of Hydra holds: the camera that OpenUSD reads back from a projection matrix. An
// orthographic one keeps its far plane there, so it is given none.
class FreeCamera : public HdCamera {
public:
    FreeCamera(GfMatrix4d const& projection, bool unbounded) : HdCamera(SdfPath("/Camera"))
    {
        GfCamera camera;
        camera.SetFromViewAndProjectionMatrix(GfMatrix4d(1), projection);
        _transform = camera.GetTransform();
        _projection = camera.GetProjection() == GfCamera::Orthographic ? Orthographic : Perspective;
        _horizontalAperture = float(camera.GetHorizontalAperture() * GfCamera::APERTURE_UNIT);
        _verticalAperture = float(camera.GetVerticalAperture() * GfCamera::APERTURE_UNIT);
        _focalLength = float(camera.GetFocalLength() * GfCamera::FOCAL_LENGTH_UNIT);
        _clippingRange = camera.GetClippingRange();
        if (unbounded) _clippingRange.SetMax(INFINITY);
    }
};

void PassCameras()
{
    for (bool orthographic : {false, true})
        for (CameraUtilFraming const& framing : {CameraUtilFraming(), Framing(), Cropped()}) {
            GfMatrix4d matrices[2];
            for (int i = 0; i < 2; ++i) {
                const FreeCamera camera(Frustum(i ? 1e30 : 3000.0, orthographic).ComputeProjectionMatrix(),
                                        i && orthographic);
                HdRenderPassState state;
                state.SetCamera(&camera);
                state.SetOverrideWindowPolicy(CameraUtilFit);
                if (framing.IsValid()) state.SetFraming(framing);
                else state.SetViewport(GfVec4d(0, 0, kWidth, kHeight));
                matrices[i] = prism::hydra::CameraFromPass(state).projection;
                const std::string what = std::string(orthographic ? "orthographic" : "perspective") +
                    (framing.IsValid() ? ", framed" : ", no framing") + ", far " + (!i ? "3000" : orthographic ? "infinite" : "1e30");
                std::cout << what << ": the pass has " << TfStringify(state.GetProjectionMatrix()) << ", the render "
                          << TfStringify(matrices[i]) << std::endl;
                if (i == 0) Require(matrices[i] == state.GetProjectionMatrix(), what + ": the matrix was changed");
                for (int k = 0; k < 16; ++k) Require(std::isfinite(matrices[i].data()[k]), what + ": the matrix is not finite");
            }
            // Only the depth terms depend on the far plane.
            for (int row = 0; row < 4; ++row)
                for (int column : {0, 1, 3})
                    Require(std::abs(matrices[0][row][column] - matrices[1][row][column]) < 1e-6,
                            "the far plane changes the image plane");
        }
}

using Pixels = std::vector<float>;

void Settings(std::function<void(TfToken const&, VtValue const&)> const& set)
{
    set(TfToken("prism:device:type"), VtValue(TfToken("cpu")));
    set(TfToken("prism:sampling:samples"), VtValue(4));
    set(TfToken("prism:sampling:seed"), VtValue(0));
    set(TfToken("prism:sampling:adaptiveThreshold"), VtValue(0.0f));
    set(TfToken("prism:denoise:enabled"), VtValue(false));
}

Pixels Finish(std::function<void()> const& draw, std::function<bool()> const& converged,
              std::function<HdRenderBuffer*()> const& buffer)
{
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        draw();
        if (converged()) break;
        Require(std::chrono::steady_clock::now() - start < std::chrono::minutes(5), "the render did not converge");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    HdRenderBuffer* const colour = buffer();
    Require(colour && colour->GetWidth() == kWidth && colour->GetHeight() == kHeight, "the picture has another size");
    colour->Resolve();
    auto const* const data = static_cast<float const*>(colour->Map());
    Require(data != nullptr, "no pixels");
    Pixels pixels(data, data + size_t(kWidth) * kHeight * 4);
    colour->Unmap();
    return pixels;
}

Pixels Engine(UsdStageRefPtr const& stage, GfMatrix4d const& view, GfMatrix4d const& projection, bool framed)
{
    UsdImagingGLEngine::Parameters parameters;
    parameters.gpuEnabled = false;
    parameters.rendererPluginId = kPrism;
    UsdImagingGLEngine engine(parameters);
    Require(engine.GetCurrentRendererId() == kPrism, "PrismRT is not loaded");
    Settings([&](TfToken const& name, VtValue const& value) { engine.SetRendererSetting(name, value); });
    engine.SetEnablePresentation(false);
    engine.SetRendererAovs({HdAovTokens->color});
    engine.SetRenderBufferSize(GfVec2i(kWidth, kHeight));
    if (framed) engine.SetFraming(Framing());
    else engine.SetRenderViewport(GfVec4d(0, 0, kWidth, kHeight));
    engine.SetCameraState(view, projection);
    UsdImagingGLRenderParams params;
    params.enableSceneMaterials = true;
    params.enableSceneLights = true;
    return Finish([&] { engine.Render(stage->GetPseudoRoot(), params); }, [&] { return engine.IsConverged(); },
                  [&] { return engine.GetAovRenderBuffer(HdAovTokens->color); });
}

Pixels Controller(UsdStageRefPtr const& stage, GfMatrix4d const& view, GfMatrix4d const& projection, bool framed)
{
    HdPluginRenderDelegateUniqueHandle delegate = HdRendererPluginRegistry::GetInstance().CreateRenderDelegate(kPrism);
    Require(bool(delegate), "PrismRT is not loaded");
    Settings([&](TfToken const& name, VtValue const& value) { delegate->SetRenderSetting(name, value); });
    std::unique_ptr<HdRenderIndex> const index(HdRenderIndex::New(delegate.Get(), {}));
    auto const scenes = UsdImagingCreateSceneIndices(UsdImagingCreateSceneIndicesInfo());
    index->InsertSceneIndex(scenes.finalSceneIndex, SdfPath::AbsoluteRootPath());
    scenes.stageSceneIndex->SetStage(stage);
    scenes.stageSceneIndex->SetTime(UsdTimeCode::Default());
    HdxTaskController controller(index.get(), SdfPath("/Tasks"), false);
    controller.SetRenderOutputs({HdAovTokens->color});
    controller.SetRenderTags({HdRenderTagTokens->geometry, HdRenderTagTokens->render});
    controller.SetRenderBufferSize(GfVec2i(kWidth, kHeight));
    if (framed) controller.SetFraming(Framing());
    else controller.SetRenderViewport(GfVec4d(0, 0, kWidth, kHeight));
    controller.SetFreeCameraMatrices(view, projection);
    HdEngine engine;
    return Finish([&] {
        scenes.stageSceneIndex->ApplyPendingUpdates();
        HdTaskSharedPtrVector tasks = controller.GetRenderingTasks();
        engine.Execute(index.get(), &tasks);
    }, [&] { return controller.IsConverged(); }, [&] { return controller.GetRenderOutput(HdAovTokens->color); });
}

void Pictures(std::string const& host, std::string const& scene)
{
    const UsdStageRefPtr stage = UsdStage::Open(scene);
    Require(bool(stage), "cannot open the scene");
    const GfMatrix4d view = GfMatrix4d().SetTranslate(GfVec3d(0, 0, -4));
    Pixels expected;
    for (bool framed : {false, true})
        for (double farPlane : {3000.0, 1e30}) {
            const GfMatrix4d projection = Frustum(farPlane).ComputeProjectionMatrix();
            const Pixels pixels = (host == "engine" ? Engine : Controller)(stage, view, projection, framed);
            const std::string what = host + (framed ? ", framed" : ", no framing") + ", far " + TfStringify(farPlane);
            double sum = 0, difference = 0;
            for (size_t i = 0; i < pixels.size(); ++i) {
                Require(std::isfinite(pixels[i]), what + ": a pixel is not finite");
                if (i % 4 != 3) sum += pixels[i];
                if (!expected.empty()) difference += std::abs(pixels[i] - expected[i]);
            }
            std::cout << what << ": mean " << sum / (pixels.size() / 4 * 3) << ", difference "
                      << difference / pixels.size() << ", checksum "
                      << TfHash()(std::string(reinterpret_cast<char const*>(pixels.data()), pixels.size() * sizeof(float)))
                      << std::endl;
            Require(sum > 0, what + ": the picture is black");
            if (expected.empty()) expected = pixels;
            Require(difference / pixels.size() < 1e-3, what + ": another picture");
        }
}

} // namespace

int main(int argc, char** argv)
{
    try {
        Require(argc >= 2, "prism_hydra_framed_camera_test pass | engine <scene> | controller <scene>");
        const std::string part = argv[1];
        if (part == "pass") PassCameras();
        else {
            Require(argc == 3, "no scene");
            Pictures(part, argv[2]);
        }
        std::cout << part << ": passed\n";
        return 0;
    } catch (std::exception const& error) {
        std::cout << "FAILED: " << error.what() << std::endl;
        return 1;
    }
}
