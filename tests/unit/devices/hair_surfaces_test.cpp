// A material with a hair BSDF on geometry other than curves is warned about
// once per renderer by each device's scene preparation: the CPU device's
// render and BuildGpuScene (Vulkan and Metal). Hair on curves, and hidden
// geometry, are not. CPU only, no GPU device.
//   prism_hair_surfaces_test
#include "device/gpu/gpu_scene.h"
#include "renderer/logger.h"
#include "scene/scene_internal.h"
#include "../scene_api_test_util.h"

#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>

#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

constexpr char kHair[] = R"(<?xml version="1.0"?>
<materialx version="1.39">
  <chiang_hair_bsdf name="Hair" type="BSDF"/>
  <surface name="Surface" type="surfaceshader">
    <input name="bsdf" type="BSDF" nodename="Hair"/>
  </surface>
  <surfacematerial name="Strands" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="Surface"/>
  </surfacematerial>
</materialx>
)";

// A strand and a triangle, both with the hair material.
struct Subject {
    prism::Scene scene;
    prism::InstanceId triangle;
    prism::CameraId camera;
};
Subject Build(prism::Renderer const& renderer)
{
    static const std::vector<float> strand{-1, 0, 0, 1, 0, 0}, triangle{-1, 1, 0, 1, 1, 0, 0, 2, 0};
    static const std::vector<int32_t> counts{2}, indices{0, 1, 2};
    Subject subject{renderer.createScene(), {}, {}};
    prism::Scene& scene = subject.scene;
    prism::MaterialDesc hair;
    hair.kind = prism::MaterialDesc::Kind::MaterialXString;
    hair.document = kHair;
    const prism::MaterialId material = scene.addMaterial(hair);
    prism::CurvesDesc curves;
    curves.type = prism::CurvesDesc::Type::Linear;
    curves.points = prism::Constant(prism::BufferView::Of(strand, 3, prism::DataType::Float32));
    curves.curveVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
    prism::MeshDesc mesh;
    mesh.points = prism::Constant(prism::BufferView::Of(triangle, 3, prism::DataType::Float32));
    mesh.faceVertexIndices = prism::BufferView::Of(indices, 1, prism::DataType::Int32);
    prism::InstanceDesc instance;
    instance.materials = {material};
    instance.prototype = scene.addCurves(curves);
    scene.addInstance(instance);
    instance.prototype = scene.addMesh(mesh);
    instance.visible = false;
    subject.triangle = scene.addInstance(instance);
    prism::CameraDesc camera;
    prism::Matrix4d placement;
    placement[3][2] = 5;
    camera.cameraToWorld = prism::Constant(placement);
    subject.camera = scene.addCamera(camera);
    return subject;
}

void PrepareForCpu(prism::Renderer const& renderer, Subject& subject)
{
    prism::SessionOptions options;
    options.device = prism::DevicePreference::Cpu;
    options.width = options.height = 4;
    options.camera = subject.camera;
    options.settings.samples = 1;
    options.settings.adaptiveThreshold = 0.0f;
    prism::Session session = renderer.createSession(subject.scene, options);
    session.render();
}

void PrepareForGpu(prism::Renderer const& renderer, Subject& subject)
{
    prism::logging::Bind bind(&renderer.context()->logger());
    prism::device::gpu::BuildGpuScene(prism::detail::SceneAccess::committed(subject.scene), true);
}

void Test(std::string const& device, void (*prepare)(prism::Renderer const&, Subject&))
{
    int warnings = 0;
    prism::RendererOptions options = prism::test::TestRendererOptions();
    options.log = [&](prism::LogLevel, std::string_view category, std::string_view) {
        warnings += category == "hair" ? 1 : 0;
    };
    prism::Renderer renderer(options);
    Subject subject = Build(renderer);
    subject.scene.commit();
    prepare(renderer, subject);
    check(warnings == 0, device + ": hair on curves and on a hidden mesh gives no warning");
    subject.scene.setVisible(subject.triangle, true);
    subject.scene.commit();
    prepare(renderer, subject);
    check(warnings == 1, device + ": hair on a mesh gives a warning (" + std::to_string(warnings) + ")");
    subject.scene.setVisible(subject.triangle, false);
    subject.scene.commit();
    subject.scene.setVisible(subject.triangle, true);
    subject.scene.commit();
    prepare(renderer, subject);
    check(warnings == 1, device + ": the renderer warns once (" + std::to_string(warnings) + ")");
}

} // namespace

int main()
{
    try {
        Test("cpu", PrepareForCpu);
        Test("gpu", PrepareForGpu);
    } catch (std::exception const& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    if (failures) return 1;
    std::cout << "hair on surfaces: all checks passed\n";
    return 0;
}
