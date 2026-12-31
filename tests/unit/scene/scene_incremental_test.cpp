// Incremental Scene::commit (include/prism/scene.h): each dirty kind rebuilds
// only what it should (CommitResult counters), the spare revision is updated
// in place only when nothing holds it, edits then a render match a full
// rebuild bit for bit, also random ones of some hundred instances, a
// progressive render sees one revision at a time while commits run, a stress
// of rapid edits, no deadlock between commits, batch renders and progressive
// sessions of one scene, and the world-space meshes' own Embree scene beside
// instances (built only when the meshes change). CPU, the core only;
// `vulkan-moves` and `metal-moves`, named alone, check the device's instance moves.
//   prism_scene_incremental_test [test]
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>

#include "device/device.h"
#include "device/opaque_occluders.h"
#include "scene/bvh_quality.h"
#include "scene/scene_manager.h"
#include "scene/scene_internal.h"
#include "session/session_internal.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <future>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <thread>

namespace {

int failures = 0;
void note(std::string const& message) { std::cout << message << std::endl; }
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

template <class F>
void within(double seconds, std::string const& what, F&& f)
{
    auto job = std::async(std::launch::async, std::forward<F>(f));
    if (job.wait_for(std::chrono::duration<double>(seconds)) != std::future_status::ready) {
        std::cerr << "FAILED: " << what << " did not finish within " << seconds << " s (deadlock?)\n";
        std::_Exit(1);
    }
    job.get();
}

bool eventually(std::function<bool()> const& condition, double seconds = 60.0)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < deadline) {
        if (condition()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return condition();
}

prism::Matrix4d translate(double x, double y, double z)
{
    prism::Matrix4d m;
    m[3][0] = x; m[3][1] = y; m[3][2] = z;
    return m;
}

prism::Matrix4d scaled(double s, double x, double y, double z)
{
    prism::Matrix4d m = translate(x, y, z);
    m[0][0] = m[1][1] = m[2][2] = s;
    return m;
}

// A quad at z = 0 facing +Z of half size `h`: a polygon mesh or a triangle list.
prism::MeshDesc quad(bool triangles, float h)
{
    auto points = std::make_shared<std::vector<float>>(std::vector<float>{-h, -h, 0, h, -h, 0, h, h, 0, -h, h, 0});
    static const std::vector<int32_t> counts{4}, polygon{0, 1, 2, 3}, list{0, 1, 2, 0, 2, 3};
    prism::MeshDesc mesh;
    prism::BufferView p = prism::BufferView::Of(*points, 3, prism::DataType::Float32);
    p.owner = points;  // the description outlives this function
    mesh.points = prism::Constant(p);
    if (triangles) {
        mesh.faceVertexIndices = prism::BufferView::Of(list, 1, prism::DataType::Int32);
    } else {
        mesh.faceVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
        mesh.faceVertexIndices = prism::BufferView::Of(polygon, 1, prism::DataType::Int32);
    }
    return mesh;
}

prism::SpheresDesc spheres(float radius)
{
    static const std::vector<float> centers{0, 0, 0};
    auto radii = std::make_shared<std::vector<float>>(std::vector<float>{radius});
    prism::SpheresDesc desc;
    desc.centers = prism::Constant(prism::BufferView::Of(centers, 3, prism::DataType::Float32));
    desc.radii = prism::BufferView::Of(*radii, 1, prism::DataType::Float32);
    desc.radii.owner = radii;
    return desc;
}

// ── A scene's state, built fresh or reached by edits.
struct State {
    prism::Matrix4d single = translate(-2.5, 1, 0);  // the polygon quad's only instance (world space)
    prism::Matrix4d tri1 = translate(0, 1, 0), tri2 = translate(2.5, 1, 0);  // two instances of the triangle list
    prism::Matrix4d sphere = scaled(0.8, 0, -1.5, 0);
    bool tri2Visible = true;
    int singleMaterial = 0;    // 0 red, 1 green
    int tri1Material = 1;      // 0 red, 1 green, 2 glow
    Color3 red{0.8f, 0.1f, 0.1f};
    float triSize = 1.0f;      // the triangle list's half size
    float sphereRadius = 1.0f;
    float lightIntensity = 10.0f;
    Color3 environment{0.25f, 0.5f, 0.75f};
    bool extra = false;        // a second instance of the polygon quad
    bool singleVisible = true, tri1Visible = true, ballVisible = true;
    int extraTriangles = 0;    // further instances of the triangle list
    float redOpacity = 1.0f;   // below 1: a cutout
    bool strand = false, strandVisible = true;  // a curve
    bool tri2Placed = true;
    // Light and shadow linking: the light lights the polygon quads only, and
    // only the first instance of the triangle list casts its shadows.
    bool linked = false;
    bool tri1Moves = false, singleMoves = false;  // while the shutter is open
};

struct Built {
    prism::Scene scene;
    prism::MeshId polygon, triangles;
    prism::SpheresId sphere;
    prism::MaterialId red, green, glow;
    prism::InstanceId single, tri1, tri2, ball, extra, strand;
    std::vector<prism::InstanceId> extraTriangles;
    prism::LightId light;
    prism::EnvironmentId environment;
    prism::CameraId camera;
};

prism::MaterialDesc diffuse(Color3 color, float opacity = 1.0f)
{
    prism::MaterialDesc desc;
    desc.color = color;
    desc.opacity = opacity;
    return desc;
}

prism::LightDesc light(float intensity, bool linked = false)
{
    prism::LightDesc desc;
    desc.transform = prism::Constant(translate(0, 0, 4));
    desc.intensity = intensity;
    if (linked) {
        desc.lightLinkCategory = "lit";
        desc.shadowLinkCategory = "casts";
    }
    return desc;
}

// `world`, or a move from it while the shutter is open.
prism::Sampled<prism::Matrix4d> placed(prism::Matrix4d const& world, bool moves)
{
    prism::Sampled<prism::Matrix4d> samples = prism::Constant(world);
    if (!moves) return samples;
    prism::Matrix4d later = world;
    later[3][0] += 0.6;
    samples.push_back({0.5, later});
    return samples;
}

prism::EnvironmentDesc environment(Color3 color)
{
    prism::EnvironmentDesc desc;
    desc.kind = prism::EnvironmentDesc::Kind::Constant;
    desc.color = color;
    return desc;
}

prism::InstanceDesc instance(prism::MeshId mesh, prism::Matrix4d const& world, prism::MaterialId material, int primId)
{
    prism::InstanceDesc desc;
    desc.prototype = mesh;
    desc.transform = prism::Constant(world);
    desc.materials = {material};
    desc.primId = primId;
    return desc;
}

// The second instance of the triangle list.
prism::InstanceDesc second(Built const& b, State const& s)
{
    prism::InstanceDesc desc = instance(b.triangles, s.tri2, b.red, 3);
    desc.visible = s.tri2Visible;
    return desc;
}

// The second instance of the polygon quad.
prism::InstanceDesc extra(Built const& b, State const& s)
{
    prism::InstanceDesc desc = instance(b.polygon, translate(-2.5, -1.5, 0), b.red, 5);
    if (s.linked) desc.lightLinkCategories = {"lit"};
    return desc;
}

prism::InstanceDesc extraTriangle(Built const& b, int i)
{
    return instance(b.triangles, translate(1.5 + 0.5 * i, -1.5, 0.1 * i), b.green, 6 + i);
}

Built build(prism::Renderer const& renderer, State const& s)
{
    Built b{renderer.createScene()};
    prism::Scene& scene = b.scene;
    b.red = scene.addMaterial(diffuse(s.red, s.redOpacity));
    b.green = scene.addMaterial(diffuse(Color3(0.1f, 0.7f, 0.2f)));
    prism::MaterialDesc glow;
    glow.kind = prism::MaterialDesc::Kind::Emissive;
    glow.color = Color3(2.0f, 1.5f, 0.5f);
    b.glow = scene.addMaterial(glow);
    auto material = [&](int i) { return i == 0 ? b.red : i == 1 ? b.green : b.glow; };
    b.polygon = scene.addMesh(quad(false, 1.0f));
    b.triangles = scene.addMesh(quad(true, s.triSize));
    b.sphere = scene.addSpheres(spheres(s.sphereRadius));
    prism::InstanceDesc single = instance(b.polygon, s.single, material(s.singleMaterial), 1);
    single.transform = placed(s.single, s.singleMoves);
    single.visible = s.singleVisible;
    if (s.linked) single.lightLinkCategories = {"lit"};
    b.single = scene.addInstance(single);
    prism::InstanceDesc first = instance(b.triangles, s.tri1, material(s.tri1Material), 2);
    first.transform = placed(s.tri1, s.tri1Moves);
    first.visible = s.tri1Visible;
    if (s.linked) first.shadowLinkCategories = {"casts"};
    b.tri1 = scene.addInstance(first);
    if (s.tri2Placed) b.tri2 = scene.addInstance(second(b, s));
    prism::InstanceDesc ball;
    ball.prototype = b.sphere;
    ball.transform = prism::Constant(s.sphere);
    ball.materials = {b.green};
    ball.primId = 4;
    ball.visible = s.ballVisible;
    b.ball = scene.addInstance(ball);
    if (s.extra) b.extra = scene.addInstance(extra(b, s));
    for (int i = 0; i < s.extraTriangles; ++i) b.extraTriangles.push_back(scene.addInstance(extraTriangle(b, i)));
    if (s.strand) {
        static const std::vector<float> points{-0.8f, -0.3f, 0.2f, 0.7f, 0.4f, 0.3f};
        static const std::vector<int32_t> counts{2};
        static const std::vector<float> widths{0.3f, 0.2f};
        prism::CurvesDesc curves;
        curves.type = prism::CurvesDesc::Type::Linear;
        curves.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
        curves.curveVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
        curves.widths = prism::BufferView::Of(widths, 1, prism::DataType::Float32);
        prism::InstanceDesc strand;
        strand.prototype = scene.addCurves(curves);
        strand.transform = prism::Constant(translate(-1.2, 0.2, 0.3));
        strand.materials = {b.green};
        strand.primId = 9;
        strand.visible = s.strandVisible;
        b.strand = scene.addInstance(strand);
    }
    b.light = scene.addLight(light(s.lightIntensity, s.linked));
    b.environment = scene.addEnvironment(environment(s.environment));
    prism::CameraDesc camera;
    camera.cameraToWorld = prism::Constant(translate(0, 0, 8));
    camera.focalLength = 20;
    camera.nearClip = 0.1f;
    camera.farClip = 100.0f;
    b.camera = scene.addCamera(camera);
    return b;
}

bool same(Color3 const& a, Color3 const& b) { return a.x() == b.x() && a.y() == b.y() && a.z() == b.z(); }

// The edits from `a` to `z` (z differs in a few fields).
void apply(Built& b, State const& a, State const& z)
{
    prism::Scene& scene = b.scene;
    auto material = [&](int i) { return i == 0 ? b.red : i == 1 ? b.green : b.glow; };
    if (!(a.single == z.single) || a.singleMoves != z.singleMoves)
        scene.setTransform(b.single, placed(z.single, z.singleMoves));
    if (!(a.tri1 == z.tri1) || a.tri1Moves != z.tri1Moves) scene.setTransform(b.tri1, placed(z.tri1, z.tri1Moves));
    if (a.tri2Placed != z.tri2Placed) {
        if (z.tri2Placed) b.tri2 = scene.addInstance(second(b, z));
        else scene.remove(b.tri2);
    } else if (!(a.tri2 == z.tri2)) {
        scene.setTransform(b.tri2, prism::Constant(z.tri2));
    }
    if (!(a.sphere == z.sphere)) scene.setTransform(b.ball, prism::Constant(z.sphere));
    if (a.tri2Visible != z.tri2Visible) scene.setVisible(b.tri2, z.tri2Visible);
    if (a.singleVisible != z.singleVisible) scene.setVisible(b.single, z.singleVisible);
    if (a.tri1Visible != z.tri1Visible) scene.setVisible(b.tri1, z.tri1Visible);
    if (a.ballVisible != z.ballVisible) scene.setVisible(b.ball, z.ballVisible);
    if (z.strand && a.strandVisible != z.strandVisible) scene.setVisible(b.strand, z.strandVisible);
    if (a.singleMaterial != z.singleMaterial) scene.setMaterials(b.single, {material(z.singleMaterial)});
    if (a.tri1Material != z.tri1Material) scene.setMaterials(b.tri1, {material(z.tri1Material)});
    if (!same(a.red, z.red) || a.redOpacity != z.redOpacity) scene.updateMaterial(b.red, diffuse(z.red, z.redOpacity));
    if (a.triSize != z.triSize) scene.updateMesh(b.triangles, quad(true, z.triSize));
    if (a.sphereRadius != z.sphereRadius) scene.updateSpheres(b.sphere, spheres(z.sphereRadius));
    if (a.lightIntensity != z.lightIntensity) scene.updateLight(b.light, light(z.lightIntensity, z.linked));
    if (!same(a.environment, z.environment)) scene.updateEnvironment(b.environment, environment(z.environment));
    if (a.extra != z.extra) {
        if (z.extra) b.extra = scene.addInstance(extra(b, z));
        else scene.remove(b.extra);
    }
    for (int i = a.extraTriangles; i < z.extraTriangles; ++i)
        b.extraTriangles.push_back(scene.addInstance(extraTriangle(b, i)));
    for (int i = a.extraTriangles; i > z.extraTriangles; --i) {
        scene.remove(b.extraTriangles.back());
        b.extraTriangles.pop_back();
    }
}

prism::SessionOptions batchOptions(prism::CameraId camera)
{
    prism::SessionOptions options;
    options.device = prism::DevicePreference::Cpu;
    options.width = 48;
    options.height = 32;
    options.camera = camera;
    options.aovs = {prism::Aov::Color, prism::Aov::Depth, prism::Aov::PrimId, prism::Aov::InstanceId};
    options.settings.samples = 4;
    options.settings.adaptiveThreshold = 0.0f;
    return options;
}

bool sameImage(prism::Image const& a, prism::Image const& b)
{
    if (a.empty() || b.empty() || a.valueCount() != b.valueCount() || a.type() != b.type()) return false;
    if (a.type() == prism::DataType::Int32) {
        for (size_t i = 0; i < a.valueCount(); ++i)
            if (a.ints()[i] != b.ints()[i]) return false;
        return true;
    }
    return std::memcmp(a.floats(), b.floats(), a.valueCount() * sizeof(float)) == 0;
}

bool sameRender(prism::RenderResult const& a, prism::RenderResult const& b)
{
    bool same = true;
    for (auto aov : {prism::Aov::Color, prism::Aov::Depth, prism::Aov::PrimId, prism::Aov::InstanceId})
        if (!sameImage(a.aov(aov), b.aov(aov))) {
            same = false;
            prism::Image const &x = a.aov(aov), &y = b.aov(aov);
            size_t differing = 0, first = ~size_t(0);
            double largest = 0;
            for (size_t i = 0; i < x.valueCount() && i < y.valueCount(); ++i) {
                const double u = x.type() == prism::DataType::Int32 ? x.ints()[i] : x.floats()[i];
                const double v = y.type() == prism::DataType::Int32 ? y.ints()[i] : y.floats()[i];
                if (u != v) {
                    ++differing;
                    if (first == ~size_t(0)) first = i;
                    largest = std::max(largest, std::abs(u - v));
                }
            }
            if (aov == prism::Aov::PrimId && std::getenv("PRISM_TEST_DUMP")) {
                for (unsigned row = 0; row < x.height(); ++row) {
                    std::string line;
                    for (unsigned c = 0; c < x.width(); ++c) line += char('0' + 1 + x.ints()[row * x.width() + c]);
                    line += "   ";
                    for (unsigned c = 0; c < y.width(); ++c) line += char('0' + 1 + y.ints()[row * y.width() + c]);
                    std::cerr << line << '\n';
                }
            }
            std::cerr << "  " << prism::AovName(aov) << ": " << differing << " values differ (first " << first
                      << ", largest " << largest << ")" << std::endl;
        }
    return same;
}

// The colours' mean absolute difference, relative to b's mean.
float meanDifference(prism::RenderResult const& a, prism::RenderResult const& b)
{
    prism::Image const &x = a.aov(prism::Aov::Color), &y = b.aov(prism::Aov::Color);
    double difference = 0, sum = 0;
    for (size_t i = 0; i < y.valueCount(); ++i) {
        difference += std::abs(x.floats()[i] - y.floats()[i]);
        sum += std::abs(y.floats()[i]);
    }
    return float(difference / sum);
}

prism::RenderResult render(prism::Renderer const& renderer, Built const& b)
{
    prism::Session session = renderer.createSession(b.scene, batchOptions(b.camera));
    return session.render();
}

std::string describe(prism::CommitResult const& r)
{
    return "dirty " + std::to_string(r.dirty) + ", compiled " + std::to_string(r.materialsCompiled) + ", converted " +
           std::to_string(r.meshesConverted) + ", reused " + std::to_string(r.meshesReused) + ", attached " +
           std::to_string(r.placementsAttached) + ", updated " + std::to_string(r.placementsUpdated) +
           (r.accelerationShared ? ", shared" : "") + (r.revisionReused ? ", in place" : "") +
           (r.lightingRebuilt ? ", lighting" : "");
}

// Each step: edits, a commit and its counters, and the render against a
// scene built fresh in the new state.
void dirtyKinds(prism::Renderer const& renderer)
{
    State state;
    {
        // Two fresh scenes of one state render alike (the comparison's basis).
        Built a = build(renderer, state), b = build(renderer, state);
        a.scene.commit();
        b.scene.commit();
        check(sameRender(render(renderer, a), render(renderer, b)), "two fresh scenes render alike");
        check(sameRender(render(renderer, a), render(renderer, a)), "a scene renders alike twice");
    }
    Built incremental = build(renderer, state);
    prism::CommitResult r = incremental.scene.commit();
    check(r.revision == 1 && r.dirty == 127 && r.meshesConverted == 2 && r.meshesReused == 0 &&
              r.placementsAttached == 4 && r.materialsCompiled == 3 && r.lightingRebuilt,
          "the first commit builds everything (" + describe(r) + ")");
    check(r.instances == 4 && r.meshes == 2, "four placements of two meshes");
    r = incremental.scene.commit();
    check(r.revision == 1 && r.dirty == 0 && incremental.scene.revision() == 1,
          "a commit without edits publishes nothing");

    struct Step {
        std::string name;
        std::function<void(State&)> edit;
        std::function<bool(prism::CommitResult const&)> expect;
    };
    using DK = prism::DirtyKind;
    auto only = [](uint32_t bits) { return bits; };
    std::vector<Step> steps{
        {"move an instance (no spare yet: a copy of the revision)", [](State& s) { s.tri1 = translate(0.3, 1.2, 0); },
         [&](auto const& r) {
             return r.dirty == only(uint32_t(DK::Placement)) && r.meshesConverted == 0 && r.meshesReused == 2 &&
                    !r.revisionReused && r.placementsAttached == 0 && r.placementsUpdated == 1 &&
                    !r.lightingRebuilt && r.materialsCompiled == 0;
         }},
        {"move it again (the spare, in place)", [](State& s) { s.tri1 = translate(0.5, 1.1, 0); },
         [&](auto const& r) {
             return r.meshesConverted == 0 && r.revisionReused && r.placementsAttached == 0 && r.placementsUpdated == 1;
         }},
        {"a light", [](State& s) { s.lightIntensity = 20.0f; },
         [&](auto const& r) {
             return r.dirty == only(uint32_t(DK::Light)) && r.accelerationShared && r.meshesConverted == 0 &&
                    r.placementsAttached == 0 && r.lightingRebuilt;
         }},
        {"an environment", [](State& s) { s.environment = Color3(0.5f, 0.4f, 0.3f); },
         [&](auto const& r) { return r.dirty == only(uint32_t(DK::Environment)) && r.accelerationShared; }},
        {"hide an instance", [](State& s) { s.tri2Visible = false; },
         [&](auto const& r) { return r.meshesConverted == 0 && r.instances == 3; }},
        {"hide it in place", [](State& s) { s.sphere = scaled(0.8, 0.2, -1.5, 0); },
         [&](auto const& r) { return r.meshesConverted == 0 && r.revisionReused && r.instances == 3; }},
        {"show it and change materials", [](State& s) {
             s.tri2Visible = true;
             s.singleMaterial = 1;
         },
         [&](auto const& r) {
             return r.meshesConverted == 0 && r.materialsCompiled == 0 && r.instances == 4 &&
                    r.dirty == (DK::Placement | DK::Material);
         }},
        {"an emissive material", [](State& s) { s.tri1Material = 2; },
         // The spare is two commits behind: it also takes the previous
         // step's edits (tri2 shown, the single quad's material).
         [&](auto const& r) {
             return r.meshesConverted == 0 && r.revisionReused && r.placementsUpdated == 3 && r.placementsAttached == 1;
         }},
        {"recompile a material", [](State& s) { s.red = Color3(0.6f, 0.2f, 0.1f); },
         [&](auto const& r) { return r.materialsCompiled == 1 && r.meshesConverted == 0; }},
        {"a mesh's points", [](State& s) { s.triSize = 0.7f; },
         [&](auto const& r) {
             return r.dirty == only(uint32_t(DK::Prototype)) && r.meshesConverted == 1 && r.meshesReused == 1;
         }},
        {"move a world-space mesh", [](State& s) { s.single = translate(-2.7, 1.1, 0); },
         [&](auto const& r) { return r.meshesConverted == 1 && r.meshesReused == 1; }},
        {"add an instance", [](State& s) { s.extra = true; },
         [&](auto const& r) {
             return r.dirty == only(uint32_t(DK::Structure)) && r.meshesConverted == 1 && !r.revisionReused &&
                    r.instances == 5;
         }},
        {"remove it", [](State& s) { s.extra = false; },
         // The spare predates the added instance: the same placements again.
         [&](auto const& r) { return r.instances == 4 && r.revisionReused && r.meshesConverted == 0; }},
        {"a sphere's radius", [](State& s) { s.sphereRadius = 0.6f; },
         [&](auto const& r) { return r.meshesConverted == 0 && r.dirty == only(uint32_t(DK::Prototype)); }},
    };
    for (Step const& step : steps) {
        State next = state;
        step.edit(next);
        apply(incremental, state, next);
        state = next;
        const prism::CommitResult result = incremental.scene.commit();
        check(step.expect(result), step.name + ": unexpected work (" + describe(result) + ")");
        Built fresh = build(renderer, state);
        fresh.scene.commit();
        check(sameRender(render(renderer, incremental), render(renderer, fresh)),
              step.name + ": the render differs from a full rebuild");
    }
}

// A revision held by a session (here: SceneAccess::committedRevision, as the
// sessions hold it) is never updated in place.
void pinnedSpare(prism::Renderer const& renderer)
{
    State state;
    Built b = build(renderer, state);
    b.scene.commit();
    prism::detail::CommittedRevision pinned;
    {
        prism::detail::RenderLock lock(b.scene);
        pinned = prism::detail::SceneAccess::committedRevision(b.scene);
    }
    b.scene.setTransform(b.tri1, prism::Constant(translate(0.1, 1, 0)));
    b.scene.commit();  // revision 1 (pinned) becomes the spare
    b.scene.setTransform(b.tri1, prism::Constant(translate(0.2, 1, 0)));
    prism::CommitResult r = b.scene.commit();
    check(!r.revisionReused && r.placementsAttached == 0 && r.placementsUpdated == 1,
          "a revision a session holds is not updated in place: a copy of the committed one is (" + describe(r) + ")");
    check(pinned.manager->placements().size() == 4 && pinned.revision == 1,
          "the held revision keeps its placements");
    const RayHit hit = pinned.manager->cast_ray(initialize_ray(Float3(0, 1, 5), Float3(0, 0, -1)));
    check(hit.geomid != int(RTC_INVALID_GEOMETRY_ID), "the held revision still renders its own placement");
    pinned = {};
    b.scene.setTransform(b.tri1, prism::Constant(translate(0.3, 1, 0)));
    r = b.scene.commit();  // the spare: revision 2, which nothing holds
    check(r.revisionReused, "an unheld spare is updated in place (" + describe(r) + ")");
    b.scene.setTransform(b.tri1, prism::Constant(translate(0.4, 1, 0)));
    r = b.scene.commit();
    check(r.revisionReused, "and again, alternating banks (" + describe(r) + ")");
}

// The first edit updates a copy of the committed revision, which shares its
// Embree instances: a session that holds the committed revision still sees
// its instances where they were, and the edits render as a fresh scene.
void copiedRevision(prism::Renderer const& renderer)
{
    State state;
    Built b = build(renderer, state);
    b.scene.commit();
    prism::detail::CommittedRevision pinned;
    {
        prism::detail::RenderLock lock(b.scene);
        pinned = prism::detail::SceneAccess::committedRevision(b.scene);
    }
    auto hits = [](SceneManager& manager, float x) {
        const RayHit hit = manager.cast_ray(initialize_ray(Float3(x, 1, 5), Float3(0, 0, -1)));
        return hit.geomid != int(RTC_INVALID_GEOMETRY_ID);
    };
    check(hits(*pinned.manager, 0.0f), "the committed revision places tri1 at x = 0");
    State next = state;
    next.tri1 = translate(0, 4, 0);  // out of the ray's way
    apply(b, state, next);
    state = next;
    prism::CommitResult r = b.scene.commit();
    check(r.placementsAttached == 0 && r.placementsUpdated == 1, "the first edit copies (" + describe(r) + ")");
    check(hits(*pinned.manager, 0.0f), "the held revision keeps its instance where it was");
    {
        prism::detail::RenderLock lock(b.scene);
        check(!hits(*prism::detail::SceneAccess::committedRevision(b.scene).manager, 0.0f),
              "the copy moved its own instance");
    }
    // More moves, with the held revision as the spare (held: copies again).
    for (double y : {1.0, 1.3, 0.7}) {
        next.tri1 = translate(0.2, y, 0);
        next.sphere = scaled(0.8, 0.1 * y, -1.5, 0);
        apply(b, state, next);
        state = next;
        r = b.scene.commit();
        check(r.placementsAttached == 0 && r.placementsUpdated == 2, "moves update in place (" + describe(r) + ")");
        check(hits(*pinned.manager, 0.0f), "the held revision is never modified");
    }
    pinned = {};
    Built fresh = build(renderer, state);
    fresh.scene.commit();
    check(sameRender(render(renderer, b), render(renderer, fresh)), "moves of a copy render as a fresh scene");
}

// Moving an instance of a curves prototype: the moves update in place, and the
// renders match a scene built with the curves where they ended. A GPU device
// also updates its scene in place and matches the CPU within the spread of two
// seeds, which the move itself exceeds.
void curveMoves(prism::Renderer const& renderer, prism::DevicePreference preference)
{
    const bool gpu = preference != prism::DevicePreference::Cpu;
    static const std::vector<float> points{0, -1, 0, 0, 1, 0};
    static const std::vector<int32_t> counts{2};
    static const std::vector<float> widths{0.4f, 0.4f};
    struct Placed {
        prism::Scene scene;
        prism::InstanceId moved;
        prism::CameraId camera;
    };
    auto make = [&](prism::Matrix4d const& first) {
        Placed p{renderer.createScene(), {}, {}};
        prism::CurvesDesc curves;
        curves.type = prism::CurvesDesc::Type::Linear;
        curves.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
        curves.curveVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
        curves.widths = prism::BufferView::Of(widths, 1, prism::DataType::Float32);
        const prism::CurvesId prototype = p.scene.addCurves(curves);
        const prism::MaterialId red = p.scene.addMaterial(diffuse(Color3(0.8f, 0.1f, 0.1f)));
        prism::InstanceDesc desc;
        desc.prototype = prototype;
        desc.materials = {red};
        desc.transform = prism::Constant(first);
        desc.primId = 1;
        p.moved = p.scene.addInstance(desc);
        desc.transform = prism::Constant(translate(2, 0, 0));
        desc.primId = 2;
        p.scene.addInstance(desc);
        p.scene.addLight(light(10.0f));
        p.scene.addEnvironment(environment(Color3(0.25f, 0.5f, 0.75f)));
        prism::CameraDesc camera;
        camera.cameraToWorld = prism::Constant(translate(0, 0, 8));
        camera.focalLength = 20;
        camera.nearClip = 0.1f;
        camera.farClip = 100.0f;
        p.camera = p.scene.addCamera(camera);
        return p;
    };
    auto open = [&](Placed const& p, prism::DevicePreference device, unsigned seed = 0) {
        prism::SessionOptions options = batchOptions(p.camera);
        options.device = device;
        options.settings.seed = seed;
        return renderer.createSession(p.scene, options);
    };
    Placed edited = make(translate(-2, 0, 0));
    edited.scene.commit();
    prism::Session session = open(edited, preference);
    session.render();
    const prism::RenderResult unmoved = open(edited, prism::DevicePreference::Cpu).render();
    const float spread = meanDifference(open(edited, prism::DevicePreference::Cpu, 1).render(), unmoved);
    auto stats = [&] { return prism::detail::SessionAccess::device(session)->Acceleration(); };
    int step = 0;
    for (prism::Matrix4d const& to : {translate(-1.5, 0.5, 0), translate(-1, 0.2, 0), translate(-2.5, -0.4, 0)}) {
        edited.scene.setTransform(edited.moved, prism::Constant(to));
        const prism::CommitResult r = edited.scene.commit();
        check(r.placementsAttached == 0 && r.placementsUpdated == 1 && r.meshesConverted == 0,
              "move a curve instance " + std::to_string(++step) + " (" + describe(r) + ")");
        Placed fresh = make(to);
        fresh.scene.commit();
        const prism::device::AccelerationStats before = stats();
        const prism::RenderResult moved = session.render();
        check(sameRender(moved, open(fresh, preference).render()), "the moved curve instance renders as a fresh scene");
        if (!gpu) continue;
        const prism::device::AccelerationStats after = stats();
        check(after.instanceMoves - before.instanceMoves == 1 && after.scenePreparations == before.scenePreparations,
              "the device moves the curve instance in place");
        const prism::RenderResult cpu = open(fresh, prism::DevicePreference::Cpu).render();
        const float difference = meanDifference(moved, cpu), move = meanDifference(unmoved, cpu);
        note("  curve against the CPU " + std::to_string(difference) + ", two seeds " + std::to_string(spread) +
             ", the move " + std::to_string(move));
        check(difference < spread && spread < move, "the moved curve instance matches the CPU");
    }
}

void cpuCurveMoves(prism::Renderer const& renderer)
{
    curveMoves(renderer, prism::DevicePreference::Cpu);
}

// Commits that move other instances than the one before: the spare revision
// also takes the moves it missed, also after an edit of another kind.
void alternatingMoves(prism::Renderer const& renderer)
{
    State state;
    Built b = build(renderer, state);
    b.scene.commit();
    auto step = [&](std::string const& what, State const& next, size_t updated) {
        apply(b, state, next);
        state = next;
        const prism::CommitResult r = b.scene.commit();
        check(r.placementsAttached == 0 && r.placementsUpdated == updated, what + " (" + describe(r) + ")");
        Built fresh = build(renderer, state);
        fresh.scene.commit();
        check(sameRender(render(renderer, b), render(renderer, fresh)), what + ": renders as a fresh scene");
    };
    State next = state;
    next.tri1 = translate(0.3, 1.2, 0);
    step("move one instance", next, 1);
    next.tri2 = translate(2.2, 0.8, 0);
    step("move another", next, 2);
    next.sphere = scaled(0.6, 0.2, -1.4, 0);
    step("move the spheres", next, 2);
    next.tri1 = State().tri1;
    step("move the first back", next, 2);
    next.red = Color3(0.2f, 0.3f, 0.9f);
    next.tri2 = translate(2.4, 1.1, 0);
    step("move and change a material", next, 3);
    next.tri1 = translate(-0.2, 0.9, 0);
    step("move after another edit", next, 3);
    next.sphere = State().sphere;
    step("move the spheres back", next, 2);
    b.scene.setTransform(b.tri1, prism::Constant(translate(3, 3, 0)));
    b.scene.setTransform(b.tri1, prism::Constant(state.tri1));
    step("move and undo", next, 1);
}

// A commit that only moves instances keeps what every commit promises: a
// callback that can cancel it, the diagnostics of its own work and the scene's
// material count.
void moveContract(prism::Renderer const& renderer)
{
    State state;
    Built b = build(renderer, state);
    prism::LightDesc tagged = light(state.lightIntensity);
    tagged.colorSpace = "no such space";
    b.scene.updateLight(b.light, tagged);
    prism::InstanceDesc bare;  // no material: the built-in grey
    bare.prototype = b.triangles;
    bare.transform = prism::Constant(translate(0, 3, 0));
    b.scene.addInstance(bare);
    const prism::CommitResult loaded = b.scene.commit();
    check(b.scene.diagnostics().size() == 1, "the light's unknown colour space is diagnosed");

    b.scene.setTransform(b.tri1, prism::Constant(translate(0.3, 1.2, 0)));
    size_t calls = 0;
    bool cancelled = false;
    try {
        b.scene.commit([&](prism::ProgressInfo const&) { return ++calls == 0; });
    } catch (prism::Error const& error) {
        cancelled = error.code() == prism::ErrorCode::Cancelled;
    }
    check(cancelled && calls == 1 && b.scene.revision() == loaded.revision && b.scene.pendingEdits() != 0,
          "a callback that returns false cancels a commit of moves and keeps them pending");

    std::string phase;
    const prism::CommitResult moved = b.scene.commit([&](prism::ProgressInfo const& info) {
        phase = info.phase;
        return true;
    });
    check(moved.placementsUpdated == 1 && moved.placementsAttached == 0 && phase == "acceleration",
          "the cancelled move is committed with its progress (" + describe(moved) + ", phase '" + phase + "')");
    check(b.scene.diagnostics().empty(), "a commit of moves does not repeat the diagnostics of the one before");

    b.scene.setTransform(b.tri1, prism::Constant(translate(0.6, 1.2, 0)));
    const prism::CommitResult again = b.scene.commit();
    check(again.placementsUpdated == 1 && again.materials == loaded.materials,
          "a commit of moves counts the scene's materials alone (" + std::to_string(again.materials) + ", " +
              describe(again) + ")");
}

// A triangle list's only instance is placed in world space at the identity and
// through an Embree instance elsewhere: a move to the identity renders as a
// scene built there.
void moveToIdentity(prism::Renderer const& renderer)
{
    // A fan of slanted triangles: its normals do not survive a second
    // normalization unchanged.
    static const std::vector<float> points{0, 0, 1, 2, 0.3f, 0, 1.1f, 1.7f, 0.2f, -0.9f, 1.5f, -0.1f,
                                           -1.9f, -0.2f, 0.3f, -0.7f, -1.4f, 0.1f, 1.3f, -1.6f, -0.2f};
    static const std::vector<int32_t> triangles{0, 1, 2, 0, 2, 3, 0, 3, 4, 0, 4, 5, 0, 5, 6, 0, 6, 1};
    auto make = [&](prism::Matrix4d const& world) {
        Built b{renderer.createScene()};
        prism::MeshDesc mesh;
        mesh.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
        mesh.faceVertexIndices = prism::BufferView::Of(triangles, 1, prism::DataType::Int32);
        b.triangles = b.scene.addMesh(mesh);
        b.red = b.scene.addMaterial(diffuse(Color3(0.8f, 0.1f, 0.1f)));
        b.tri1 = b.scene.addInstance(instance(b.triangles, world, b.red, 1));
        b.scene.addLight(light(10.0f));
        b.scene.addEnvironment(environment(Color3(0.25f, 0.5f, 0.75f)));
        prism::CameraDesc camera;
        camera.cameraToWorld = prism::Constant(translate(0, 0, 8));
        camera.focalLength = 20;
        camera.nearClip = 0.1f;
        camera.farClip = 100.0f;
        b.camera = b.scene.addCamera(camera);
        b.scene.commit();
        return b;
    };
    Built b = make(translate(0.4, 0.2, 0));
    for (prism::Matrix4d const& world : {translate(0.6, 0.1, 0), prism::Matrix4d(), translate(-0.3, 0.2, 0)}) {
        b.scene.setTransform(b.tri1, prism::Constant(world));
        const prism::CommitResult r = b.scene.commit();
        check(sameRender(render(renderer, b), render(renderer, make(world))),
              "a lone triangle list moved to x = " + std::to_string(world[3][0]) + " renders as a fresh scene (" +
                  describe(r) + ")");
    }
}

// ── Random edits of some hundred instances: more than one chunk of the
// instance and placement tables.

template <class T>
prism::BufferView owned(std::vector<T> values, uint32_t components, prism::DataType type)
{
    return prism::BufferView::Of(std::make_shared<const std::vector<T>>(std::move(values)), components, type);
}

// A bumpy patch of n x n quads: a triangle list with normals, or a polygon
// mesh with two material slots and a constant display colour.
prism::MeshDesc patch(bool triangles, int n, float size)
{
    std::vector<float> points, normals, uvs;
    std::vector<int32_t> indices, counts, slots;
    for (int y = 0; y <= n; ++y)
        for (int x = 0; x <= n; ++x) {
            const float u = float(x) / float(n), v = float(y) / float(n);
            points.insert(points.end(), {(2 * u - 1) * size, (2 * v - 1) * size, 0.3f * size * float((x * 7 + y * 5) % 4)});
            normals.insert(normals.end(), {0.5f - u, 0.4f * v, 1.0f});
            uvs.insert(uvs.end(), {u, v});
        }
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            const int a = y * (n + 1) + x, b = a + 1, c = b + n + 1, d = a + n + 1;
            if (triangles) indices.insert(indices.end(), {a, b, c, a, c, d});
            else indices.insert(indices.end(), {a, b, c, d});
            counts.push_back(4);
            slots.push_back((x + y) % 2);
        }
    prism::MeshDesc mesh;
    mesh.points = prism::Constant(owned(std::move(points), 3, prism::DataType::Float32));
    mesh.faceVertexIndices = owned(std::move(indices), 1, prism::DataType::Int32);
    mesh.uvs = owned(std::move(uvs), 2, prism::DataType::Float32);
    mesh.uvsInterpolation = prism::Interpolation::Vertex;
    if (triangles) {
        mesh.normals = owned(std::move(normals), 3, prism::DataType::Float32);
        return mesh;
    }
    mesh.faceVertexCounts = owned(std::move(counts), 1, prism::DataType::Int32);
    mesh.faceMaterialSlots = owned(std::move(slots), 1, prism::DataType::Int32);
    mesh.primvars.push_back({"displayColor", prism::Interpolation::Constant,
                             owned(std::vector<float>{0.2f, 0.4f, size}, 3, prism::DataType::Float32)});
    return mesh;
}

