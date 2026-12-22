// Volumes rendered through the public scene on a chosen device (dense grids
// made here, so no files):
//   - an absorbing slab of chromatic extinction in front of a constant
//     environment: every pixel is exp(-sigma_t L);
//   - a white furnace: a non-uniform, chromatic, forward-scattering volume of
//     albedo 1 in a constant environment, seen from a camera inside it, is the
//     environment's radiance, with next-event estimation (MIS) and without;
//   - a scattering volume over a diffuse ground under a sphere light: next-event
//     estimation with MIS and phase/BSDF sampling alone agree (shadow rays
//     through the volume, from the volume and from the ground);
//   - a dense volume of albedo 1 under unclamped Russian roulette ends its
//     paths by roulette, not at the event cap;
//   - the volume depth: 0 only attenuates, 1 scatters once, more converge to
//     the furnace's 1;
//   - two instances of a volume share its grid; moving, hiding and removing
//     them are volume edits, which share the acceleration structure;
//   - an unreadable field is an Error diagnostic and the volume is left out.
//   prism_volume_render_test [--device cpu|vulkan|metal] [--write <prefix>]
#include <prism/io.h>
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>

#include "scene/scene_internal.h"
#include "scene/scene_manager.h"
#include "scene/volume_grid.h"

#include "../scoped_cache_dir.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {

int failures = 0;
std::string writePrefix;
prism::DevicePreference device = prism::DevicePreference::Cpu;

void Check(bool ok, std::string const& what)
{
    if (!ok) {
        std::fprintf(stderr, "FAILED: %s\n", what.c_str());
        ++failures;
    }
}

prism::RendererOptions Options()
{
    prism::RendererOptions options = prism::RendererOptions::FromEnvironment();
    options.color = {};
    options.color.workingSpace = "lin_rec709";
    return options;
}

prism::Matrix4d Translated(double x, double y, double z, double scale = 1.0)
{
    prism::Matrix4d m;
    m[0][0] = m[1][1] = m[2][2] = scale;
    m[3][0] = x;
    m[3][1] = y;
    m[3][2] = z;
    return m;
}

prism::EnvironmentDesc WhiteEnvironment()
{
    prism::EnvironmentDesc environment;
    environment.kind = prism::EnvironmentDesc::Kind::Constant;
    environment.color = Color3(1.0f);
    return environment;
}

// A dense density field of dims voxels `spacing` apart from the origin.
prism::VolumeFieldDesc Field(std::array<int, 3> dims, double spacing, std::shared_ptr<std::vector<float>> values)
{
    prism::VolumeFieldDesc field;
    field.dims = dims;
    field.values = prism::BufferView::Of(std::shared_ptr<const std::vector<float>>(values), 1, prism::DataType::Float32);
    field.indexToObject = Translated(0, 0, 0, spacing);
    return field;
}

// A smooth blob: 1 at the centre of the grid, 0 at its faces.
std::shared_ptr<std::vector<float>> Blob(std::array<int, 3> dims)
{
    auto values = std::make_shared<std::vector<float>>();
    for (int z = 0; z < dims[2]; ++z)
        for (int y = 0; y < dims[1]; ++y)
            for (int x = 0; x < dims[0]; ++x) {
                const double u = 2.0 * x / (dims[0] - 1) - 1.0, v = 2.0 * y / (dims[1] - 1) - 1.0,
                             w = 2.0 * z / (dims[2] - 1) - 1.0;
                const double r2 = u * u + v * v + w * w;
                values->push_back(r2 < 1.0 ? float((1.0 - r2) * (1.0 - r2)) * (0.6f + 0.4f * float(x % 3 == 0))
                                           : 0.0f);
            }
    return values;
}

// The volume with one instance at `transform`.
prism::InstanceId Place(prism::Scene& scene, prism::VolumeDesc const& volume,
                        prism::Matrix4d const& transform = prism::Matrix4d())
{
    prism::InstanceDesc instance;
    instance.prototype = scene.addVolume(volume);
    instance.transform = prism::Constant(transform);
    return scene.addInstance(instance);
}

