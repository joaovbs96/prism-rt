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
//   - thick volumes of albedo 1, forward scattering and isotropic, under the
//     default settings: the furnace's 1 less the paths ended at the event cap,
//     and the light behind the volume against a separate random walk;
//   - the volume depth: 0 only attenuates, 1 scatters once, more converge to
//     the furnace's 1;
//   - light scattered once in a volume is direct light for the clamps, whichever strategy finds it;
//   - two instances of a volume share its grid; moving, hiding and removing
//     them are volume edits, which share the acceleration structure; one that
//     moves over the shutter is a warning;
//   - a mesh that moves beside a volume leaves the volume in place, whichever
//     edits come before and after;
//   - an unreadable field is an Error diagnostic and the volume is left out;
//   - MaterialX volume materials: a chromatic density multiplier and a squared
//     density against Beer-Lambert, the white furnace of albedo 1 under both,
//     a glowing slab with and without absorption, over black and over nothing
//     (alpha), alone in the scene (no default dome), instances of one volume
//     under different materials, edits, and the warnings and errors;
//   - smoke between a light and cloudy glass: the light the boundary probes of
//     medium guiding find is attenuated as any other;
//   - a volume inside an index-matched medium is the medium of both extinctions,
//     lit by a sphere and by a distant light;
//   - a glow above cloudy glass: medium guiding, whose probes find the lights
//     alone, does not change it;
//   - on a GPU device: a grid beside a texture that is on the device already,
//     and a pass stopped between its submissions.
//   prism_volume_render_test [--write <prefix> | --device cpu|vulkan|metal | --fallback vulkan|metal <reason>...]
// --device renders the thick volumes, the light classes, the volume materials, the scenes with media and, on a GPU
// device, the moves beside a volume and the checks of a GPU device alone.
// --fallback: that device, which the automatic choice takes, cannot render the volumes for one of
// the reasons.
#include <prism/io.h>
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>

#include "camera/camera_projection.h"
#include "device/device.h"
#if PRISM_TEST_METAL
#include "device/metal/metal_spirv_cross.h"
#endif
#include "renderer/renderer_context.h"
#include "scene/scene_internal.h"
#include "scene/scene_manager.h"
#include "scene/volume_grid.h"

#include "../scoped_cache_dir.h"

#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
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
    std::vector<float> rgb, alpha, emission;
    unsigned width = 0, height = 0;
    double mean(int c) const
    {
        double sum = 0;
        for (size_t p = 0; p < rgb.size() / 3; ++p) sum += rgb[p * 3 + size_t(c)];
        return sum / double(rgb.size() / 3);
    }
    double coverage() const
    {
        double sum = 0;
        for (float a : alpha) sum += a;
        return sum / double(alpha.size());
    }
};