// The descriptions of a scene. Scenes made from one add them in the same
// order, so the handles of one are the handles of all.
struct Model {
    std::vector<prism::MeshDesc> meshes;
    std::vector<prism::SpheresDesc> spheres;
    std::vector<prism::CurvesDesc> curves;
    std::vector<prism::MaterialDesc> materials;
    std::vector<prism::LightDesc> lights;
    prism::EnvironmentDesc environment;
    std::map<uint32_t, std::pair<prism::InstanceId, prism::InstanceDesc>> instances;  // by slot
};

struct Crowd {
    prism::Scene scene;
    std::vector<prism::PrototypeId> prototypes;
    std::vector<prism::MaterialId> materials;
    std::vector<prism::LightId> lights;
    prism::EnvironmentId environment;
    prism::CameraId camera;
};

Crowd crowd(prism::Renderer const& renderer, Model const& model)
{
    Crowd c{renderer.createScene()};
    for (auto const& mesh : model.meshes) c.prototypes.push_back(c.scene.addMesh(mesh));
    for (auto const& spheres : model.spheres) c.prototypes.push_back(c.scene.addSpheres(spheres));
    for (auto const& curves : model.curves) c.prototypes.push_back(c.scene.addCurves(curves));
    for (auto const& material : model.materials) c.materials.push_back(c.scene.addMaterial(material));
    for (auto const& light : model.lights) c.lights.push_back(c.scene.addLight(light));
    c.environment = c.scene.addEnvironment(model.environment);
    prism::CameraDesc camera;
    camera.cameraToWorld = prism::Constant(translate(0, 0, 14));
    camera.focalLength = 20;
    c.camera = c.scene.addCamera(camera);
    for (auto const& [slot, instance] : model.instances) c.scene.addInstance(instance.second);
    return c;
}