struct Render {
    std::vector<float> rgb;
    unsigned width = 0, height = 0;
    double mean(int c) const
    {
        double sum = 0;
        for (size_t p = 0; p < rgb.size() / 3; ++p) sum += rgb[p * 3 + size_t(c)];
        return sum / double(rgb.size() / 3);
    }
};

Render RenderScene(prism::Renderer const& renderer, prism::Scene& scene, prism::CameraId camera, unsigned size,
                   int samples, bool nee, std::string const& name, bool centers = false,
                   std::function<void(prism::RenderSettings&)> const& adjust = {})
{
    prism::SessionOptions session;
    session.device = device;
    session.allowFallback = false;
    session.width = session.height = size;
    session.camera = camera;
    session.aovs = {prism::Aov::Color};
    session.settings.samples = samples;
    session.settings.adaptiveThreshold = 0.0f;
    session.settings.environmentMis = nee;
    session.settings.maxDepth = 64;
    if (centers) session.settings.pixelSampling = prism::PixelSampling::Center;
    if (adjust) adjust(session.settings);
    prism::Session s = renderer.createSession(scene, session);
    const prism::RenderResult result = s.render();
    if (!writePrefix.empty()) prism::io::Write(writePrefix + name + ".exr", result, renderer);
    prism::Image const& color = result.aov(prism::Aov::Color);
    Render out;
    out.width = out.height = size;
    for (size_t p = 0; p < size_t(size) * size; ++p)
        out.rgb.insert(out.rgb.end(), color.floats() + p * color.channels(), color.floats() + p * color.channels() + 3);
    return out;
}

uint64_t StepCaps(prism::Scene& scene)
{
    SceneManager& manager = prism::detail::SceneAccess::committed(scene);
    return manager.volumes ? manager.volumes->stepCaps.load() : 0u;
}

uint64_t EventCaps(prism::Scene& scene)
{
    SceneManager& manager = prism::detail::SceneAccess::committed(scene);
    return manager.volumes ? manager.volumes->eventCaps.load() : 0u;
}

uint64_t MajorantMisses(prism::Scene& scene)
{
    SceneManager& manager = prism::detail::SceneAccess::committed(scene);
    return manager.volumes ? manager.volumes->majorantMisses.load() : 0u;
}

void AbsorbingSlab(prism::Renderer const& renderer)
{
    prism::Scene scene = renderer.createScene({});
    // 16 x 16 x 8 voxels of density 1, 0.1 apart: the trilinear density is 1
    // between the outer voxel centres and falls to 0 one voxel beyond, so a
    // ray along z through the interior crosses 8 voxels' worth: L = 0.8.
    const std::array<int, 3> dims{16, 16, 8};
    auto values = std::make_shared<std::vector<float>>(size_t(16 * 16 * 8), 1.0f);
    prism::VolumeDesc volume;
    volume.fields = {Field(dims, 0.1, values)};
    volume.extinction = Color3(1.0f, 2.0f, 0.5f);
    volume.albedo = Color3(0.0f);
    Place(scene, volume);
    scene.addEnvironment(WhiteEnvironment());
    prism::CameraDesc camera;
    camera.projection = prism::CameraDesc::Projection::Orthographic;
    camera.horizontalAperture = camera.verticalAperture = 8;  // 0.8 units across the interior
    camera.cameraToWorld = prism::Constant(Translated(0.75, 0.75, 5.0));
    const prism::CameraId id = scene.addCamera(camera);
    scene.commit();
    const Render r = RenderScene(renderer, scene, id, 8, 1024, true, "slab", true);
    const double expected[3] = {std::exp(-0.8), std::exp(-1.6), std::exp(-0.4)};
    for (int c = 0; c < 3; ++c) {
        std::printf("slab channel %d: %.5f, expected %.5f\n", c, r.mean(c), expected[c]);
        Check(std::abs(r.mean(c) - expected[c]) < 0.01 * expected[c] + 0.002,
              "the absorbing slab's transmittance, channel " + std::to_string(c));
    }
    Check(StepCaps(scene) == 0, "no walk reached the step limit (slab)");
    Check(MajorantMisses(scene) == 0, "no lookup above the majorant (slab)");
}