Render RenderScene(prism::Renderer const& renderer, prism::Scene& scene, prism::CameraId camera, unsigned size,
                   int samples, bool nee, std::string const& name, bool centers = false,
                   std::function<void(prism::RenderSettings&)> const& adjust = {}, bool emission = false)
{
    prism::SessionOptions session;
    session.device = device;
    session.allowFallback = device == prism::DevicePreference::Cpu;
    session.width = session.height = size;
    session.camera = camera;
    session.aovs = {prism::Aov::Color};
    if (emission) session.aovs.push_back(prism::Aov::Emission);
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
    for (size_t p = 0; p < size_t(size) * size; ++p) {
        out.rgb.insert(out.rgb.end(), color.floats() + p * color.channels(), color.floats() + p * color.channels() + 3);
        out.alpha.push_back(color.channels() > 3 ? color.floats()[p * color.channels() + 3] : 1.0f);
        if (!emission) continue;
        prism::Image const& light = result.aov(prism::Aov::Emission);
        out.emission.insert(out.emission.end(), light.floats() + p * light.channels(),
                            light.floats() + p * light.channels() + 3);
    }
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
        // Six standard deviations of the mean over 512 seeds: 0.0082, in the densest channel with next-event estimation.
        const Render r = RenderScene(renderer, scene, id, 16, 4096, nee, nee ? "furnace_nee" : "furnace_phase");
        for (int c = 0; c < 3; ++c) {
            std::printf("furnace (%s) channel %d: %.5f\n", nee ? "nee" : "phase sampling", c, r.mean(c));
            Check(std::abs(r.mean(c) - 1.0) < 0.009, std::string("the white furnace is 1 (") +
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

void ThickAlbedoOne(prism::Renderer const& renderer)
{
    // Every path keeps its weight 1, so the furnace is the share of paths that leave before the event cap.
    // The light behind: the share of the walks of a separate program (exponential steps in the same
    // density, exact Henyey-Greenstein) that leave towards it before the cap; the tolerance is at
    // least six standard deviations of the render's mean over seeds.
    struct Case { float extinction, g; double behind, tolerance; };
    for (Case const& c : {Case{40.0f, 0.877f, 0.1607, 0.011}, Case{80.0f, 0.877f, 0.0678, 0.0075},
                          Case{40.0f, 0.0f, 0.0108, 0.003}}) {
        for (bool behind : {false, true}) {
            prism::Scene scene = renderer.createScene({});
            prism::VolumeDesc thick;
            thick.fields = {Field({12, 12, 12}, 0.2, std::make_shared<std::vector<float>>(size_t(12 * 12 * 12), 1.0f))};
            thick.extinction = Color3(c.extinction);
            thick.albedo = Color3(1.0f);
            thick.anisotropy = c.g;
            Place(scene, thick, Translated(-1.1, -1.1, -1.1));
            if (behind) {
                prism::LightDesc light;
                light.shape = prism::LightDesc::Shape::Rect;
                light.width = light.height = 40.0f;
                light.intensity = 1.0f;
                prism::Matrix4d facing = Translated(0.0, 0.0, -1.5);
                facing[0][0] = facing[2][2] = -1.0;
                light.transform = prism::Constant(facing);
                scene.addLight(light);
            } else {
                scene.addEnvironment(WhiteEnvironment());
            }
            prism::CameraDesc camera;
            camera.cameraToWorld = prism::Constant(Translated(0.0, 0.0, 4.0));
            camera.horizontalAperture = camera.verticalAperture = 24;
            camera.focalLength = 60;
            const prism::CameraId id = scene.addCamera(camera);
            scene.commit();
            const int size = 8, samples = behind ? 1024 : 64;
            const Render r = RenderScene(renderer, scene, id, size, samples, false, behind ? "thick_behind" : "thick");
            const double capped = double(EventCaps(scene)) / (size * size * samples);
            const double expected = behind ? c.behind : 1.0 - capped;
            std::printf("thick volume of extinction %g, g %g, %s: %.5f, expected %.5f, %.2f%% of the paths at the event cap\n",
                        c.extinction, c.g, behind ? "light behind" : "furnace", r.mean(0), expected, 100.0 * capped);
            Check(std::abs(r.mean(0) - expected) < (behind ? c.tolerance : 1e-4), "a thick volume of albedo 1");
            Check(capped < 0.08 && StepCaps(scene) == 0 && MajorantMisses(scene) == 0,
                  "few paths at the event cap, no step limit or majorant miss (thick volume)");
        }
    }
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

void LightClasses(prism::Renderer const& renderer)
{
    // Scattered once, by next-event estimation (the distant light) or by either strategy (the environment).
    prism::Scene scene = renderer.createScene({});
    const std::array<int, 3> dims{24, 24, 24};
    prism::VolumeDesc volume;
    volume.fields = {Field(dims, 0.1, Blob(dims))};
    volume.extinction = Color3(3.0f);
    volume.albedo = Color3(1.0f);
    volume.anisotropy = 0.5f;
    Place(scene, volume);
    prism::LightDesc light;
    light.shape = prism::LightDesc::Shape::Distant;
    light.angle = 0.0f;
    light.intensity = 10.0f;
    scene.addLight(light);
    scene.addEnvironment(WhiteEnvironment());
    prism::CameraDesc camera;
    camera.cameraToWorld = prism::Constant(Translated(1.15, 1.15, 5.0));
    const prism::CameraId id = scene.addCamera(camera);
    scene.commit();
    auto render = [&](std::string const& name, std::function<void(prism::RenderSettings&)> const& adjust) {
        return RenderScene(renderer, scene, id, 16, 64, true, name, false, [&](prism::RenderSettings& s) {
            s.maxVolumeDepth = 1;
            adjust(s);
        });
    };
    const Render all = render("classes_all", [](prism::RenderSettings&) {});
    const Render indirect = render("classes_indirect", [](prism::RenderSettings& s) { s.indirectClamp = 0.01f; });
    const Render direct = render("classes_direct", [](prism::RenderSettings& s) { s.directClamp = 0.01f; });
    const Render visible = render("classes_visible", [](prism::RenderSettings& s) { s.debugContributions = 1; });
    std::printf("light scattered once: %.5f, clamped as indirect %.5f, as direct %.5f, met no surface %.5f\n",
                all.mean(0), indirect.mean(0), direct.mean(0), visible.mean(0));
    Check(indirect.rgb == all.rgb, "light scattered once in a volume is not clamped as indirect light");
    // At most the light seen or three samples of the one event.
    Check(direct.mean(0) <= 0.0301, "light scattered once in a volume is clamped as direct light");
    Check(visible.rgb == all.rgb, "light that met volumes alone is of the class without surfaces");
}

prism::MeshDesc Cube();

// A cube and a volume behind it, moved together and apart: every commit renders a new scene's image, and the commits
// that only move the cube keep the volumes as they are.
void MovesBeside(prism::Renderer const& renderer)
{
    struct Stage {
        prism::Scene scene;
        prism::InstanceId cube, smoke;
        prism::CameraId camera;
        Stage(prism::Renderer const& renderer, prism::Matrix4d const& cubeAt, prism::Matrix4d const& smokeAt)
            : scene(renderer.createScene({}))
        {
            prism::MeshDesc mesh = Cube();
            mesh.instanced = true;
            prism::InstanceDesc instance;
            instance.prototype = scene.addMesh(mesh);
            instance.transform = prism::Constant(cubeAt);
            cube = scene.addInstance(instance);
            prism::VolumeDesc volume;
            volume.fields = {Field({24, 24, 24}, 0.1, Blob({24, 24, 24}))};
            volume.extinction = Color3(3.0f);
            smoke = Place(scene, volume, smokeAt);
            scene.addEnvironment(WhiteEnvironment());
            prism::CameraDesc view;
            view.cameraToWorld = prism::Constant(Translated(1.0, 1.0, 9.0));
            camera = scene.addCamera(view);
            scene.commit();
        }
    };
    prism::Matrix4d cubeAt = Translated(2.0, 1.0, 2.0, 0.5), smokeAt;
    Stage stage(renderer, cubeAt, smokeAt);
    auto volumes = [](Stage& s) { return prism::detail::SceneAccess::committed(s.scene).volumes; };
    auto image = [&](Stage& s) { return RenderScene(renderer, s.scene, s.camera, 24, 16, true, "beside").rgb; };
    // Bit for bit on the CPU device; a GPU may order the hits of a moved scene otherwise.
    auto same = [](std::vector<float> const& a, std::vector<float> const& b) {
        if (device == prism::DevicePreference::Cpu) return a == b;
        for (size_t i = 0; i < a.size(); ++i)
            if (!(std::abs(a[i] - b[i]) <= 1e-4f)) return false;
        return a.size() == b.size();
    };
    std::vector<float> previous = image(stage);
    // The place of the cube or the volume, if the step moves it. `kept`: the volumes are the last commit's own.
    auto step = [&](std::string const& what, prism::Matrix4d const* cube, prism::Matrix4d const* smoke, bool kept) {
        const auto before = volumes(stage);
        if (cube) stage.scene.setTransform(stage.cube, prism::Constant(cubeAt = *cube));
        if (smoke) stage.scene.setTransform(stage.smoke, prism::Constant(smokeAt = *smoke));
        stage.scene.commit();
        const auto after = volumes(stage);
        Check(after && after->volumes.size() == 1, what + ": the volume is in the scene");
        Check(!kept || after == before, what + ": the volumes are kept");
        Stage fresh(renderer, cubeAt, smokeAt);
        const std::vector<float> now = image(stage);
        Check(same(now, image(fresh)), what + ": the image is a new scene's");
        Check(!same(now, previous), what + ": the image changes");
        previous = now;
    };
    const prism::Matrix4d left = Translated(0.0, 1.0, 2.0, 0.5), right = Translated(2.2, 1.2, 1.5, 0.5),
                          up = Translated(1.0, 2.0, 2.5, 0.4), shifted = Translated(-0.5, 0.2, -0.5, 1.2),
                          back = Translated(0.3, -0.2, 0.0);
    step("the cube moves", &left, nullptr, true);
    step("the cube moves again", &right, nullptr, true); // in the revision before the last
    step("the volume moves", nullptr, &shifted, false);
    step("the cube after the volume", &up, nullptr, false);
    step("the cube once more", &left, nullptr, true);
    step("the cube and the volume", &right, &back, false);
    step("the cube after both", &up, nullptr, false);
    stage.scene.remove(stage.smoke);
    stage.scene.commit();
    stage.scene.setTransform(stage.cube, prism::Constant(left));
    stage.scene.commit();
    Check(!volumes(stage) || volumes(stage)->volumes.empty(), "a removed volume stays out when the cube moves");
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
    scene.setVisible(first, false);
    edit("none left");
    scene.setVisible(first, true);
    auto warned = [&] {
        for (auto const& d : scene.diagnostics())
            if (d.message.find("without motion blur") != std::string::npos) return true;
        return false;
    };
    Check(!warned(), "a volume that stands still is no warning");
    scene.setTransform(first, {{0.0, Translated(0.0, 0.0, -3.0)}, {0.5, Translated(0.0, 0.0, -4.0)}});
    edit("moving");
    Check(warned(), "a volume that moves is a warning");
    expect(1, "moving");
}

// A GPU device that cannot render the volumes: the automatic device renders the
// CPU device's image and notes why, the device asked for is an error.
void Fallback(prism::Renderer const& renderer, std::vector<std::string> const& reasons)
{
    auto saysWhy = [&](std::string const& text) {
        for (std::string const& reason : reasons)
            if (text.find(reason) != std::string::npos) return true;
        return false;
    };
    prism::Scene scene = renderer.createScene({});
    prism::VolumeDesc volume;
    volume.fields = {Field({24, 24, 24}, 0.1, Blob({24, 24, 24}))};
    volume.extinction = Color3(3.0f);
    Place(scene, volume);
    scene.addEnvironment(WhiteEnvironment());
    prism::CameraDesc camera;
    camera.cameraToWorld = prism::Constant(Translated(1.15, 1.15, 5.0));
    prism::SessionOptions options;
    options.device = prism::DevicePreference::Cpu;
    options.width = options.height = 16;
    options.camera = scene.addCamera(camera);
    options.settings.samples = 4;
    options.settings.adaptiveThreshold = 0.0f;
    scene.commit();
    auto pixels = [](prism::Session& session) {
        const prism::RenderResult result = session.render();
        prism::Image const& color = result.aov(prism::Aov::Color);
        return std::vector<float>(color.floats(), color.floats() + size_t(16 * 16) * color.channels());
    };
    prism::Session cpu = renderer.createSession(scene, options);
    options.device = prism::DevicePreference::Auto;
    prism::Session automatic = renderer.createSession(scene, options);
    Check(pixels(automatic) == pixels(cpu), "the automatic device renders the CPU device's image");
    Check(saysWhy(automatic.deviceNote()), "the automatic device notes why: " + automatic.deviceNote());
    options.device = device;
    std::string message;
    try {
        prism::Session required = renderer.createSession(scene, options);
        pixels(required);
    } catch (std::exception const& error) {
        message = error.what();
    }
    Check(message.find("device was requested") != std::string::npos && saysWhy(message),
          "the device asked for is an error that says why: " + message);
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

std::string Node(std::string const& category, std::string const& name, std::string const& type,
                 std::string const& inputs)
{
    return "  <" + category + " name=\"" + name + "\" type=\"" + type + "\">\n" + inputs + "  </" + category + ">\n";
}

// An input of a value, or of the node `value` (names start with a letter).
std::string Input(std::string const& name, std::string const& type, std::string const& value)
{
    const bool node = std::isalpha(static_cast<unsigned char>(value[0])) != 0;
    return "    <input name=\"" + name + "\" type=\"" + type + "\" " + (node ? "nodename" : "value") + "=\"" + value +
           "\" />\n";
}

std::string Field(std::string const& name, std::string const& field)
{
    return "  <geompropvalue name=\"" + name + "\" type=\"float\">\n"
           "    <input name=\"geomprop\" type=\"string\" value=\"" + field + "\" />\n  </geompropvalue>\n";
}

// A volume material: absorption, scattering and emission colours times the
// float node `scale` of `nodes`.
prism::MaterialDesc VolumeMaterial(std::string const& name, std::string const& nodes, std::string const& scale,
                                   std::string const& absorption, std::string const& scattering,
                                   std::string const& anisotropy, std::string const& emission = "0, 0, 0")
{
    auto scaled = [&](std::string const& output, std::string const& type, std::string const& value) {
        return Node("multiply", output, type, Input("in1", type, value) + Input("in2", "float", scale));
    };
    prism::MaterialDesc desc;
    desc.kind = prism::MaterialDesc::Kind::MaterialXString;
    desc.name = name;
    desc.document =
        "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\">\n" + nodes + scaled("Absorption", "vector3", absorption) +
        scaled("Scattering", "vector3", scattering) + scaled("Emission", "color3", emission) +
        Node("anisotropic_vdf", "Vdf", "VDF",
             Input("absorption", "vector3", "Absorption") + Input("scattering", "vector3", "Scattering") +
                 Input("anisotropy", "float", anisotropy)) +
        Node("uniform_edf", "Edf", "EDF", Input("color", "color3", "Emission")) +
        Node("volume", "Shader", "volumeshader", Input("vdf", "VDF", "Vdf") + Input("edf", "EDF", "Edf")) +
        Node("volumematerial", "Material", "material", Input("volumeshader", "volumeshader", "Shader")) +
        "</materialx>\n";
    return desc;
}

const std::string kSquaredDensity =
    Field("D", "density") + Node("multiply", "D2", "float", Input("in1", "float", "D") + Input("in2", "float", "D"));

// AbsorbingSlab's slab, `density` everywhere, and its camera; a negative background: no environment.
struct Slab {
    prism::Scene scene;
    prism::InstanceId instance;
    prism::CameraId camera;
    Slab(prism::Renderer const& renderer, float density, prism::MaterialDesc const& material, float background)
        : scene(renderer.createScene({}))
    {
        prism::VolumeDesc volume;
        volume.fields = {Field({16, 16, 8}, 0.1, std::make_shared<std::vector<float>>(size_t(16 * 16 * 8), density))};
        prism::InstanceDesc desc;
        desc.prototype = scene.addVolume(volume);
        desc.materials = {scene.addMaterial(material)};
        instance = scene.addInstance(desc);
        prism::EnvironmentDesc environment = WhiteEnvironment();
        environment.color = Color3(background);
        if (background >= 0.0f) scene.addEnvironment(environment);
        prism::CameraDesc c;
        c.projection = prism::CameraDesc::Projection::Orthographic;
        c.horizontalAperture = c.verticalAperture = 8;
        c.cameraToWorld = prism::Constant(Translated(0.75, 0.75, 5.0));
        camera = scene.addCamera(c);
        scene.commit();
    }
    std::vector<prism::volume::Placed> const& placed()
    {
        return prism::detail::SceneAccess::committed(scene).volumes->volumes;
    }
    void expect(prism::Renderer const& renderer, std::string const& name, std::array<double, 3> const& expected)
    {
        const Render r = RenderScene(renderer, scene, camera, 8, 1024, true, name, true);
        for (int c = 0; c < 3; ++c) {
            std::printf("%s channel %d: %.5f, expected %.5f\n", name.c_str(), c, r.mean(c), expected[size_t(c)]);
            Check(std::abs(r.mean(c) - expected[size_t(c)]) < 0.01 * expected[size_t(c)] + 0.002,
                  name + ", channel " + std::to_string(c));
        }
        Check(MajorantMisses(scene) == 0, "no lookup above the majorant (" + name + ")");
        Check(StepCaps(scene) == 0, "no walk reached the step limit (" + name + ")");
    }
};

void MaterialSlabs(prism::Renderer const& renderer)
{
    // Density 0.5 times a chromatic multiplier: the depths of AbsorbingSlab.
    Slab multiplied(renderer, 0.5f, VolumeMaterial("Multiplier", Field("D", "density"), "D", "2, 4, 1", "0, 0, 0", "0"),
                    1.0f);
    Check(multiplied.placed().size() == 1 && !multiplied.placed()[0].table && multiplied.scene.diagnostics().empty(),
          "a scaled density keeps the linear record");
    multiplied.expect(renderer, "material density multiplier", {std::exp(-0.8), std::exp(-1.6), std::exp(-0.4)});
    // The squared density: 7 voxels of 1 and the two ramps' thirds.
    const double depth = 0.1 * (7.0 + 2.0 / 3.0);
    Slab squared(renderer, 1.0f, VolumeMaterial("Squared", kSquaredDensity, "D2", "1, 2, 0.5", "0, 0, 0", "0"), 1.0f);
    Check(squared.placed().size() == 1 && squared.placed()[0].table, "a squared density has a table");
    squared.expect(renderer, "material squared density", {std::exp(-depth), std::exp(-2 * depth), std::exp(-0.5 * depth)});
    // Emission alone, optically thin or not, and with the absorption of the same field.
    Slab glowing(renderer, 1.0f,
                 VolumeMaterial("Glow", Field("D", "density"), "D", "0, 0, 0", "0, 0, 0", "0", "1, 0.5, 0.01"), 0.0f);
    Check(glowing.placed().size() == 1 && glowing.placed()[0].emission, "an emission without extinction");
    glowing.expect(renderer, "material emission", {0.8, 0.4, 0.008});
    Slab absorbing(renderer, 1.0f,
                   VolumeMaterial("Fire", Field("D", "density"), "D", "1, 2, 0.5", "0, 0, 0", "0", "1, 0.5, 2"), 1.0f);
    absorbing.expect(renderer, "material emission through absorption",
                     {1.0 * (1 - std::exp(-0.8)) + std::exp(-0.8), 0.25 * (1 - std::exp(-1.6)) + std::exp(-1.6),
                      4.0 * (1 - std::exp(-0.4)) + std::exp(-0.4)});
}

// A glow with nothing behind it (the dome hidden from the camera, or none: the glow is the scene's light): the
// colour over black, all of it emission, with the alpha of the light the volume stops.
void GlowOverNothing(prism::Renderer const& renderer)
{
    struct Case { char const* name; char const* absorption; double alpha; };
    for (Case const& c : {Case{"glow", "0, 0, 0", 0.0}, Case{"absorbing glow", "1, 1, 1", 1.0 - std::exp(-0.8)}}) {
        const std::string name = c.name;
        const prism::MaterialDesc material =
            VolumeMaterial("Glow", Field("D", "density"), "D", c.absorption, "0, 0, 0", "0", "1, 0.5, 2");
        Slab slab(renderer, 1.0f, material, 0.0f), alone(renderer, 1.0f, material, -1.0f);
        const Render black = RenderScene(renderer, slab.scene, slab.camera, 8, 1024, true, name + "_black", true);
        const Render nothing = RenderScene(renderer, slab.scene, slab.camera, 8, 1024, true, name + "_nothing", true,
                                           [](prism::RenderSettings& s) { s.domeCameraVisibility = false; }, true);
        std::printf("%s over black %.5f, over nothing %.5f, alpha %.5f, expected %.5f\n", c.name, black.mean(0),
                    nothing.mean(0), nothing.coverage(), c.alpha);
        Check(black.mean(0) > 0.5 && nothing.rgb == black.rgb, name + " over nothing is the one over black");
        Check(nothing.emission == nothing.rgb, name + " over nothing is in the emission AOV");
        Check(std::abs(nothing.coverage() - c.alpha) < 0.012 && black.coverage() == 1.0, name + ": the alpha");
        const Render lit = RenderScene(renderer, alone.scene, alone.camera, 8, 1024, true, name + "_alone", true);
        Check(prism::detail::SceneAccess::committed(alone.scene).noEnvironment && lit.rgb == black.rgb,
              name + " alone gets no default dome");
    }
}

// A cube of 2 units about the origin.
prism::MeshDesc Cube()
{
    static const std::vector<float> points = {-1, -1, -1, -1, -1, 1, -1, 1, -1, -1, 1, 1,
                                              1,  -1, -1, 1,  -1, 1, 1,  1, -1, 1,  1, 1};
    static const std::vector<int32_t> counts(6, 4);
    static const std::vector<int32_t> indices = {0, 1, 3, 2, 4, 6, 7, 5, 0, 4, 5, 1, 2, 3, 7, 6, 0, 2, 6, 4, 1, 5, 7, 3};
    prism::MeshDesc desc;
    desc.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
    desc.faceVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
    desc.faceVertexIndices = prism::BufferView::Of(indices, 1, prism::DataType::Int32);
    return desc;
}

// Smooth glass that holds a grey medium: its transmittance over one unit and its scattering coefficient.
prism::MaterialDesc CloudyGlass(std::string const& ior, std::string const& specular, double transmittance, double scattering)
{
    auto grey = [](double value) {
        const std::string text = std::to_string(value);
        return text + ", " + text + ", " + text;
    };
    prism::MaterialDesc desc;
    desc.kind = prism::MaterialDesc::Kind::MaterialXString;
    desc.name = "Glass";
    desc.document =
        "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\">\n" +
        Node("open_pbr_surface", "Surface", "surfaceshader",
             Input("base_weight", "float", "0") + Input("transmission_weight", "float", "1") +
                 Input("transmission_color", "color3", grey(transmittance)) + Input("transmission_depth", "float", "1") +
                 Input("transmission_scatter", "color3", grey(scattering)) + Input("specular_roughness", "float", "0") +
                 Input("specular_weight", "float", specular) + Input("specular_ior", "float", ior)) +
        Node("surfacematerial", "Glass", "material", Input("surfaceshader", "surfaceshader", "Surface")) + "</materialx>\n";
    return desc;
}

// The cube under `material`, seen from the front, with nothing else in the scene.
struct GlassCube {
    prism::Scene scene;
    prism::CameraId camera;
    GlassCube(prism::Renderer const& renderer, prism::MaterialDesc const& material, double distance, float focalLength)
        : scene(renderer.createScene({}))
    {
        prism::InstanceDesc cube;
        cube.prototype = scene.addMesh(Cube());
        cube.materials = {scene.addMaterial(material)};
        scene.addInstance(cube);
        prism::CameraDesc desc;
        desc.horizontalAperture = desc.verticalAperture = 24;
        desc.focalLength = focalLength;
        desc.cameraToWorld = prism::Constant(Translated(0.0, 0.0, distance));
        camera = scene.addCamera(desc);
    }
    // A box of `extinction`: dims voxels of `spacing` from `origin`.
    void smoke(std::array<int, 3> dims, std::array<double, 3> spacing, std::array<double, 3> origin, float extinction,
               float albedo = 0.0f)
    {
        prism::VolumeDesc volume;
        volume.fields = {Field(dims, 1.0, std::make_shared<std::vector<float>>(size_t(dims[0] * dims[1] * dims[2]), 1.0f))};
        prism::Matrix4d m = Translated(origin[0], origin[1], origin[2]);
        for (int axis = 0; axis < 3; ++axis) m[axis][axis] = spacing[size_t(axis)];
        volume.fields[0].indexToObject = m;
        volume.extinction = Color3(extinction);
        volume.albedo = Color3(albedo);
        Place(scene, volume);
    }
};

// Smoke of depth 2 between a far light and a cube of cloudy glass that only the light's rays cross: it dims the
// cube to exp(-2). Boundary probes find most of that light.
void SmokeBeforeGlass(prism::Renderer const& renderer)
{
    double lit[2];
    for (bool smoke : {false, true}) {
        GlassCube cube(renderer, CloudyGlass("1.5", "1", 0.9, 2.0), 4.9, 62);
        prism::LightDesc light;
        light.shape = prism::LightDesc::Shape::Sphere;
        light.radius = 5.0f;
        light.intensity = 50.0f;
        light.transform = prism::Constant(Translated(0.0, 40.0, 0.0));
        cube.scene.addLight(light);
        if (smoke) cube.smoke({12, 15, 12}, {0.5, 0.1, 0.5}, {-2.75, 1.55, -2.75}, 2.0f / 1.5f);
        cube.scene.commit();
        lit[smoke] = RenderScene(renderer, cube.scene, cube.camera, 24, 512, true, smoke ? "glass_smoke" : "glass_clear").mean(0);
    }
    std::printf("cloudy glass behind smoke: %.5f of %.5f, expected %.5f\n", lit[1], lit[0], std::exp(-2.0) * lit[0]);
    Check(std::abs(lit[1] / lit[0] - std::exp(-2.0)) < 0.1 * std::exp(-2.0), "smoke dims the glass behind it");
}

// A volume that fills a scattering medium of IOR 1 is the medium with both extinctions: the light samples of the
// medium's events see the volume, and those of a volume's events cross the medium's boundary.
void VolumeInMedium(prism::Renderer const& renderer)
{
    const double scattering = 0.2, absorption = 0.05, extinction = 1.0;
    for (bool distant : {false, true}) for (bool white : {false, true}) {
        double mean[2];
        for (bool volume : {false, true}) {
            const double depth = scattering + absorption + (volume ? 0.0 : extinction);
            const double inside = scattering + (white && !volume ? extinction : 0.0);
            GlassCube cube(renderer, CloudyGlass("1", "0", std::exp(-depth), inside), 20.0, 240);
            prism::LightDesc light;
            prism::Matrix4d down;  // -Z to -Y
            down[1][1] = down[2][2] = 0.0;
            down[1][2] = -1.0;
            down[2][1] = 1.0;
            down[3][1] = 4.0;
            light.transform = prism::Constant(down);
            light.shape = distant ? prism::LightDesc::Shape::Distant : prism::LightDesc::Shape::Sphere;
            light.angle = 0.0f;
            light.radius = 1.0f;
            light.intensity = distant ? 10.0f : 20.0f;
            cube.scene.addLight(light);
            if (volume)
                cube.smoke({50, 50, 50}, {0.04, 0.04, 0.04}, {-0.98, -0.98, -0.98}, float(extinction), white ? 1.0f : 0.0f);
            cube.scene.commit();
            const std::string name = std::string(volume ? "medium_volume" : "medium") +
                                     (distant ? "_distant" : "_sphere") + (white ? "_white" : "");
            mean[volume] = RenderScene(renderer, cube.scene, cube.camera, 16, 256, true, name).mean(0);
        }
        std::printf("an index-matched medium with a%s volume, %s light: %.5f, one medium %.5f\n",
                    white ? " white" : "n absorbing", distant ? "distant" : "sphere", mean[1], mean[0]);
        Check(mean[0] > 0.01 && std::abs(mean[1] - mean[0]) < 0.05 * mean[0],
              white ? "a volume's events in a medium sample the lights outside"
                    : "a volume inside a medium attenuates its light samples");
    }
}

// Cloudy glass under a glow that encloses a dim light: the boundary probes go to the light and find no emission.
void GlowOverGlass(prism::Renderer const& renderer)
{
    double lit[2];
    for (bool guiding : {false, true}) {
        GlassCube cube(renderer, CloudyGlass("1.5", "1", 0.9, 2.0), 4.9, 62);
        prism::LightDesc light;
        light.shape = prism::LightDesc::Shape::Sphere;
        light.radius = 1.5f;
        light.intensity = 1e-4f;
        light.transform = prism::Constant(Translated(0.0, 4.0, 0.0));
        cube.scene.addLight(light);
        prism::VolumeDesc volume;
        volume.fields = {Field({20, 20, 20}, 0.2, std::make_shared<std::vector<float>>(size_t(8000), 1.0f))};
        prism::InstanceDesc glow;
        glow.prototype = cube.scene.addVolume(volume);
        glow.transform = prism::Constant(Translated(-1.9, 2.0, -1.9));
        glow.materials = {cube.scene.addMaterial(
            VolumeMaterial("Glow", Field("D", "density"), "D", "0, 0, 0", "0, 0, 0", "0", "1, 1, 1"))};
        cube.scene.addInstance(glow);
        cube.scene.commit();
        lit[guiding] = RenderScene(renderer, cube.scene, cube.camera, 24, 512, true,
                                   guiding ? "glow_glass_guided" : "glow_glass", false,
                                   [&](prism::RenderSettings& s) { s.nee.mediumGuiding = guiding; }).mean(0);
    }
    std::printf("cloudy glass under a glow: %.5f with medium guiding, %.5f without\n", lit[1], lit[0]);
    Check(lit[0] > 0.1 && std::abs(lit[1] - lit[0]) < 0.03 * lit[0], "medium guiding keeps the emission of volumes");
}

// The furnace of a material of albedo 1, its density as it is and squared (a table).
void MaterialFurnace(prism::Renderer const& renderer, std::string const& name, std::string const& scattering,
                     std::array<double, 3> const& tolerance)
{
    for (bool squared : {false, true}) {
        prism::Scene scene = renderer.createScene({});
        const std::array<int, 3> dims{24, 24, 24};
        prism::VolumeDesc volume;
        volume.fields = {Field(dims, 0.1, Blob(dims))};
        prism::InstanceDesc instance;
        instance.prototype = scene.addVolume(volume);
        instance.transform = prism::Constant(Translated(-1.0, 0.5, 2.0, 1.5));
        instance.materials = {scene.addMaterial(VolumeMaterial("Furnace", kSquaredDensity, squared ? "D2" : "D", "0, 0, 0",
                                                               scattering, "0.5"))};
        scene.addInstance(instance);
        scene.addEnvironment(WhiteEnvironment());
        prism::CameraDesc camera;
        camera.cameraToWorld = prism::Constant(Translated(-1.0 + 1.15 * 1.5, 0.5 + 1.15 * 1.5, 2.0 + 1.15 * 1.5));
        camera.focalLength = 10;
        const prism::CameraId id = scene.addCamera(camera);
        scene.commit();
        auto const& placed = prism::detail::SceneAccess::committed(scene).volumes->volumes;
        Check(placed.size() == 1 && std::abs(placed[0].g - 0.5f) < 1e-5f && bool(placed[0].table) == squared,
              "the material's anisotropy");
        const Render r = RenderScene(renderer, scene, id, 16, 1024, false, name + (squared ? "_squared" : ""));
        for (int c = 0; c < 3; ++c) {
            std::printf("%s%s channel %d: %.5f\n", name.c_str(), squared ? " (squared)" : "", c, r.mean(c));
            Check(std::abs(r.mean(c) - 1.0) < tolerance[size_t(c)],
                  "the white furnace of a volume material is 1 (" + name + "), channel " + std::to_string(c));
        }
        Check(MajorantMisses(scene) == 0, "no lookup above the majorant (material furnace)");
    }
}

// The messages of the scene's last commit, by level.
std::string Messages(prism::Scene const& scene, prism::DiagnosticLevel level)
{
    std::string text;
    for (auto const& d : scene.diagnostics())
        if (d.level == level) text += d.message + "\n";
    return text;
}

void MaterialBindings(prism::Renderer const& renderer)
{
    const prism::MaterialDesc grey = VolumeMaterial("Grey", Field("D", "density"), "D", "1, 1, 1", "0, 0, 0", "0");
    const prism::MaterialDesc dense = VolumeMaterial("Dense", Field("D", "density"), "D", "3, 3, 3", "0, 0, 0", "0");
    Slab slab(renderer, 1.0f, grey, 1.0f);
    // A second instance of the volume, behind the first, under another material.
    prism::InstanceDesc behind;
    behind.prototype = slab.scene.addVolume({});
    const prism::VolumeId shared = behind.prototype.volume();
    prism::VolumeDesc volume;
    volume.fields = {Field({16, 16, 8}, 0.1, std::make_shared<std::vector<float>>(size_t(16 * 16 * 8), 1.0f))};
    volume.albedo = Color3(0.0f);
    slab.scene.updateVolume(shared, volume);
    const prism::MaterialId first = slab.scene.addMaterial(grey), second = slab.scene.addMaterial(dense);
    behind.materials = {first};
    behind.transform = prism::Constant(Translated(0.0, 0.0, -3.0));
    slab.scene.addInstance(behind);
    behind.materials = {second};
    behind.transform = prism::Constant(Translated(0.0, 0.0, -6.0));
    const prism::InstanceId last = slab.scene.addInstance(behind);
    slab.scene.commit();
    Check(slab.placed().size() == 3 && slab.placed()[1].grid == slab.placed()[2].grid,
          "instances under different materials share the grid");
    slab.expect(renderer, "instances under materials", {std::exp(-4.0), std::exp(-4.0), std::exp(-4.0)});
    // An edited material, and no material: the default volume of the description.
    slab.scene.updateMaterial(second, grey);
    slab.scene.commit();
    slab.expect(renderer, "an edited volume material", {std::exp(-2.4), std::exp(-2.4), std::exp(-2.4)});
    // A device's kernels gain the coefficient tables with this edit.
    slab.scene.updateMaterial(second, VolumeMaterial("Squared", kSquaredDensity, "D2", "1, 1, 1", "0, 0, 0", "0"));
    slab.scene.commit();
    const double squared = std::exp(-1.6 - 0.1 * (7.0 + 2.0 / 3.0));
    slab.expect(renderer, "a volume material with a table", {squared, squared, squared});
    slab.scene.setMaterials(last, {});
    volume.extinction = Color3(0.25f);
    slab.scene.updateVolume(shared, volume);
    slab.scene.commit();
    slab.expect(renderer, "no volume material", {std::exp(-1.8), std::exp(-1.8), std::exp(-1.8)});
}

// The volume materials and the scenes with media, on every device.
void Materials(prism::Renderer const& renderer)
{
    MaterialSlabs(renderer);
    GlowOverNothing(renderer);
    SmokeBeforeGlass(renderer);
    VolumeInMedium(renderer);
    GlowOverGlass(renderer);
    // Tolerances of at least six standard deviations of a render's mean over seeds.
    MaterialFurnace(renderer, "furnace_grey", "5, 5, 5", {0.003, 0.003, 0.003});
    MaterialFurnace(renderer, "furnace_chromatic", "1, 1.5, 2", {0.006, 0.001, 0.0075});
    MaterialBindings(renderer);
}

// The memory check of the grids counts a texture on the device once: in the memory used, not in the budget too.
void GridBesideTexture(prism::Renderer const& renderer)
{
    auto setFreeMemory = [](char const* mebibytes) {
#ifdef _WIN32
        _putenv_s("PRISM_GPU_FREE_MEMORY_MIB", mebibytes);
#else
        setenv("PRISM_GPU_FREE_MEMORY_MIB", mebibytes, 1);
#endif
    };
    // 43 MiB with its mips, of a texture budget of 64.
    prism::ImageDesc image;
    image.width = 4096;
    image.height = 2048;
    image.channels = 4;
    image.format = prism::ImageFormat::UInt8;
    std::vector<uint8_t> texels(size_t(image.width) * image.height * 4);
    for (size_t i = 0; i < texels.size(); ++i) texels[i] = uint8_t(uint32_t(i) * 2654435761u >> 24);
    image.data = texels.data();
    prism::MaterialDesc textured;
    textured.kind = prism::MaterialDesc::Kind::MaterialXString;
    textured.name = "Textured";
    textured.document = "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\">\n" +
        Node("image", "Texels", "color3", "    <input name=\"file\" type=\"filename\" value=\"texels\" />\n") +
        Node("standard_surface", "Surface", "surfaceshader", Input("base_color", "color3", "Texels")) +
        Node("surfacematerial", "Material", "material", Input("surfaceshader", "surfaceshader", "Surface")) +
        "</materialx>\n";
    prism::Scene scene = renderer.createScene({});
    scene.setImage("texels", image);
    prism::InstanceDesc ground;
    ground.prototype = scene.addMesh(Ground());
    ground.materials = {scene.addMaterial(textured)};
    scene.addInstance(ground);
    scene.addEnvironment(WhiteEnvironment());
    prism::CameraDesc camera;
    camera.cameraToWorld = prism::Constant(Translated(0.0, 1.0, 5.0));
    prism::SessionOptions options;
    options.device = device;
    options.allowFallback = false;
    options.width = options.height = 16;
    options.camera = scene.addCamera(camera);
    options.settings.samples = 1;
    options.settings.adaptiveThreshold = 0.0f;
    options.settings.gpuTextureBudgetMiB = 64;
    options.settings.textureStreaming = false;
    scene.commit();
    prism::Session session = renderer.createSession(scene, options);
    session.render();
    // A grid of about 29 MiB more, with so much memory free; the reason when it is refused.
    auto addGrid = [&](char const* freeMebibytes) {
        const int n = 192;
        auto values = std::make_shared<std::vector<float>>();
        for (int z = 0; z < n; ++z)
            for (int y = 0; y < n; ++y)
                for (int x = 0; x < n; ++x) values->push_back(float(1 + (x + y + z) % 4));
        prism::VolumeDesc volume;
        volume.fields = {Field({n, n, n}, 1.0 / n, values)};
        Place(scene, volume);
        scene.commit();
        setFreeMemory(freeMebibytes);
        std::string message;
        try {
            session.render();
        } catch (std::exception const& error) {
            message = error.what();
        }
        setFreeMemory("");
        return message;
    };
    const std::string fits = addGrid("72");
    Check(fits.empty(), "a grid fits beside a texture on the device: " + fits);
    const std::string full = addGrid("40");
    Check(full.find("volume grids need") != std::string::npos, "grids over the free memory are refused: " + full);
}

// A pass stopped between its submissions finishes no tile and keeps the random states: repeated, it gives the image
// of a pass that was not stopped.
void StoppedPass(prism::Renderer const& renderer)
{
    prism::Scene scene = renderer.createScene({});
    prism::VolumeDesc volume;
    volume.fields = {Field({24, 24, 24}, 0.1, Blob({24, 24, 24}))};
    volume.extinction = Color3(3.0f);
    volume.albedo = Color3(1.0f);
    Place(scene, volume);
    scene.addEnvironment(WhiteEnvironment());
    scene.commit();
    SceneManager& manager = prism::detail::SceneAccess::committed(scene);
    std::string note;
    const auto gpu = prism::device::CreateDevice(device, renderer.context()->deviceOptions(), &note);
    if (!gpu || gpu->Info().kind == prism::DeviceKind::Cpu) {
        Check(false, "the GPU device is created: " + note);
        return;
    }
    gpu->SceneChanged(manager);
    constexpr int kSize = 256; // more threads than one submission of the first passes
    prism::CameraDesc camera;
    camera.cameraToWorld = prism::Constant(Translated(1.15, 1.15, 5.0));
    const prism::device::PixelTile tile{0, 0, unsigned(kSize), unsigned(kSize)};
    std::vector<unsigned int> states(size_t(kSize) * kSize);
    std::vector<Color3> colors(states.size());
    std::vector<float> coverage(states.size());
    prism::device::PassRequest request;
    request.camera = prism::camera::RayParameters(camera, {kSize, kSize, 0, 0, kSize, kSize});
    request.width = request.height = unsigned(kSize);
    request.tiles = {&tile, 1};
    request.rngStates = states.data();
    request.colors = colors.data();
    request.coverage = coverage.data();
    bool finished = false;
    request.tileFinished = [&](size_t) { finished = true; };
    auto pass = [&](int sample) {
        finished = false;
        request.sample = sample;
        gpu->RenderPass(manager, request);
        return finished;
    };
    Check(pass(0), "a pass finishes its tile");
    const std::vector<unsigned int> before = states;
    int polls = 0;
    request.abandoned = [&] { return ++polls > 1; }; // the first poll comes before the pass's submissions
    Check(!pass(1) && states == before, "a stopped pass finishes no tile and keeps the random states");
    request.abandoned = {};
    Check(pass(1), "a pass after a stopped one finishes its tile");
    const std::vector<unsigned int> repeated = states;
    const std::vector<Color3> image = colors;
    Check(pass(0) && pass(1), "repeated passes finish their tiles");
#if PRISM_TEST_METAL
    // A few pixels differ between equal passes on the shader converter's path, stopped or not.
    if (gpu->Info().kind == prism::DeviceKind::Metal && !prism::device::metal::UsesSpirvCrossPath()) return;
#endif
    Check(states == repeated && std::memcmp(colors.data(), image.data(), image.size() * sizeof(Color3)) == 0,
          "a repeated pass gives the image of one that was not stopped");
}

void MaterialWarnings(prism::Renderer const& renderer)
{
    auto warns = [&](char const* what, prism::MaterialDesc const& material, std::string const& text, size_t placed,
                     prism::DiagnosticLevel level = prism::DiagnosticLevel::Warning) {
        Slab slab(renderer, 1.0f, material, 1.0f);
        const std::string messages = Messages(slab.scene, level);
        Check(messages.find(text) != std::string::npos, std::string(what) + ": " + messages);
        Check(slab.placed().size() == placed, std::string(what) + ": the volumes placed");
        slab.scene.commit();
    };
    warns("a surface material", [] {
        prism::MaterialDesc diffuse;
        diffuse.name = "Paint";
        return diffuse;
    }(), "material Paint of a volume is not a MaterialX volume material", 1);
    const std::string two = Field("D", "density") + Field("T", "temperature") +
                            Node("multiply", "DT", "float", Input("in1", "float", "D") + Input("in2", "float", "T"));
    warns("two fields", VolumeMaterial("Two", two, "DT", "1, 1, 1", "0, 0, 0", "0"), "more than one field", 1);
    warns("a missing field", VolumeMaterial("Missing", Field("F", "flame"), "F", "1, 1, 1", "0, 0, 0", "0"),
          "reads field 'flame', which the volume does not have", 0);
    prism::MaterialDesc broken = VolumeMaterial("Broken", Field("D", "density"), "D", "1, 1, 1", "0, 0, 0", "0");
    const size_t vdf = broken.document.find("anisotropic_vdf name");
    broken.document.replace(vdf, 15, "no_such_vdf_not");
    const size_t end = broken.document.find("</anisotropic_vdf>");
    broken.document.replace(end, 18, "</no_such_vdf_not>");
    warns("a material that does not compile", broken, "material Broken failed to load", 1, prism::DiagnosticLevel::Error);

    // A volume material on a surface.
    prism::Scene scene = renderer.createScene({});
    prism::InstanceDesc ground;
    ground.prototype = scene.addMesh(Ground());
    ground.materials = {scene.addMaterial(VolumeMaterial("Fog", Field("D", "density"), "D", "1, 1, 1", "0, 0, 0", "0"))};
    scene.addInstance(ground);
    scene.commit();
    Check(Messages(scene, prism::DiagnosticLevel::Warning).find("volume material Fog is bound to a surface") !=
              std::string::npos,
          "a volume material on a surface is a warning");
}

} // namespace

int main(int argc, char** argv)
{
    ScopedCacheDir cache("volume-render");
    if (argc == 3 && std::string(argv[1]) == "--write") writePrefix = argv[2];
    const bool materials = argc == 3 && std::string(argv[1]) == "--device";
    const bool fallback = argc >= 4 && std::string(argv[1]) == "--fallback";
    if (materials || fallback) {
        const std::string name = argv[2];
        device = name == "vulkan" ? prism::DevicePreference::Vulkan
            : name == "metal" ? prism::DevicePreference::Metal : prism::DevicePreference::Cpu;
    }
    if (!prism::volume::Supported()) {
        std::printf("this build has no volume grids\n");
        return 77;
    }
    prism::Renderer renderer(Options());
    if (fallback) {
        if (renderer.devices().size() == 1) {
            std::printf("no GPU device: skipped\n");
            return 77;
        }
        Fallback(renderer, {argv + 3, argv + argc});
        return failures ? 1 : 0;
    }
    if (materials) {
        if (!std::getenv("PRISM_MATERIALX_LIBRARY_PATH")) return 77;
        ThickAlbedoOne(renderer);
        LightClasses(renderer);
        Materials(renderer);
        if (device != prism::DevicePreference::Cpu) {
            MovesBeside(renderer);
            StoppedPass(renderer);
            GridBesideTexture(renderer);
        }
        return failures ? 1 : 0;
    }
    AbsorbingSlab(renderer);
    Furnace(renderer);
    NeeAgainstPhaseSampling(renderer);
    ThickAlbedoOne(renderer);
    VolumeDepth(renderer);
    LightClasses(renderer);
    Instances(renderer);
    MovesBeside(renderer);
    Unreadable(renderer);
    if (std::getenv("PRISM_MATERIALX_LIBRARY_PATH")) {
        Materials(renderer);
        MaterialWarnings(renderer);
    }
    if (failures) return 1;
    std::printf("volume renders: ok\n");
    return 0;
}