// A committed revision and the numbers of its materials.
struct Committed {
    prism::detail::CommittedRevision revision;
    std::map<Material const*, int> materials;
};

Committed committed(Crowd const& c)
{
    Committed result{prism::detail::SceneAccess::committedRevision(c.scene), {}};
    for (size_t i = 0; i < c.materials.size(); ++i)
        result.materials.emplace(prism::detail::SceneAccess::committedMaterial(c.scene, c.materials[i]), int(i));
    return result;
}

// What the placements of two revisions differ in (empty: nothing).
std::string difference(Committed const& a, Committed const& b)
{
    SceneManager const &x = *a.revision.manager, &y = *b.revision.manager;
    if (x.placements().size() != y.placements().size()) return "the number of placements";
    if (x.lightLinking != y.lightLinking || x.hasMotion() != y.hasMotion()) return "the use of linking or motion";
    auto sameTransform = [](prism::PlacementTransform const* p, prism::PlacementTransform const* q) {
        return !p == !q && (!p || (p->normal == q->normal && p->tangent == q->tangent &&
                                   p->flipOrientation == q->flipOrientation && p->mirrored == q->mirrored &&
                                   p->object == q->object && p->toWorldOrigin == q->toWorldOrigin &&
                                   p->toObjectOrigin == q->toObjectOrigin));
    };
    auto embreeTransform = [](SceneManager const& scene, int id) {
        std::array<float, 12> m{};
        rtcGetGeometryTransform(rtcGetGeometry(scene.scene, unsigned(id)), 0.0f, RTC_FORMAT_FLOAT3X4_ROW_MAJOR,
                                m.data());
        return m;
    };
    auto materials = [](Committed const& c, int id) {
        std::vector<int> numbers;  // -1: none, -2: the built-in grey
        auto add = [&](Material const* material) {
            auto found = c.materials.find(material);
            numbers.push_back(!material ? -1 : found == c.materials.end() ? -2 : found->second);
        };
        if (auto const* binding = c.revision.manager->binding(id)) {
            add(binding->fallback);
            for (size_t t = 0; t < binding->triangles.size(); ++t) add(binding->triangles.at(t));
        }
        return numbers;
    };
    auto samePrimvars = [](InstancePrimvars const* p, InstancePrimvars const* q) {
        return !p == !q && (!p || std::equal(p->values.begin(), p->values.end(), q->values.begin(), q->values.end(),
                                             [](auto const& v, auto const& w) {
                                                 return v.name == w.name && v.components == w.components &&
                                                     v.value == w.value;
                                             }));
    };
    std::map<Geometry const*, int> ofX, ofY;  // the first placement of each geometry
    for (auto const& [id, geometry] : x.placements()) {
        const std::string of = " of placement " + std::to_string(id);
        Geometry const* other = y.placedGeometry(id);
        if (!other || geometry->type != other->type || x.instanced(id) != y.instanced(id) ||
            ofX.emplace(geometry, id).first->second != ofY.emplace(other, id).first->second)
            return "the geometry" + of;
        if (!sameTransform(x.placementTransform(id), y.placementTransform(id)) ||
            !sameTransform(x.flattenedObject(id), y.flattenedObject(id)))
            return "the transform" + of;
        if (x.instanced(id) && embreeTransform(x, id) != embreeTransform(y, id)) return "the Embree transform" + of;
        if (materials(a, id) != materials(b, id)) return "the materials" + of;
        if (!samePrimvars(x.instancePrimvars(id), y.instancePrimvars(id))) return "the primvars" + of;
        if (x.linkMasks(id) != y.linkMasks(id)) return "the link masks" + of;
        auto const p = a.revision.placement(unsigned(id)), q = b.revision.placement(unsigned(id));
        if (!p || !q || p->primId != q->primId || p->instanceId != q->instanceId || p->userData != q->userData ||
            p->element(5) != q->element(5))
            return "the ids" + of;
    }
    return {};
}