void Furnace(prism::Renderer const& renderer)
{
    prism::Scene scene = renderer.createScene({});
    const std::array<int, 3> dims{24, 24, 24};
    prism::VolumeDesc volume;
    volume.fields = {Field(dims, 0.1, Blob(dims))};
    volume.extinction = Color3(1.0f, 2.5f, 5.0f);
    volume.albedo = Color3(1.0f);
    volume.anisotropy = 0.5f;
    // Placed off the origin and scaled, the camera at its centre.
    Place(scene, volume, Translated(-1.0, 0.5, 2.0, 1.5));
    scene.addEnvironment(WhiteEnvironment());
    prism::CameraDesc camera;
    camera.cameraToWorld = prism::Constant(Translated(-1.0 + 1.15 * 1.5, 0.5 + 1.15 * 1.5, 2.0 + 1.15 * 1.5));
    camera.focalLength = 10;
    const prism::CameraId id = scene.addCamera(camera);
    scene.commit();
    for (bool nee : {true, false}) {
        const Render r = RenderScene(renderer, scene, id, 16, 256, nee, nee ? "furnace_nee" : "furnace_phase");
        for (int c = 0; c < 3; ++c) {
            std::printf("furnace (%s) channel %d: %.5f\n", nee ? "nee" : "phase sampling", c, r.mean(c));
            Check(std::abs(r.mean(c) - 1.0) < 0.01, std::string("the white furnace is 1 (") +
                                                        (nee ? "nee" : "phase sampling") + "), channel " +
                                                        std::to_string(c));
        }
    }
    Check(StepCaps(scene) == 0, "no walk reached the step limit (furnace)");
    Check(MajorantMisses(scene) == 0, "no lookup above the majorant (furnace)");
}

prism::MeshDesc Ground()
{
    static const std::vector<float> points = {-6, 0, -6, 6, 0, -6, 6, 0, 6, -6, 0, 6};
    static const std::vector<int32_t> counts = {4};
    static const std::vector<int32_t> indices = {0, 3, 2, 1};
    prism::MeshDesc desc;
    desc.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
    desc.faceVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
    desc.faceVertexIndices = prism::BufferView::Of(indices, 1, prism::DataType::Int32);
    return desc;
}

void CompareNee(prism::Renderer const& renderer, prism::Scene& scene, prism::CameraId camera, std::string const& name)
{
    const Render nee = RenderScene(renderer, scene, camera, 16, 512, true, name + "_nee");
    const Render phase = RenderScene(renderer, scene, camera, 16, 2048, false, name + "_phase");
    for (int c = 0; c < 3; ++c) {
        std::printf("%s channel %d: nee %.5f, phase sampling %.5f\n", name.c_str(), c, nee.mean(c), phase.mean(c));
        Check(std::abs(nee.mean(c) - phase.mean(c)) < 0.03 * nee.mean(c),
              "next-event estimation and phase sampling agree (" + name + "), channel " + std::to_string(c));
    }
}

void NeeAgainstPhaseSampling(prism::Renderer const& renderer)
{
    prism::Scene scene = renderer.createScene({});
    prism::InstanceDesc ground;
    ground.prototype = scene.addMesh(Ground());
    scene.addInstance(ground);
    prism::LightDesc light;
    light.shape = prism::LightDesc::Shape::Sphere;
    light.radius = 1.5f;
    light.intensity = 4.0f;
    light.transform = prism::Constant(Translated(0.5, 3.5, 0.5));
    scene.addLight(light);
    prism::CameraDesc camera;
    camera.cameraToWorld = prism::Constant(Translated(0.0, 1.0, 5.0));
    const prism::CameraId id = scene.addCamera(camera);
    scene.commit();
    // The same scene without the volume first: the estimators agree there.
    CompareNee(renderer, scene, id, "lit ground");
    const std::array<int, 3> dims{20, 20, 20};
    prism::VolumeDesc volume;
    volume.fields = {Field(dims, 0.1, Blob(dims))};
    volume.extinction = Color3(1.5f, 3.0f, 4.5f);
    volume.albedo = Color3(0.8f, 0.9f, 0.7f);
    volume.anisotropy = 0.3f;
    Place(scene, volume, Translated(-1.0, 0.05, -1.0));
    scene.commit();
    CompareNee(renderer, scene, id, "lit volume");
    Check(StepCaps(scene) == 0, "no walk reached the step limit (lit volume)");
    Check(MajorantMisses(scene) == 0, "no lookup above the majorant (lit volume)");
}