// The first placement whose geometry is not the one its prototype owns (-1: none).
int misplaced(Committed const& c)
{
    for (auto const& [id, geometry] : c.revision.manager->placements())
        if (!geometry || geometry != c.revision.prototypeGeometry(unsigned(id))) return id;
    return -1;
}

// Every commit of random edits leaves the placements, the counts and the
// render of a scene made from the edited descriptions; a held revision keeps
// its own. `moving`: some instances have several transform samples and the
// shutter is open, else most commits only move instances. One session renders
// all the edited revisions; `steps` commits follow the first.
void randomEdits(prism::Renderer const& renderer, bool moving, int steps,
                 prism::DevicePreference preference = prism::DevicePreference::Cpu)
{
    std::mt19937 random(moving ? 11 : 5);
    auto pick = [&](int n) { return int(random() % unsigned(n)); };
    auto uniform = [&](double a, double b) { return a + (b - a) * (double(random()) / 4294967296.0); };
    // Sheared, mirrored in half the cases, and now and then with a w other than 1.
    auto world = [&] {
        prism::Matrix4d m;
        for (size_t r = 0; r < 3; ++r)
            for (size_t c = 0; c < 3; ++c)
                m[r][c] = r == c ? (pick(2) ? 1 : -1) * uniform(0.5, 1.2) : uniform(-0.35, 0.35);
        for (size_t c = 0; c < 3; ++c) m[3][c] = c == 0 ? uniform(-7, 7) : c == 1 ? uniform(-4.5, 4.5) : uniform(-5, 2);
        if (pick(40) == 0) m[3][3] = 1.25;
        return m;
    };
    auto transform = [&] {
        prism::Sampled<prism::Matrix4d> samples = prism::Constant(world());
        if (!moving || pick(4)) return samples;
        prism::Matrix4d later = samples[0].value;
        later[3][0] += 0.4;
        later[3][1] -= 0.2;
        samples.push_back({0.5, later});
        samples[0].time = -0.25;
        return samples;
    };
    const char* const categories[] = {"", "a", "b"};
    auto names = [&] {
        std::vector<std::string> list;
        for (int i = 1; i < 3; ++i)
            if (pick(4) == 0) list.push_back(categories[i]);
        return list;
    };

    Model model;
    for (int i = 0; i < 5; ++i) model.meshes.push_back(patch(i % 2 == 0, 2 + i, 0.3f + 0.05f * float(i)));
    constexpr int kLone = 4;  // the first instance's mesh, which no other has
    model.spheres.push_back(spheres(0.25f));
    model.spheres.push_back({prism::Constant(owned(std::vector<float>{0, 0, 0, 0.5f, 0.1f, 0, 0.9f, 0.4f, 0.2f}, 3,
                                                   prism::DataType::Float32)),
                             owned(std::vector<float>{0.2f, 0.15f, 0.25f}, 1, prism::DataType::Float32)});
    prism::CurvesDesc strands;
    strands.type = prism::CurvesDesc::Type::Linear;
    strands.points = prism::Constant(owned(std::vector<float>{-0.4f, -0.4f, 0, 0, 0.1f, 0.1f, 0.4f, 0.4f, 0,
                                                              0.4f, -0.4f, 0.2f, 0.1f, 0.5f, 0},
                                           3, prism::DataType::Float32));
    strands.curveVertexCounts = owned(std::vector<int32_t>{3, 2}, 1, prism::DataType::Int32);
    strands.widths = owned(std::vector<float>{0.2f, 0.1f, 0.15f, 0.1f, 0.2f}, 1, prism::DataType::Float32);
    model.curves.push_back(strands);
    const int prototypes = int(model.meshes.size() + model.spheres.size() + model.curves.size());
    for (Color3 color : {Color3(0.8f, 0.1f, 0.1f), Color3(0.1f, 0.8f, 0.2f), Color3(0.2f, 0.3f, 0.9f), Color3(0.6f)})
        model.materials.push_back(diffuse(color));
    model.materials.push_back(diffuse(Color3(2.0f, 1.5f, 0.5f)));
    model.materials.back().kind = prism::MaterialDesc::Kind::Emissive;
    for (int i = 0; i < 3; ++i) {
        prism::LightDesc desc = light(20.0f);
        desc.transform = prism::Constant(translate(4.0 * (i - 1), i == 1 ? 4 : 0, 6));
        desc.lightLinkCategory = categories[i];
        desc.shadowLinkCategory = categories[(i + 1) % 3];
        model.lights.push_back(desc);
    }
    model.environment = environment(Color3(0.2f, 0.25f, 0.3f));

    Crowd edited = crowd(renderer, model);
    auto materials = [&] {
        std::vector<prism::MaterialId> list;
        for (int i = pick(4); i > 0; --i)
            list.push_back(pick(6) == 0 ? prism::MaterialId{} : edited.materials[size_t(pick(30) ? pick(4) : 4)]);
        return list;
    };
    int added = 0;
    auto describeInstance = [&](int prototype) {
        prism::InstanceDesc desc;
        desc.prototype = edited.prototypes[size_t(prototype)];
        desc.transform = transform();
        desc.materials = materials();
        if (pick(4) == 0)
            for (const char* name : {"displayColor", "wear"})
                if (pick(3))
                    desc.primvars.push_back({name, prism::Interpolation::Constant,
                                             owned(std::vector<float>{float(uniform(0, 1)), float(uniform(0, 1)), 0.5f}, 3,
                                                   prism::DataType::Float32)});
        desc.visible = pick(12) != 0;
        desc.lightLinkCategories = names();
        desc.shadowLinkCategories = names();
        desc.primId = added;
        desc.instanceId = 1000 + added;
        desc.userData = uint64_t(added++) << 33;
        return desc;
    };
    auto shared = [&] { const int i = pick(prototypes - 1); return i < kLone ? i : i + 1; };
    auto add = [&](int prototype) {
        const prism::InstanceDesc desc = describeInstance(prototype);
        const prism::InstanceId id = edited.scene.addInstance(desc);
        model.instances[uint32_t(id.v)] = {id, desc};
    };
    auto any = [&]() -> auto& {
        auto found = model.instances.lower_bound(random() % (model.instances.rbegin()->first + 1));
        return *found;
    };
    add(kLone);
    for (int i = 1; i < 300; ++i) add(shared());

    prism::SessionOptions options = batchOptions(edited.camera);
    if (moving) options.settings.shutter = {-0.25, 0.25};
    options.device = preference;
    std::optional<prism::Session> session;
    std::optional<std::pair<Committed, Committed>> held;  // an edited revision, and the fresh one it equalled
    int placementsAlone = 0, inPlace = 0;
    for (int step = 0; step <= steps; ++step) {
        std::string what = "random edits " + std::to_string(step) + ":";
        for (int kinds = step ? 1 + (pick(3) == 0) : 0; kinds > 0; --kinds) {
            const int kind = pick(20), amount = 1 + pick(pick(4) ? 12 : 120);
            for (int i = 0; i < amount; ++i) {
                auto& [slot, instance] = any();
                auto& [id, desc] = instance;
                if (kind < 11) {
                    desc.transform = transform();
                    if (slot == 0 && pick(2)) desc.transform = prism::Constant(prism::Matrix4d());
                    edited.scene.setTransform(id, desc.transform);
                } else if (kind < 12) {
                    desc.visible = !desc.visible;
                    edited.scene.setVisible(id, desc.visible);
                } else if (kind < 13) {
                    desc.materials = materials();
                    edited.scene.setMaterials(id, desc.materials);
                } else if (kind < 15) {
                    add(shared());
                } else if (kind < 16) {
                    if (slot == 0 || model.instances.size() < 280) continue;
                    edited.scene.remove(id);
                    model.instances.erase(uint32_t(slot));
                } else if (kind < 17) {
                    if (slot == 0) continue;
                    // Its primvars alone (often to none), all but its prototype, or all.
                    prism::InstanceDesc other = describeInstance(shared());
                    const int change = pick(3);
                    if (change < 2) other.prototype = desc.prototype;
                    if (change == 0) desc.primvars = other.primvars;
                    else desc = std::move(other);
                    edited.scene.updateInstance(id, desc);
                }
            }
            if (kind == 17) {
                const size_t i = size_t(pick(3));
                model.lights[i].lightLinkCategory = categories[pick(3)];
                model.lights[i].shadowLinkCategory = categories[pick(3)];
                edited.scene.updateLight(edited.lights[i], model.lights[i]);
            } else if (kind == 18) {
                const size_t i = size_t(pick(5));
                model.meshes[i] = patch(i % 2 == 0, 2 + pick(4), float(uniform(0.25, 0.5)));
                edited.scene.updateMesh(edited.prototypes[i].mesh(), model.meshes[i]);
            } else if (kind == 19) {
                model.materials[0] = diffuse(Color3(float(uniform(0, 1)), 0.3f, 0.6f));
                edited.scene.updateMaterial(edited.materials[0], model.materials[0]);
            }
            what += " " + std::to_string(kind) + " x " + std::to_string(amount);
        }
        const prism::CommitResult r = edited.scene.commit();
        what += " (" + describe(r) + ")";
        placementsAlone += r.dirty == uint32_t(prism::DirtyKind::Placement);
        inPlace += r.revisionReused;
        Crowd fresh = crowd(renderer, model);
        const prism::CommitResult f = fresh.scene.commit();
        check(r.meshes == f.meshes && r.instances == f.instances && r.triangles == f.triangles &&
                  r.vertices == f.vertices && r.materials == f.materials && r.lights == f.lights,
              what + " counts what a fresh scene does");
        if (held) {
            const std::string changed = difference(held->first, held->second);
            check(changed.empty(), what + " changes " + changed + " in a held revision");
            check(misplaced(held->first) < 0, what + " changes a geometry in a held revision");
            if (pick(3) == 0) held.reset();
        }
        const Committed now = committed(edited), expected = committed(fresh);
        check(misplaced(now) < 0, what + ": placement " + std::to_string(misplaced(now)) +
                                      " does not have its prototype's geometry");
        const std::string differs = difference(now, expected);
        check(differs.empty(), what + ": " + differs + " is not a fresh scene's");
        if (!session) session.emplace(renderer.createSession(edited.scene, options));
        check(sameRender(session->render(), renderer.createSession(fresh.scene, options).render()),
              what + " renders as a fresh scene");
        for (auto const& [id, geometry] : now.revision.manager->placements()) {
            auto const placed = now.revision.placement(unsigned(id));
            auto const found = model.instances.find(uint32_t(placed ? placed->instance.v : 0));
            if (placed && found != model.instances.end() && found->second.first == placed->instance &&
                found->second.second.userData == placed->userData)
                continue;
            check(false, what + ": placement " + std::to_string(id) + " does not name its instance");
            break;
        }
        if (failures) return;
        if (!held && pick(4) == 0) held.emplace(now, expected);
    }
    note("  " + std::to_string(model.instances.size()) + " instances, " + std::to_string(placementsAlone) +
         " commits of placements alone, " + std::to_string(inPlace) + " in place");
    check(model.instances.size() > 256, "the instances fill more than one chunk of the tables");
}

void randomMoves(prism::Renderer const& renderer) { randomEdits(renderer, false, 90); }
void randomMotion(prism::Renderer const& renderer) { randomEdits(renderer, true, 30); }

void deviceRandomEdits(prism::Renderer const& renderer, prism::DevicePreference preference, prism::DeviceKind kind)
{
    State state;
    Built b = build(renderer, state);
    b.scene.commit();
    prism::SessionOptions options = batchOptions(b.camera);
    options.device = preference;
    if (prism::Session session = renderer.createSession(b.scene, options); session.device().kind != kind) {
        note("  no such device: skipped (" + session.deviceNote() + ")");
        return;
    }
    randomEdits(renderer, false, 40, preference);
    randomEdits(renderer, true, 15, preference);
}

void vulkanRandomEdits(prism::Renderer const& renderer)
{
    deviceRandomEdits(renderer, prism::DevicePreference::Vulkan, prism::DeviceKind::Vulkan);
}

void metalRandomEdits(prism::Renderer const& renderer)
{
    deviceRandomEdits(renderer, prism::DevicePreference::Metal, prism::DeviceKind::Metal);
}

// One GPU session across commits: instance moves alone update its scene in
// place, other edits and moves of emitters prepare it again; every render
// equals a fresh scene's, bit for bit.
void deviceMoves(prism::Renderer const& renderer, prism::DevicePreference preference, prism::DeviceKind kind,
                 std::string const& name)
{
    State state;
    Built b = build(renderer, state);
    b.scene.commit();
    prism::SessionOptions options = batchOptions(b.camera);
    options.device = preference;
    prism::Session session = renderer.createSession(b.scene, options);
    if (session.device().kind != kind) {
        note("  no " + name + " device: skipped (" + session.deviceNote() + ")");
        return;
    }
    auto stats = [&] { return prism::detail::SessionAccess::device(session)->Acceleration(); };
    auto freshRender = [&](State const& s) {
        Built fresh = build(renderer, s);
        fresh.scene.commit();
        prism::SessionOptions o = batchOptions(fresh.camera);
        o.device = preference;
        return renderer.createSession(fresh.scene, o).render();
    };
    check(sameRender(session.render(), freshRender(state)), "the first render equals a fresh scene's");
    struct Step {
        std::string name;
        std::function<void(State&)> edit;
        bool moves;  // updated in place
    };
    std::vector<Step> steps{
        {"move an instance", [](State& s) { s.tri1 = translate(0.3, 0.8, 0); }, true},
        {"move it again", [](State& s) { s.tri1 = translate(0.5, 0.6, 0); }, true},
        {"move it a third time", [](State& s) { s.tri1 = translate(0.4, 0.9, 0); }, true},
        {"move two instances, a sphere among them", [](State& s) {
             s.tri2 = translate(2.5, 0.8, 0);
             s.sphere = scaled(0.8, 0.3, -1.5, 0);
         }, true},
        {"mirror an instance", [](State& s) {
             s.tri2 = translate(2.5, 0.8, 0);
             s.tri2[0][0] = -1;
         }, true},
        // The dome weighs its power with the scene's bounds: the lights again.
        {"move an instance past the scene's bounds", [](State& s) { s.tri1 = translate(0.4, 1.5, 0); }, true},
        {"move an instance and change a material", [](State& s) {
             s.tri1 = translate(0.2, 1.0, 0);
             s.singleMaterial = 1;
         }, false},
        {"move after the full preparation", [](State& s) { s.tri1 = translate(0.1, 0.7, 0); }, true},
        {"an emissive material", [](State& s) { s.tri1Material = 2; }, false},
        {"move the emitter", [](State& s) { s.tri1 = translate(0.3, 0.8, 0); }, false},
        {"move a world-space mesh", [](State& s) { s.single = translate(-2.5, 0.9, 0); }, false},
        {"hide an instance", [](State& s) { s.tri2Visible = false; }, false},
        {"move a visible one", [](State& s) { s.sphere = scaled(0.8, 0.2, -1.5, 0); }, true},
    };
    for (Step const& step : steps) {
        State next = state;
        step.edit(next);
        apply(b, state, next);
        state = next;
        b.scene.commit();
        const prism::device::AccelerationStats before = stats();
        const prism::RenderResult result = session.render();
        const prism::device::AccelerationStats after = stats();
        const uint64_t moved = after.instanceMoves - before.instanceMoves;
        const uint64_t prepared = after.scenePreparations - before.scenePreparations;
        check(step.moves ? moved == 1 && prepared == 0 : moved == 0 && prepared == 1,
              step.name + ": " + std::to_string(moved) + " instance moves, " + std::to_string(prepared) +
                  " scene preparations");
        check(sameRender(result, freshRender(state)), step.name + ": the render differs from a fresh scene's");
    }
    // A commit whose moves end where they began moves nothing: Metal keeps
    // the instance structure.
    b.scene.setTransform(b.tri1, prism::Constant(translate(3, 3, 0)));
    b.scene.setTransform(b.tri1, prism::Constant(state.tri1));
    b.scene.commit();
    const prism::device::AccelerationStats before = stats();
    const prism::RenderResult result = session.render();
    const prism::device::AccelerationStats after = stats();
    check(after.scenePreparations == before.scenePreparations, "move and undo: the scene is not prepared again");
    if (kind == prism::DeviceKind::Metal)
        check(after.topLevelKept == before.topLevelKept + 1 && after.topLevelBuilt == before.topLevelBuilt,
              "move and undo: the instance structure is kept");
    check(sameRender(result, freshRender(state)), "move and undo: the render differs from a fresh scene's");
    curveMoves(renderer, preference);
}