void DenseAlbedoOne(prism::Renderer const& renderer)
{
    // A dense volume of albedo 1 (an optical radius near 40): its paths would
    // pass the 1024 event cap if roulette never ended them.
    prism::Scene dense = renderer.createScene({});
    const std::array<int, 3> box{12, 12, 12};
    prism::VolumeDesc thick;
    thick.fields = {Field(box, 0.2, std::make_shared<std::vector<float>>(size_t(12 * 12 * 12), 1.0f))};
    thick.extinction = Color3(40.0f);
    thick.albedo = Color3(1.0f);
    Place(dense, thick);
    dense.addEnvironment(WhiteEnvironment());
    prism::CameraDesc inside;
    inside.cameraToWorld = prism::Constant(Translated(1.1, 1.1, 1.1));
    const prism::CameraId denseCamera = dense.addCamera(inside);
    dense.commit();
    const Render r = RenderScene(renderer, dense, denseCamera, 8, 16, true, "dense_unclamped", false,
                                 [](prism::RenderSettings& s) { s.nee.rouletteMode = 1; });
    std::printf("dense volume, unclamped roulette: %.5f, %llu paths at the event cap\n", r.mean(0),
                (unsigned long long)EventCaps(dense));
    Check(EventCaps(dense) == 0, "unclamped roulette ends albedo 1 volume paths before the event cap");
    Check(StepCaps(dense) == 0 && MajorantMisses(dense) == 0, "no step limit or majorant miss (dense volume)");
}

void VolumeDepth(prism::Renderer const& renderer)
{
    // The furnace's volume, grey.
    prism::Scene scene = renderer.createScene({});
    const std::array<int, 3> dims{24, 24, 24};
    prism::VolumeDesc volume;
    volume.fields = {Field(dims, 0.1, Blob(dims))};
    volume.extinction = Color3(3.0f);
    volume.albedo = Color3(1.0f);
    Place(scene, volume, Translated(0.0, 0.0, 0.0, 1.5));
    scene.addEnvironment(WhiteEnvironment());
    prism::CameraDesc camera;
    camera.cameraToWorld = prism::Constant(Translated(1.15 * 1.5, 1.15 * 1.5, 1.15 * 1.5));
    camera.focalLength = 10;
    const prism::CameraId id = scene.addCamera(camera);
    scene.commit();
    double previous = 0.0;
    for (int depth : {0, 1, 2, 1024}) {
        const Render r = RenderScene(renderer, scene, id, 16, 256, true, "depth_" + std::to_string(depth), false,
                                     [&](prism::RenderSettings& s) { s.maxVolumeDepth = depth; });
        std::printf("volume depth %d: %.5f\n", depth, r.mean(0));
        Check(r.mean(0) > previous + 0.01 || depth == 1024, "each volume depth adds light (" + std::to_string(depth) + ")");
        previous = r.mean(0);
    }
    Check(std::abs(previous - 1.0) < 0.01, "the full volume depth is the furnace's 1");
}