void vulkanMoves(prism::Renderer const& renderer)
{
    deviceMoves(renderer, prism::DevicePreference::Vulkan, prism::DeviceKind::Vulkan, "Vulkan");
}

void metalMoves(prism::Renderer const& renderer)
{
    deviceMoves(renderer, prism::DevicePreference::Metal, prism::DeviceKind::Metal, "Metal");
}

// The committed revision, held as a session holds it.
prism::detail::CommittedRevision held(prism::Scene const& scene)
{
    prism::detail::RenderLock lock(scene);
    return prism::detail::SceneAccess::committedRevision(scene);
}

// Whether queries of a revision find what they find in one Embree scene that
// holds all its placements: hits, ties included, blockers and bounds.
void sameAsOneScene(prism::detail::CommittedRevision const& revision, std::string const& what)
{
    SceneManager& manager = *revision.manager;
    RTCScene all = rtcNewScene(*manager.device);
    prism::SetSceneBvhQuality(all, manager.bvhQuality);
    for (auto const& [id, geometry] : manager.placements()) {
        RTCGeometry attached = manager.attachedGeometry(id);
        check(attached && (manager.instanced(id) || attached == geometry->geom),
              what + ": placement " + std::to_string(id) + " is not attached");
        if (attached) rtcAttachGeometryByID(all, attached, unsigned(id));
    }
    rtcCommitScene(all);
    RTCBounds expected{};
    rtcGetSceneBounds(all, &expected);
    const RTCBounds bounds = manager.sceneBounds();
    check(std::memcmp(&bounds.lower_x, &expected.lower_x, 3 * sizeof(float)) == 0 &&
              std::memcmp(&bounds.upper_x, &expected.upper_x, 3 * sizeof(float)) == 0,
          what + ": the bounds are not those of one scene");
    const auto occluders = prism::device::OpaqueOccluders::Build(manager, false);
    size_t differing = 0, blockers = 0, hits = 0;
    for (int y = 0; y < 90; ++y)
        for (int x = 0; x < 120; ++x) {
            const RTCRay ray = initialize_ray(Float3(-5 + float(x) / 12, -3.7f + float(y) / 12, 5),
                                              Float3(0.02f * float(x % 5), 0.01f * float(y % 7), -1));
            const RTCRayHit found = manager.intersectRaw(prism::PathRay{ray, {}, nullptr});
            RTCRayHit one{};
            one.ray = ray;
            one.hit.geomID = one.hit.primID = one.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
            rtcIntersect1(all, &one);
            const bool hit = one.hit.geomID != RTC_INVALID_GEOMETRY_ID;
            hits += hit;
            if (found.hit.geomID != one.hit.geomID ||
                (hit && (found.hit.instID[0] != one.hit.instID[0] || found.hit.primID != one.hit.primID ||
                         found.ray.tfar != one.ray.tfar || found.hit.u != one.hit.u || found.hit.v != one.hit.v)))
                ++differing;
            RTCRay a = ray, b = ray;
            if (occluders.occluded(manager, a) != occluders.occluded(manager, b, all)) ++blockers;
        }
    check(hits > 0 && differing == 0, what + ": " + std::to_string(differing) + " hits are not those of one scene");
    check(blockers == 0, what + ": " + std::to_string(blockers) + " blockers are not those of one scene");
    rtcReleaseScene(all);
}

// World-space meshes beside Embree instances have an Embree scene of their own
// (SceneManager::meshScene). Only a commit that changes those meshes builds it,
// a held revision keeps its own, and every edit renders as a fresh scene.
void worldMeshes(prism::Renderer const& renderer)
{
    struct Step {
        std::string name;
        std::function<void(State&)> edit;
        uint64_t builds;  // of the meshes' scene
        bool apart;       // the meshes have a scene of their own
    };
    const std::vector<Step> steps{
        {"move an instance", [](State& s) { s.tri1 = translate(0.2, 1, 0); }, 0, true},
        {"move it again", [](State& s) { s.tri1 = translate(0.4, 1, 0); }, 0, true},
        // Coplanar with the mesh, which wins the tie.
        {"move it onto the mesh", [](State& s) { s.tri1 = translate(-2, 1.2, 0); }, 0, true},
        {"move the sphere", [](State& s) { s.sphere = scaled(0.7, 0.3, -1.4, 0); }, 0, true},
        {"the instance's material", [](State& s) { s.tri1Material = 0; }, 0, true},
        {"the mesh's material and a move", [](State& s) {
             s.singleMaterial = 1;
             s.tri1 = translate(-1.8, 1.1, 0);
         }, 0, true},
        {"the mesh's material again", [](State& s) { s.singleMaterial = 0; }, 0, true},
        {"a cutout", [](State& s) { s.redOpacity = 0.4f; }, 0, true},
        {"opaque again", [](State& s) { s.redOpacity = 1.0f; }, 0, true},
        {"the light", [](State& s) { s.lightIntensity = 14.0f; }, 0, true},
        {"move after the light", [](State& s) { s.tri2 = translate(2.3, 0.9, 0); }, 0, true},
        {"move the mesh", [](State& s) { s.single = translate(-2.4, 1.3, 0); }, 1, true},
        {"move the mesh and an instance", [](State& s) {
             s.single = translate(-2.3, 1.1, 0);
             s.tri1 = translate(0, 1, 0.5);
         }, 1, true},
        {"hide an instance", [](State& s) { s.tri2Visible = false; }, 0, true},
        {"show it", [](State& s) { s.tri2Visible = true; }, 0, true},
        {"add instances", [](State& s) { s.extraTriangles = 2; }, 0, true},
        {"move beside them", [](State& s) { s.tri1 = translate(0.1, 0.9, 0.5); }, 0, true},
        {"remove one", [](State& s) { s.extraTriangles = 1; }, 0, true},
        {"another shape for the instances", [](State& s) { s.triSize = 0.8f; }, 0, true},
        {"hide the mesh", [](State& s) { s.singleVisible = false; }, 0, false},
        {"show the mesh, which the spare still has", [](State& s) { s.singleVisible = true; }, 0, true},
        {"hide it again", [](State& s) { s.singleVisible = false; }, 0, false},
        {"move without it", [](State& s) { s.tri1 = translate(-0.3, 0.8, 0); }, 0, false},
        {"show it and move", [](State& s) {
             s.singleVisible = true;
             s.tri1 = translate(-0.2, 0.8, 0);
         }, 1, true},
        // Two placements of the polygon quad: Embree instances of a prototype.
        {"place the mesh twice", [](State& s) { s.extra = true; }, 0, false},
        {"move beside the prototype", [](State& s) { s.tri1 = translate(0.2, 0.9, 0); }, 0, false},
        {"place it once again", [](State& s) { s.extra = false; }, 1, true},
        {"move beside it", [](State& s) { s.tri1 = translate(0.3, 0.9, 0); }, 0, true},
        // The meshes go to the top level, and back.
        {"hide every instance", [](State& s) {
             s.tri1Visible = s.tri2Visible = s.ballVisible = s.strandVisible = false;
             s.extraTriangles = 0;
         }, 0, false},
        {"move the mesh alone", [](State& s) { s.single = translate(-1, 0.5, 0); }, 0, false},
        {"hide everything", [](State& s) { s.singleVisible = false; }, 0, false},
        {"show the mesh", [](State& s) { s.singleVisible = true; }, 0, false},
        {"show an instance", [](State& s) { s.tri1Visible = true; }, 1, true},
        // A triangle list's only instance is in world space at the identity.
        {"remove the hidden instance", [](State& s) { s.tri2Placed = false; }, 0, true},
        {"the triangle list in world space", [](State& s) { s.tri1 = prism::Matrix4d(); }, 0, false},
        {"a material there", [](State& s) { s.singleMaterial = 1; }, 0, false},
        {"the triangle list as an instance again", [](State& s) { s.tri1 = translate(0.2, 0.7, 0.1); }, 1, true},
        {"show the sphere and the curve", [](State& s) { s.ballVisible = s.strandVisible = true; }, 0, true},
        {"the triangle list in world space beside them", [](State& s) { s.tri1 = prism::Matrix4d(); }, 1, true},
        {"as an instance, as the spare has it", [](State& s) { s.tri1 = translate(0.3, 0.7, 0.1); }, 0, true},
        {"place the second instance", [](State& s) { s.tri2Placed = s.tri2Visible = true; }, 0, true},
        {"an instance that moves in time", [](State& s) { s.tri1Moves = true; }, 0, true},
        {"a mesh that moves in time", [](State& s) { s.singleMoves = true; }, 0, true},
        {"still again", [](State& s) { s.tri1Moves = s.singleMoves = false; }, 0, true},
        {"move at the end", [](State& s) { s.tri1 = translate(0.5, 0.9, 0); }, 0, true},
    };
    for (const bool linked : {false, true}) {
        State state;
        state.linked = linked;
        state.strand = !linked;
        Built b = build(renderer, state);
        b.scene.commit();
        prism::SessionOptions options = batchOptions(b.camera);
        options.settings.shutter = {0.0, 0.5};
        prism::Session session = renderer.createSession(b.scene, options);
        auto builds = [&] { return prism::detail::SceneAccess::meshLevelBuilds(b.scene); };
        check(builds() == 1 && held(b.scene).manager->meshScene, "the first commit builds the meshes' scene once");
        for (Step const& step : steps) {
            State next = state;
            step.edit(next);
            apply(b, state, next);
            state = next;
            const uint64_t before = builds();
            const prism::CommitResult result = b.scene.commit();
            const std::string what = step.name + " (" + (linked ? "linked, " : "") + describe(result) + ")";
            check(builds() - before == step.builds, what + ": built the meshes' scene " +
                      std::to_string(builds() - before) + " times instead of " + std::to_string(step.builds));
            const prism::detail::CommittedRevision now = held(b.scene);
            check(bool(now.manager->meshScene) == step.apart,
                  what + ": the meshes' own scene is " + (step.apart ? "missing" : "there"));
            if (now.manager->placements().size() > 0) sameAsOneScene(now, what);
            Built fresh = build(renderer, state);
            fresh.scene.commit();
            prism::SessionOptions freshOptions = options;
            freshOptions.camera = fresh.camera;
            check(sameRender(session.render(), renderer.createSession(fresh.scene, freshOptions).render()),
                  what + ": the render differs from a fresh scene's");
        }
    }

    // Held revisions keep their meshes while later ones share or replace them.
    State state;
    Built b = build(renderer, state);
    b.scene.commit();
    auto placement = [](prism::detail::CommittedRevision const& revision, float y) {
        return revision.manager->cast_ray(initialize_ray(Float3(-2.5f, y, 5), Float3(0, 0, -1))).geomid;
    };
    const prism::detail::CommittedRevision first = held(b.scene);
    const int mesh = placement(first, 1.0f);
    check(mesh >= 0 && !first.manager->instanced(mesh), "a hit on a world-space mesh has its placement's id");
    b.scene.setTransform(b.tri1, prism::Constant(translate(0.2, 1, 0)));
    b.scene.commit();
    const prism::detail::CommittedRevision second = held(b.scene);
    check(second.manager->meshScene == first.manager->meshScene, "moving an instance shares the meshes' scene");
    for (double y : {-1.5, -1.6, -1.7}) {
        b.scene.setTransform(b.single, prism::Constant(translate(-2.5, y, 0)));
        b.scene.commit();
    }
    const prism::detail::CommittedRevision last = held(b.scene);
    check(last.manager->meshScene != first.manager->meshScene && placement(last, 1.0f) != mesh &&
              placement(last, -1.7f) == mesh, "moving the mesh gives the new revision its own");
    check(placement(first, 1.0f) == mesh && placement(second, 1.0f) == mesh, "the held revisions keep theirs");

    // Meshes alone stay in the top level.
    prism::Scene alone = renderer.createScene();
    const prism::InstanceId only = alone.addInstance(
        instance(alone.addMesh(quad(false, 1.0f)), prism::Matrix4d(), alone.addMaterial(diffuse(state.red)), 1));
    alone.addLight(light(1.0f));
    alone.commit();
    alone.setTransform(only, prism::Constant(translate(1, 0, 0)));
    alone.commit();
    check(!held(alone).manager->meshScene && prism::detail::SceneAccess::meshLevelBuilds(alone) == 0,
          "a scene of world-space meshes alone keeps them in the top level");
}