void Instances(prism::Renderer const& renderer)
{
    // Two absorbing slabs (AbsorbingSlab's) behind each other.
    prism::Scene scene = renderer.createScene({});
    prism::VolumeDesc volume;
    volume.fields = {Field({16, 16, 8}, 0.1, std::make_shared<std::vector<float>>(size_t(16 * 16 * 8), 1.0f))};
    volume.albedo = Color3(0.0f);
    const prism::InstanceId front = Place(scene, volume);
    prism::InstanceDesc behind;
    behind.prototype = prism::VolumeId{};
    Check(behind.prototype.kind() == prism::PrototypeId::Kind::Volume, "a volume handle is a volume prototype");
    const prism::VolumeId shared = scene.addVolume(volume);
    behind.prototype = shared;
    behind.transform = prism::Constant(Translated(0.0, 0.0, -3.0));
    const prism::InstanceId first = scene.addInstance(behind);
    behind.transform = prism::Constant(Translated(0.0, 0.0, -6.0));
    const prism::InstanceId second = scene.addInstance(behind);
    scene.addEnvironment(WhiteEnvironment());
    prism::CameraDesc camera;
    camera.projection = prism::CameraDesc::Projection::Orthographic;
    camera.horizontalAperture = camera.verticalAperture = 8;
    camera.cameraToWorld = prism::Constant(Translated(0.75, 0.75, 5.0));
    const prism::CameraId id = scene.addCamera(camera);
    scene.commit();
    auto placed = [&]() -> std::vector<prism::volume::Placed> const& {
        return prism::detail::SceneAccess::committed(scene).volumes->volumes;
    };
    Check(placed().size() == 3 && placed()[1].grid == placed()[2].grid && placed()[0].grid != placed()[1].grid,
          "instances of a volume share its grid");
    auto expect = [&](int slabs, char const* what) {
        const double mean = RenderScene(renderer, scene, id, 8, 1024, true, std::string("instances_") + what, true).mean(0);
        std::printf("volume instances (%s): %.5f, expected %.5f\n", what, mean, std::exp(-0.8 * slabs));
        Check(std::abs(mean - std::exp(-0.8 * slabs)) < 0.006, std::string("volume instances: ") + what);
    };
    auto edit = [&](char const* what) {
        const prism::CommitResult result = scene.commit();
        Check(result.dirty == uint32_t(prism::DirtyKind::Volume) && result.accelerationShared,
              std::string("a volume edit alone: ") + what);
    };
    expect(3, "three");
    scene.setTransform(first, prism::Constant(Translated(50.0, 0.0, 0.0)));
    edit("moved");
    expect(2, "moved");
    scene.setVisible(second, false);
    edit("hidden");
    expect(1, "hidden");
    scene.remove(front);
    edit("removed");
    expect(0, "removed");
}

void Unreadable(prism::Renderer const& renderer)
{
    prism::Scene scene = renderer.createScene({});
    prism::VolumeDesc volume;
    prism::VolumeFieldDesc field;
    field.file = "no_such_volume_file.vdb";
    volume.fields = {field};
    Place(scene, volume);
    scene.commit();
    bool reported = false;
    for (auto const& d : scene.diagnostics())
        reported = reported || (d.level == prism::DiagnosticLevel::Error && d.category == "volume");
    Check(reported, "an unreadable volume file is an Error diagnostic");
    Check(!prism::volume::HasVolumes(prism::detail::SceneAccess::committed(scene).volumes),
          "the unreadable volume is left out");
}

} // namespace

int main(int argc, char** argv)
{
    ScopedCacheDir cache("volume-render");
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string option = argv[i], value = argv[i + 1];
        if (option == "--write") writePrefix = value;
        else if (option == "--device" && value == "cpu") device = prism::DevicePreference::Cpu;
        else if (option == "--device" && value == "vulkan") device = prism::DevicePreference::Vulkan;
        else if (option == "--device" && value == "metal") device = prism::DevicePreference::Metal;
        else {
            std::fprintf(stderr, "usage: prism_volume_render_test [--device cpu|vulkan|metal] [--write <prefix>]\n");
            return 2;
        }
    }
    if (!prism::volume::Supported()) {
        std::printf("this build has no volume grids\n");
        return 77;
    }
    prism::Renderer renderer(Options());
    AbsorbingSlab(renderer);
    Furnace(renderer);
    NeeAgainstPhaseSampling(renderer);
    DenseAlbedoOne(renderer);
    VolumeDepth(renderer);
    Instances(renderer);
    Unreadable(renderer);
    if (failures) return 1;
    std::printf("volume renders: ok\n");
    return 0;
}