// A progressive render while another thread commits: every published image
// is of one revision (both quads always share a material and an offset), and
// the final image equals a fresh scene's.
void consistentRevision(prism::Renderer const& renderer)
{
    State state;
    state.tri1Material = 0;  // red, as the second instance: the first revision shares a material too
    Built b = build(renderer, state);
    b.scene.commit();
    prism::SessionOptions options = batchOptions(b.camera);
    options.aovs = {prism::Aov::Color, prism::Aov::Albedo, prism::Aov::PrimId};
    options.settings.samples = 1 << 20;
    options.progressive.adaptivePreview = false;
    options.progressive.refinementDelayMs = 0;
    prism::Session session = renderer.createSession(b.scene, options);
    session.start();
    // The albedo difference of prim 2's first pixel and prim 3's, or a
    // negative value when the images do not show both.
    auto difference = [&](prism::Image const& albedo, prism::Image const& ids) {
        if (albedo.empty() || ids.empty() || albedo.pixelCount() != ids.pixelCount()) return -1.0f;
        float a2 = -1, a3 = -1;
        for (size_t p = 0; p < ids.pixelCount(); ++p) {
            const int id = ids.ints()[p];
            if (id == 2 && a2 < 0) a2 = albedo.floats()[p * albedo.channels()];
            if (id == 3 && a3 < 0) a3 = albedo.floats()[p * albedo.channels()];
        }
        return a2 >= 0 && a3 >= 0 ? std::abs(a2 - a3) : -1.0f;
    };
    // Images published mid-accumulation may pair an id image and an albedo
    // of different passes; only flag clear mixes.
    auto mixes = [](float difference) { return difference > 0.3f; };
    // The first revision, before any edit: the invariant holds from the
    // start (the checks below cannot tell this revision from the others).
    float first = -1;
    check(eventually([&] {
              first = difference(session.aov(prism::Aov::Albedo), session.aov(prism::Aov::PrimId));
              return first >= 0;
          }),
          "the progressive render publishes");
    check(!mixes(first), "the first revision's quads share a material (" + std::to_string(first) + ")");
    std::atomic<bool> done{false};
    std::atomic<int> commits{0};
    std::thread editor([&] {
        for (int i = 0; i < 60; ++i) {
            const bool odd = i % 2 == 1;
            // Both triangle-list instances take the same material and offset.
            b.scene.setMaterials(b.tri1, {odd ? b.red : b.green});
            b.scene.setMaterials(b.tri2, {odd ? b.red : b.green});
            const double offset = 0.25 * (i % 4);
            b.scene.setTransform(b.tri1, prism::Constant(translate(0 + offset, 1, 0)));
            b.scene.setTransform(b.tri2, prism::Constant(translate(2.5 + offset, 1, 0)));
            if (i % 7 == 3) b.scene.updateLight(b.light, light(10.0f + float(i)));
            b.scene.commit();
            ++commits;
            std::this_thread::sleep_for(std::chrono::milliseconds(i % 3));
        }
        done = true;
    });
    int images = 0, mixed = 0;
    within(300, "commits beside a progressive render", [&] {
        while (!done) {
            const prism::Image albedo = session.aov(prism::Aov::Albedo);
            const prism::Image ids = session.aov(prism::Aov::PrimId);
            const float d = difference(albedo, ids);
            if (d >= 0) {
                ++images;
                if (mixes(d)) ++mixed;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    editor.join();
    note("  " + std::to_string(images) + " images checked (" + std::to_string(mixed) + " pairs across revisions), " +
         std::to_string(commits.load()) + " commits");
    check(images > 0, "images were published while committing");
    // aov() of two AOVs is two calls: a new revision can land between
    // them. Accept a few such pairs, never most.
    check(mixed * 10 <= images, "images mix revisions (" + std::to_string(mixed) + " of " + std::to_string(images) + ")");
    session.cancel();
    session.wait();
}

// Rapid random edits of every kind with a progressive session running; at
// the end the incremental scene renders as a fresh one.
void stress(prism::Renderer const& renderer)
{
    State state;
    Built b = build(renderer, state);
    b.scene.commit();
    prism::SessionOptions options = batchOptions(b.camera);
    options.settings.samples = 1 << 20;
    prism::Session progressive = renderer.createSession(b.scene, options);
    progressive.start();
    std::mt19937 random(12345);
    auto pick = [&](int n) { return int(random() % unsigned(n)); };
    size_t reused = 0, shared = 0;
    within(600, "rapid edits", [&] {
        for (int i = 0; i < 150; ++i) {
            State next = state;
            const int edits = 1 + pick(3);
            for (int e = 0; e < edits; ++e) {
                switch (pick(10)) {
                case 0: next.tri1 = translate(0.1 * pick(10), 1, 0); break;
                case 1: next.tri2 = translate(2.5, 0.1 * pick(10), 0); break;
                case 2: next.tri2Visible = !next.tri2Visible; break;
                case 3: next.singleMaterial = pick(2); break;
                case 4: next.tri1Material = pick(3); break;
                case 5: next.lightIntensity = 5.0f + float(pick(10)); break;
                case 6: next.environment = Color3(0.1f * float(pick(5)), 0.3f, 0.5f); break;
                case 7: next.extra = !next.extra; break;
                case 8: next.single = translate(-2.5 - 0.1 * pick(5), 1, 0); break;
                case 9: next.triSize = 0.6f + 0.1f * float(pick(5)); break;
                }
            }
            apply(b, state, next);
            state = next;
            const prism::CommitResult r = b.scene.commit();
            reused += r.revisionReused;
            shared += r.accelerationShared;
        }
    });
    note("  " + std::to_string(reused) + " in place, " + std::to_string(shared) + " shared acceleration");
    progressive.cancel();
    progressive.wait();
    check(reused > 0, "rapid edits reuse the spare revision");
    Built fresh = build(renderer, state);
    fresh.scene.commit();
    check(sameRender(render(renderer, b), render(renderer, fresh)), "after rapid edits the render matches a full rebuild");
}

// Commits, batch renders and two progressive sessions of one scene at once.
void noDeadlock(prism::Renderer const& renderer)
{
    State state;
    Built b = build(renderer, state);
    b.scene.commit();
    prism::SessionOptions options = batchOptions(b.camera);
    options.settings.samples = 1 << 20;
    prism::Session first = renderer.createSession(b.scene, options);
    prism::SessionOptions other = options;
    other.settings.maxDepth = 3;
    prism::Session second = renderer.createSession(b.scene, other);
    prism::Session batch = renderer.createSession(b.scene, batchOptions(b.camera));
    first.start();
    second.start();
    within(600, "commits, batch renders and progressive sessions together", [&] {
        std::thread renders([&] {
            for (int i = 0; i < 6; ++i) (void)batch.render();
        });
        for (int i = 0; i < 40; ++i) {
            b.scene.setTransform(b.tri1, prism::Constant(translate(0.05 * i, 1, 0)));
            if (i % 5 == 0) b.scene.updateEnvironment(b.environment, environment(Color3(0.1f * float(i % 4), 0.2f, 0.3f)));
            b.scene.commit();
        }
        renders.join();
        check(eventually([&] { return first.status().revision == b.scene.revision(); }),
              "the first progressive session takes the last revision");
        check(eventually([&] { return second.status().revision == b.scene.revision(); }),
              "the second progressive session takes the last revision");
        first.cancel();
        second.cancel();
        first.wait();
        second.wait();
    });
}

} // namespace

int main(int argc, char** argv)
{
    try {
        prism::RendererOptions options = prism::RendererOptions::FromEnvironment();
        options.color = {};
        options.color.workingSpace = "lin_rec709";
        prism::Renderer renderer(options);
        const std::string only = argc > 1 ? argv[1] : "";
        // GPU tests run only when named.
        auto run = [&](const char* name, void (*f)(prism::Renderer const&), bool gpu = false) {
            if (only.empty() ? gpu : only != name) return;
            note(name);
            f(renderer);
        };
        run("dirty-kinds", dirtyKinds);
        run("pinned-spare", pinnedSpare);
        run("copied-revision", copiedRevision);
        run("curve-moves", cpuCurveMoves);
        run("alternating-moves", alternatingMoves);
        run("move-contract", moveContract);
        run("move-to-identity", moveToIdentity);
        run("world-meshes", worldMeshes);
        run("random-edits", randomMoves);
        run("random-motion", randomMotion);
        run("vulkan-moves", vulkanMoves, true);
        run("metal-moves", metalMoves, true);
        run("vulkan-random-edits", vulkanRandomEdits, true);
        run("metal-random-edits", metalRandomEdits, true);
        run("consistent-revision", consistentRevision);
        run("stress", stress);
        run("no-deadlock", noDeadlock);
    } catch (std::exception const& error) {
        std::cerr << "FAILED: unexpected exception: " << error.what() << '\n';
        return 1;
    }
    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "incremental commit tests passed\n";
    return 0;
}
