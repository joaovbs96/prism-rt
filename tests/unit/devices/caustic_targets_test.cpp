// Where the caustic pass aims its light paths (CausticTargets,
// src/device/caustic_scene.h): spheres that hold every vertex of the scene's
// smooth surfaces and nothing for the others, for meshes with one material or
// some smooth triangles, instances moved and scaled unevenly, single and
// batched analytic spheres and curves; at most 32 of them, the same list
// whatever the order of the placements; and nothing for surfaces too wide to
// aim at, alone or beside one that is not. The CPU device and the GPU devices'
// shared code build them once, for frames that trace light paths. Distant
// lights carry the scene's box, take nothing from the lamps' list, have discs of
// their own, where a ball keeps its own beside a mirror floor or a window, and
// are left out for the GPU devices.
#include "device/caustic_scene.h"
#include "device/cpu/cpu_device.h"
#include "device/gpu/gpu_device.h"
#include "device/light_table.h"
#include "integrator/caustic.h"
#include "scene/batched_spheres.h"
#include "scene/curve_geometry.h"
#include "scene/scene_manager.h"

#include <embree4/rtcore.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using prism::device::CausticTargets;
using prism::device::LightTable;
namespace gpu = prism::device::gpu;

int failures = 0;
void Check(bool ok, std::string const& what)
{
    if (ok) return;
    std::cerr << "FAILED: " << what << "\n";
    ++failures;
}

class Smooth : public Material {
public:
    explicit Smooth(bool smooth) : smooth(smooth) {}
    bool smoothLobes() const override { return smooth; }
    Float3 sample_direction(const RayHit&, unsigned int&) override { return Float3(0.0f); }
    Color3 evaluate_color(const Float3&, const Float3&, const Float3&, Float3&, float, float, unsigned int&) override
    {
        return Color3(0.5f);
    }
    bool smooth;
};

RTCDevice device = nullptr;

// A scene with what it holds, and the smooth points that some target has to contain.
struct TestScene {
    SceneManager scene{device, prism::color::ColorManagement::Create({})};
    Smooth glass{true}, wood{false};
    std::vector<std::unique_ptr<Geometry>> geometry;
    std::vector<RTCScene> prototypes;
    std::vector<Float3> points;
    LightTable lights;
    std::vector<float4> aim; // the last build's

    explicit TestScene(std::vector<LightRecord> lamps = {Lamp(Float3(0.0f, 10.0f, 0.0f), 0.1f)})
    {
        lights.records = std::move(lamps);
        lights.analyticCount = uint32_t(lights.records.size());
    }
    ~TestScene()
    {
        for (RTCScene prototype : prototypes) rtcReleaseScene(prototype);
    }

    static LightRecord Lamp(Float3 p, float radius)
    {
        LightRecord light{};
        light.info = uint4(kLightSphere, 0u, kLightTextureNone, 0u);
        light.p0 = float4(p.x(), p.y(), p.z(), radius);
        light.radiance = float4(1.0f, 1.0f, 1.0f, 0.0f);
        light.n.w = 1.0f;
        return light;
    }

    Mesh* box(Float3 low, Float3 high, Material* material)
    {
        auto mesh = std::make_unique<Mesh>();
        for (int i = 0; i < 8; ++i) {
            mesh->vertices.push_back(Float3(i & 1 ? high.x() : low.x(), i & 2 ? high.y() : low.y(), i & 4 ? high.z() : low.z()));
            mesh->normals.push_back(Float3(0.0f, 1.0f, 0.0f));
            mesh->texcoords.push_back(Float2(0.0f, 0.0f));
        }
        const int quads[6][4] = {{0, 1, 3, 2}, {4, 6, 7, 5}, {0, 4, 5, 1}, {2, 3, 7, 6}, {0, 2, 6, 4}, {1, 5, 7, 3}};
        for (auto const& q : quads)
            for (int k : {0, 1, 2, 0, 2, 3}) mesh->indices.push_back(unsigned(q[k]));
        for (int t = 0; t < 12; ++t) mesh->material_mapping[t] = 0;
        mesh->materials[0] = material;
        Mesh* result = mesh.get();
        geometry.push_back(std::move(mesh));
        return result;
    }
    void attach(Geometry* placed) { scene.place(int(placed->setupEmbree(*scene.device, scene.scene)), placed, false); }
    RTCScene prototype(Geometry* geometry)
    {
        RTCScene of = rtcNewScene(device);
        geometry->setupEmbree(device, of);
        rtcCommitScene(of);
        prototypes.push_back(of);
        return of;
    }
    // rows: 3 x 4, row-major.
    int instance(Geometry* geometry, std::array<float, 12> const& rows) { return instance(geometry, prototype(geometry), rows); }
    int instance(Geometry* geometry, RTCScene of, std::array<float, 12> const& rows)
    {
        RTCGeometry geom = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_INSTANCE);
        rtcSetGeometryInstancedScene(geom, of);
        rtcSetGeometryTransform(geom, 0, RTC_FORMAT_FLOAT3X4_ROW_MAJOR, rows.data());
        rtcCommitGeometry(geom);
        const int id = int(rtcAttachGeometry(scene.scene, geom));
        rtcReleaseGeometry(geom);
        scene.place(id, geometry, true);
        return id;
    }
    void expect(std::vector<Float3> const& vertices) { points.insert(points.end(), vertices.begin(), vertices.end()); }
    void expectSphere(Float3 centre, float radius)
    {
        for (int i = 0; i < 64; ++i) {
            const float z = 1.0f - 2.0f * (float(i) + 0.5f) / 64.0f, phi = 2.4f * float(i), r = std::sqrt(1.0f - z * z);
            points.push_back(centre + Float3(r * std::cos(phi), r * std::sin(phi), z) * radius);
        }
    }

    std::vector<float4> build()
    {
        scene.commitScene();
        aim = CausticTargets(scene, lights.records);
        if (aim.empty()) return {};
        return {aim.begin() + 1, aim.begin() + 1 + asuint(aim[0].x)};
    }
    bool leftOut() const { return !aim.empty() && asuint(aim[0].z) != 0u; }
};

bool Holds(float4 target, Float3 p)
{
    return std::hypot(double(p.x()) - target.x, double(p.y()) - target.y, double(p.z()) - target.z) < target.w;
}

// `count`: the number of targets, or with `least` the most there may be.
void Covered(std::string const& name, TestScene& scene, size_t count, size_t least = 0)
{
    const std::vector<float4> targets = scene.build();
    Check(targets.size() <= count && targets.size() >= (least ? least : count),
          name + ": " + std::to_string(targets.size()) + " targets, not " + std::to_string(count));
    size_t outside = 0;
    for (Float3 const& p : scene.points)
        outside += std::none_of(targets.begin(), targets.end(), [&](float4 t) { return Holds(t, p); });
    Check(outside == 0, name + ": " + std::to_string(outside) + " smooth points outside every target");
    Check(!scene.leftOut(), name + ": something is left out");
    Check(std::is_sorted(targets.begin(), targets.end(), [](float4 a, float4 b) { return a.x < b.x; }), name + ": the list is not in order");
}

void Kinds()
{
    {
        TestScene s;
        Mesh* glass = s.box(Float3(-1.0f, 0.0f, -0.3f), Float3(-0.6f, 1.0f, 0.3f), &s.glass);
        s.attach(glass);
        s.attach(s.box(Float3(0.0f, 0.0f, 0.0f), Float3(1.0f, 1.0f, 1.0f), &s.wood));
        s.expect(glass->vertices);
        Covered("a mesh", s, 1);
        const float4 target = s.build().front();
        Check(std::abs(target.w - std::sqrt(0.2f * 0.2f + 0.5f * 0.5f + 0.3f * 0.3f)) < 0.003f, "a mesh: the sphere is loose");
        s.scene.disabled_placements.insert(0);
        Check(s.build().empty(), "a hidden mesh");
    }
    {
        // Two triangles of a box, by the mesh's own materials and by a binding.
        for (const bool bound : {false, true}) {
            TestScene s;
            Mesh* mesh = s.box(Float3(1.0f, 0.0f, 1.0f), Float3(3.0f, 1.0f, 2.0f), &s.wood);
            if (!bound) {
                mesh->materials[1] = &s.glass;
                mesh->material_mapping[2] = mesh->material_mapping[3] = 1;
            }
            s.attach(mesh);
            if (bound) {
                std::vector<Material*> table(12, nullptr);
                table[2] = table[3] = &s.glass;
                s.scene.bind(0, {&s.wood, TriangleMaterials(std::move(table))});
            }
            for (int k = 6; k < 12; ++k) s.expect({mesh->vertices[mesh->indices[size_t(k)]]});
            Covered(bound ? "a bound subset" : "a mesh's own subset", s, 1);
            Check(s.build().front().w < 1.2f, "a subset: the sphere is around the whole mesh");
        }
        // A binding hides the mesh's own materials.
        TestScene s;
        s.attach(s.box(Float3(0.0f), Float3(1.0f), &s.glass));
        s.scene.bind(0, {&s.wood, {}});
        Check(s.build().empty(), "a mesh bound to another material");
    }
    {
        // Turned, sheared, scaled unevenly and mirrored.
        const std::array<std::array<float, 12>, 3> transforms = {{{0.0f, -2.0f, 0.0f, 3.0f, 0.3f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.5f, 0.0f},
                                                                   {1.0f, 0.7f, 0.0f, -4.0f, 0.0f, 1.0f, 0.2f, 0.0f, 0.4f, 0.0f, 1.5f, 1.0f},
                                                                   {-1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, -5.0f}}};
        TestScene s;
        for (auto const& m : transforms) {
            Mesh* prototype = s.box(Float3(-0.5f, -0.1f, -0.4f), Float3(0.5f, 0.6f, 0.4f), &s.glass);
            s.instance(prototype, m);
            for (Float3 const& v : prototype->vertices)
                s.expect({Float3(m[0] * v.x() + m[1] * v.y() + m[2] * v.z() + m[3], m[4] * v.x() + m[5] * v.y() + m[6] * v.z() + m[7],
                                 m[8] * v.x() + m[9] * v.y() + m[10] * v.z() + m[11])});
        }
        Covered("instances", s, 3);
        // A rigid motion keeps the radius: the bound of the scale is exact.
        for (float4 const& t : s.build())
            if (t.z < -4.0f) Check(t.w < 0.735f, "instances: a mirrored one has a loose sphere");
    }
    {
        TestScene s;
        auto sphere = std::make_unique<Sphere>(Float3(-3.0f, 1.0f, 0.0f), 0.5f, &s.glass);
        s.attach(sphere.get());
        s.expectSphere(Float3(-3.0f, 1.0f, 0.0f), 0.5f);
        s.geometry.push_back(std::move(sphere));
        auto batch = std::make_unique<BatchedSpheres>();
        batch->entries = {{Float3(2.0f, 1.0f, 0.0f), 0.3f, &s.glass}, {Float3(3.0f, 1.0f, 0.0f), 0.2f, &s.wood}, {Float3(4.0f, 1.0f, 0.0f), 0.4f, &s.glass}};
        s.attach(batch.get());
        s.expectSphere(Float3(2.0f, 1.0f, 0.0f), 0.3f);
        s.expectSphere(Float3(4.0f, 1.0f, 0.0f), 0.4f);
        s.geometry.push_back(std::move(batch));
        auto moved = std::make_unique<Sphere>(Float3(0.0f), 1.0f, &s.glass);
        s.instance(moved.get(), {0.5f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5f, 0.0f, 1.0f, 0.0f, 0.0f, 0.5f, 5.0f});
        s.expectSphere(Float3(0.0f, 1.0f, 5.0f), 0.5f);
        s.geometry.push_back(std::move(moved));
        Covered("analytic spheres", s, 4);
        for (float4 const& t : s.build()) Check(!Holds(t, Float3(3.0f, 1.0f, 0.0f)), "a batch: a sphere that is not smooth has a target");
    }
    {
        prism::CurvesDesc desc;
        const std::vector<int> counts = {3};
        const std::vector<float> points = {0.0f, 0.0f, 0.0f, 1.0f, 0.5f, 0.0f, 2.0f, 0.0f, 0.3f};
        const std::vector<float> widths = {0.2f, 0.4f, 0.2f};
        desc.type = prism::CurvesDesc::Type::Linear;
        desc.curveVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
        desc.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
        desc.widths = prism::BufferView::Of(widths, 1, prism::DataType::Float32);
        TestScene s;
        auto curve = std::make_unique<CurveGeometry>(prism::curves::Convert(desc, 0.1));
        s.attach(curve.get());
        s.scene.bind(0, {&s.glass, {}});
        for (int i = 0; i < 3; ++i) s.expectSphere(Float3(points[3 * i], points[3 * i + 1], points[3 * i + 2]), 0.5f * widths[i]);
        s.geometry.push_back(std::move(curve));
        Covered("curves", s, 1);
    }
}

// A thousand balls: at most 32 targets that hold them all, the same ones
// whatever the balls' order; and no fewer than needed for a few apart.
void Many()
{
    std::vector<BatchedSpheres::Entry> balls;
    std::mt19937 generator(3);
    std::uniform_real_distribution<float> uniform(-1.0f, 1.0f);
    for (int i = 0; i < 1000; ++i) balls.push_back({Float3(5.0f * uniform(generator), 0.5f * uniform(generator), 5.0f * uniform(generator)), 0.05f, nullptr});
    std::vector<float4> first;
    for (int order = 0; order < 3; ++order) {
        if (order > 0) std::shuffle(balls.begin(), balls.end(), generator);
        TestScene s;
        // Two placements, so that their ids change what they hold.
        for (int part = 0; part < 2; ++part) {
            auto batch = std::make_unique<BatchedSpheres>();
            batch->entries.assign(balls.begin() + (part ? 100 * (order + 1) : 0), part ? balls.end() : balls.begin() + 100 * (order + 1));
            for (auto& entry : batch->entries) entry.material = &s.glass, s.expectSphere(entry.center, entry.radius);
            s.attach(batch.get());
            s.geometry.push_back(std::move(batch));
        }
        Covered("a thousand balls", s, prism::device::kCausticAimTargets, 16);
        const std::vector<float4> targets = s.build();
        if (order == 0) first = targets;
        bool same = first.size() == targets.size();
        for (size_t i = 0; same && i < first.size(); ++i)
            same = first[i].x == targets[i].x && first[i].y == targets[i].y && first[i].z == targets[i].z && first[i].w == targets[i].w;
        Check(same, "a thousand balls: the list depends on their order");
    }
    // Heaps apart: every target stays within one.
    TestScene s;
    auto batch = std::make_unique<BatchedSpheres>();
    for (int heap = 0; heap < 12; ++heap)
        for (int i = 0; i < 80; ++i)
            batch->entries.push_back({Float3(2.0f * float(heap % 4) - 3.0f + 0.3f * uniform(generator), 0.3f * uniform(generator),
                                             2.0f * float(heap / 4) - 2.0f + 0.3f * uniform(generator)), 0.05f, &s.glass});
    for (auto const& entry : batch->entries) s.expectSphere(entry.center, entry.radius);
    s.attach(batch.get());
    s.geometry.push_back(std::move(batch));
    const std::vector<float4> targets = s.build();
    Check(targets.size() >= 12 && std::all_of(targets.begin(), targets.end(), [](float4 t) { return t.w < 0.7f; }), "heaps: a target spans two of them");
    // Instances whose distances grow by a fixed factor: a split takes a few
    // off a large rest each time, and must not look at the rest again.
    double perInstance[2] = {0.0, 0.0};
    for (int size = 0; size < 2; ++size) {
        const int count = size ? 32000 : 4000;
        TestScene many;
        Mesh* glass = many.box(Float3(-0.01f), Float3(0.01f), &many.glass);
        const RTCScene of = many.prototype(glass);
        for (int i = 0; i < count; ++i)
            many.instance(glass, of, {1, 0, 0, std::pow(1.05f, float(i % 400)) + 1e-3f * uniform(generator), 0, 1, 0, uniform(generator), 0, 0, 1, uniform(generator)});
        const uint64_t before = prism::device::CausticGroupVisits();
        Check(!many.build().empty(), "uneven instances: no target");
        perInstance[size] = double(prism::device::CausticGroupVisits() - before) / count;
    }
    std::cout << "uneven instances: looked at " << perInstance[0] << " times each, and " << perInstance[1] << " times when there are eight times as many\n";
    Check(perInstance[1] < 16.0 && perInstance[1] < 1.5 * perInstance[0], "uneven instances: grouping them takes more than linear time");
    // Glass within glass is one target.
    TestScene nested;
    nested.attach(nested.box(Float3(-0.5f, 0.0f, -0.5f), Float3(0.5f, 1.0f, 0.5f), &nested.glass));
    nested.attach(nested.box(Float3(-0.4f, 0.1f, -0.4f), Float3(0.4f, 0.9f, 0.4f), &nested.glass));
    Check(nested.build().size() == 1, "nested glass: more than one target");
}

void Wide()
{
    {
        TestScene s;
        s.attach(s.box(Float3(-50.0f, -0.1f, -50.0f), Float3(50.0f, 0.0f, 50.0f), &s.glass));
        Check(s.build().empty(), "a mirror floor alone is aimed at");
        // What stands on it keeps its own target.
        Mesh* prism = s.box(Float3(-0.5f, 0.0f, -0.5f), Float3(0.5f, 1.0f, 0.5f), &s.glass);
        s.attach(prism);
        const std::vector<float4> targets = s.build();
        Check(targets.size() == 1 && targets.front().w < 1.0f && s.leftOut(), "glass on a mirror floor");
    }
    {
        TestScene s({TestScene::Lamp(Float3(0.0f), 0.1f)});
        auto bulb = std::make_unique<Sphere>(Float3(0.0f), 0.3f, &s.glass);
        s.attach(bulb.get());
        s.geometry.push_back(std::move(bulb));
        Check(s.build().empty(), "the glass around the light alone is aimed at");
        // From another light it is a target.
        s.lights.records.push_back(TestScene::Lamp(Float3(5.0f, 0.0f, 0.0f), 0.1f));
        Check(s.build().size() == 1 && !s.leftOut(), "a bulb seen from another light");
        // Only lights the pass traces from count.
        s.lights.records.back().info.w = 4u;
        Check(s.build().empty(), "a light the pass does not trace from");
    }
}

// A flat shelf as an instance of a cube with uneven scales has the sphere of
// the shelf as a mesh of its own: one front end places it so, the other bakes
// the transform. With very many instances the spheres are looser, and still
// hold them.
void Uneven()
{
    TestScene placed, baked;
    placed.instance(placed.box(Float3(-0.5f), Float3(0.5f), &placed.glass), {0.8f, 0, 0, -0.6f, 0, 0.03f, 0, 0.9f, 0, 0, 0.3f, -1.3f});
    baked.attach(baked.box(Float3(-1.0f, 0.885f, -1.45f), Float3(-0.2f, 0.915f, -1.15f), &baked.glass));
    const std::vector<float4> a = placed.build(), b = baked.build();
    Check(a.size() == 1 && b.size() == 1 && std::abs(a[0].w - b[0].w) < 1e-5f && std::abs(a[0].x - b[0].x) < 1e-5f &&
              std::abs(a[0].y - b[0].y) < 1e-5f && std::abs(a[0].z - b[0].z) < 1e-5f,
          "a cube placed as a shelf and the shelf have different targets");

    std::mt19937 generator(7);
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
    TestScene many;
    Mesh* cube = many.box(Float3(-0.5f), Float3(0.5f), &many.glass);
    const RTCScene of = many.prototype(cube);
    for (int i = 0; i < 120000; ++i) {
        const float angle = 6.0f * uniform(generator), c = std::cos(angle), s = std::sin(angle);
        const float x = 0.1f * uniform(generator), y = 0.01f, z = 0.05f * uniform(generator);
        const std::array<float, 12> rows{c * x, -s * y, 0, 8.0f * uniform(generator) - 4.0f, s * x, c * y, 0, uniform(generator), 0, 0, z, 8.0f * uniform(generator) - 4.0f};
        many.instance(cube, of, rows);
        for (Float3 const& p : cube->vertices)
            many.points.push_back(Float3(rows[0] * p.x() + rows[1] * p.y() + rows[2] * p.z() + rows[3], rows[4] * p.x() + rows[5] * p.y() + rows[6] * p.z() + rows[7],
                                         rows[8] * p.x() + rows[9] * p.y() + rows[10] * p.z() + rows[11]));
    }
    Covered("very many uneven instances", many, prism::device::kCausticAimTargets, 16);
}

// Placements whose transforms are not numbers: the others keep their targets.
void NotFinite()
{
    std::vector<float4> plain;
    for (const float bad : {0.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        TestScene s;
        Mesh* glass = s.box(Float3(-0.5f, 0.0f, -0.5f), Float3(0.5f, 1.0f, 0.5f), &s.glass);
        if (bad != 0.0f) {
            s.instance(glass, {1, 0, 0, bad, 0, 1, 0, 0, 0, 0, 1, 0});
            s.instance(glass, {bad, 0, 0, -3, 0, 1, 0, 0, 0, 0, 1, 0});
        }
        for (float x : {-2.0f, 0.0f, 2.0f}) s.instance(glass, {1, 0, 0, x, 0, 1, 0, 0, 0, 0, 1, 0});
        const std::vector<float4> targets = s.build();
        if (bad == 0.0f) plain = targets;
        bool same = plain.size() == 3 && targets.size() == plain.size();
        for (size_t i = 0; same && i < plain.size(); ++i)
            same = targets[i].x == plain[i].x && targets[i].y == plain[i].y && targets[i].z == plain[i].z && targets[i].w == plain[i].w;
        Check(same, "a transform of " + std::to_string(bad) + " changes the targets of the others");
    }
}

// The cells of the pairs of a light and a target: more directions where light
// reaches smooth surfaces, none ruled out, the same at every build.
struct Aimed {
    std::vector<float4> aim;
    uint causticAimTargets() const { return asuint(aim[0].x); }
    float4 causticAimEntry(uint i) const { return aim[i]; }
    uint causticSunList() const { return asuint(aim[0].w); }
};

void Cells()
{
    // A lamp, glass behind a screen with a slit (or closed, or a cutout).
    enum class Screen { Slit, Closed, Cutout };
    class Grid : public Smooth {
    public:
        Grid() : Smooth(false) {}
        bool noCutout() const override { return false; }
    } cutout;
    for (const Screen screen : {Screen::Slit, Screen::Closed, Screen::Cutout}) {
        const std::string name = screen == Screen::Slit ? "slit" : screen == Screen::Closed ? "closed screen" : "cutout screen";
        TestScene s({TestScene::Lamp(Float3(0.0f, 10.0f, 0.0f), 0.05f)});
        s.attach(s.box(Float3(-1.0f, 0.0f, -1.0f), Float3(1.0f, 1.0f, 1.0f), &s.glass));
        Material* material = screen == Screen::Cutout ? static_cast<Material*>(&cutout) : &s.wood;
        const float gap = screen == Screen::Slit ? 0.05f : 0.0f;
        s.attach(s.box(Float3(-9.0f, 2.0f, -9.0f), Float3(-gap, 2.1f, 9.0f), material));
        s.attach(s.box(Float3(gap, 2.0f, -9.0f), Float3(9.0f, 2.1f, 9.0f), material));
        Check(s.build().size() == 1, name + ": targets");
        const std::vector<float4> aim = s.aim;
        const uint pairs = asuint(aim[0].y);
        if (screen == Screen::Closed) {
            Check(pairs == 0 && aim.size() == 2, name + ": cells for a target no light reaches");
            continue;
        }
        Check(pairs == 1 && aim.size() == 4 + kCausticAimCells && asuint(aim[2].x) == 3u && asuint(aim[2].y) == 1u && asuint(aim[3].z) == 4u, name + ": the layout");
        double sum = 0.0, least = 1.0;
        for (uint c = 0; c < kCausticAimCells; ++c) {
            sum += aim[4 + c].z;
            least = std::min(least, double(aim[4 + c].z));
        }
        Check(std::abs(sum - 1.0) < 1e-5 && least > 0.0999 / kCausticAimCells, name + ": the cells' probabilities");
        (void)s.build();
        bool same = aim.size() == s.aim.size();
        for (size_t i = 0; same && i < aim.size(); ++i)
            same = asuint(aim[i].z) == asuint(s.aim[i].z) && asuint(aim[i].x) == asuint(s.aim[i].x);
        Check(same, name + ": another build gives other cells");
        // Of the light paths drawn towards the target, the share that meets the glass first.
        double met[2] = {0.0, 0.0};
        for (int cells = 0; cells < 2; ++cells) {
            const Aimed aimed{CausticTargets(s.scene, s.lights.records, cells != 0)};
            std::mt19937 generator(9);
            std::uniform_real_distribution<float> uniform(0.0f, 0.99999f);
            for (int i = 0; i < 40000; ++i) {
                const float2 up(uniform(generator), uniform(generator)), ud(uniform(generator), uniform(generator));
                const CausticEmission e = sampleCausticAimed(aimed, s.lights.records[0], 0u, up, ud, uniform(generator));
                if (!e.valid) continue;
                RTCRay ray{};
                ray.org_x = e.p.x, ray.org_y = e.p.y, ray.org_z = e.p.z;
                ray.dir_x = e.w.x, ray.dir_y = e.w.y, ray.dir_z = e.w.z;
                ray.tfar = 100.0f;
                ray.mask = unsigned(-1);
                const RayHit hit = s.scene.cast_ray(ray);
                met[cells] += hit.geomid != int(RTC_INVALID_GEOMETRY_ID) && s.scene.getMaterial(hit) == &s.glass;
            }
        }
        std::cout << name << ": " << met[0] / 40000 << " of the light paths meet the glass with cones, " << met[1] / 40000 << " with cells\n";
        if (screen == Screen::Slit) Check(met[1] > 4.0 * met[0] && met[0] > 0.0, name + ": the cells do not find the slit");
    }
    // The pairs with the most light, at most 8; not triangles and not targets
    // as small as rounding.
    TestScene s;
    for (int i = 0; i < 12; ++i) s.attach(s.box(Float3(2.0f * float(i) - 12.0f, 0.0f, 0.0f), Float3(2.0f * float(i) - 11.5f, 0.5f, 0.5f), &s.glass));
    s.attach(s.box(Float3(0.0f, 0.0f, 6.0f), Float3(0.02f, 0.02f, 6.02f), &s.glass));
    LightRecord triangle{};
    triangle.info = uint4(kLightTriangle, 0u, kLightTextureNone, 0u);
    triangle.p0 = float4(0.0f, 9.0f, 0.0f, 0.0f);
    triangle.u = float4(1.0f, 9.0f, 0.0f, 0.0f);
    triangle.v = float4(0.0f, 9.0f, 1.0f, 0.5f);
    triangle.n = float4(0.0f, -1.0f, 0.0f, 5.0f);
    s.lights.records.push_back(triangle);
    Check(s.build().size() == 13, "many pairs: targets");
    std::vector<float4> const& aim = s.aim;
    const uint pairs = asuint(aim[0].y);
    Check(pairs == 8, "many pairs: " + std::to_string(pairs));
    uint found = 0;
    for (uint target = 0; target < 13; ++target)
        for (uint k = 0; k < asuint(aim[14 + target].y); ++k, ++found) {
            const uint at = asuint(aim[14 + target].x) + k;
            const float4 pair = aim[at];
            Check(at == 27u + found && asuint(pair.x) == 0u && asuint(pair.y) == target &&
                      asuint(pair.z) == 27u + pairs + found * kCausticAimCells && aim[1 + target].w > 0.1f,
                  "many pairs: a pair's light, cells or target");
            Check(causticAimPair(Aimed{aim}, 0u, target).z == asuint(pair.z) && causticAimPair(Aimed{aim}, 1u, target).z == 0u,
                  "many pairs: a pair is not found, or one of another light is");
        }
    Check(found == pairs, "many pairs: the targets' ranges do not hold them all");
}

// The GPU devices' shared code (GpuRenderDevice) without a GPU: scene data
// that traces the pass, and the light tables it binds.
class FakeGpu : public gpu::GpuRenderDevice {
public:
    explicit FakeGpu(std::vector<LightRecord> lights) { prepare(std::move(lights)); }
    void prepare(std::vector<LightRecord> lights)
    {
        data = {};
        data.causticPass = data.causticAim = data.environmentMis = true;
        data.lights = std::move(lights);
        data.lightAlias.resize(3, float4(0.0f, 0.0f, 0.0f, 0.0f));
        data.causticAliasCount = 1;
    }
    prism::device::DeviceInfo Info() const override { return {prism::device::DeviceKind::Vulkan, "fake"}; }

    gpu::GpuSceneData data;
    bool refuses = false;
    // Of the light paths' dispatches: GpuFrame::mnee.w, 0 for the others.
    std::vector<uint32_t> aimed;
    // Every dispatch and chunk, in order: its kernel mode, threads, first
    // light path and the light paths its weights count.
    struct Work {
        uint32_t mode, threads, first, paths;
    };
    std::vector<Work> work;
    uint32_t noisy = 0; // image samples of the pixels below it differ

protected:
    bool PrepareScene(SceneManager&, std::string*) override { return true; }
    gpu::GpuSceneData const& Data() const override { return data; }
    bool SetCausticAim(std::vector<float4> const& targets, std::string* error) override
    {
        if (refuses) {
            *error = "fake refusal";
            return false;
        }
        gpu::SetCausticAim(data, targets);
        return true;
    }
    uint32_t MdlTextureCount() const override { return 0; }
    void* RenderBuffer(int slot, size_t bytes) override
    {
        auto& view = m_views[slot];
        if (view.size() < bytes) view.resize(bytes);
        return view.data();
    }
    bool PrepareLightAovs(std::string*) override { return true; }
    bool Dispatch(GpuFrame const& frame, uint32_t threads, double*, std::string*) override
    {
        if (frame.work.z == kModeCaustic) aimed.push_back(frame.mnee.w);
        work.push_back({frame.work.z, threads, frame.work.y, asuint(frame.clamps.w)});
        if (frame.work.z == kModeImage) {
            auto* sums = reinterpret_cast<float*>(m_views[kSlotAccumulation].data());
            auto const* list = reinterpret_cast<const uint32_t*>(m_views[kSlotPixels].data());
            for (uint32_t i = 0; i < threads; ++i)
                for (uint32_t c = 0; c < 3; ++c) {
                    const bool even = (frame.counts.z & 1u) == 0u;
                    const float value = list[i] < noisy ? (even ? 2.0f : 0.0f) : 1.0f;
                    sums[8 * list[i] + c] += value;
                    if (even) sums[8 * list[i] + 4 + c] += value;
                }
        }
        return true;
    }
    const char* LogPrefix() const override { return "fake: "; }

private:
    std::map<int, std::vector<uint8_t>> m_views;
};

void SetEnvironment(const char* name, const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    value[0] != 0 ? setenv(name, value, 1) : unsetenv(name);
#endif
}

// A round of the GPU devices traces the CPU device's number of light paths, in
// parts too, and the camera paths weigh with it. The resolve still runs over
// every listed pixel. Also where adaptive sampling leaves some of the pixels, and
// in passes over some tiles and active pixels.
void GpuPathCounts(SceneManager& scene, std::vector<LightRecord> const& lights)
{
    using namespace prism::device;
    const float perSample = CausticPathsPerSample(lights, CausticTargets(scene, lights));
    Check(perSample < 0.75f, "GPU path counts: the scene has no fewer light paths");
    FakeGpu fake(lights);
    // Of a round over `pixels` pixels: the light paths' parts, and what every dispatch weighs with.
    struct Round {
        uint32_t pixels = 0, traced = 0, parts = 0, resolved = 0;
        std::vector<uint32_t> weights;
    };
    auto check = [&](Round const& round, bool resolves, std::string const& what) {
        const uint32_t paths = uint32_t(CausticPathCount(round.pixels, perSample));
        Check(round.traced == paths, what + ": " + std::to_string(round.traced) + " light paths for " +
                                         std::to_string(round.pixels) + " pixels, not " + std::to_string(paths));
        Check(round.resolved == (resolves ? round.pixels : 0u),
              what + ": " + std::to_string(round.resolved) + " of " + std::to_string(round.pixels) + " pixels resolved");
        for (const uint32_t weight : round.weights)
            Check(weight == paths, what + ": weights for " + std::to_string(weight) + " light paths, not " + std::to_string(paths));
    };
    auto add = [&](Round& round, FakeGpu::Work const& work, std::string const& what) {
        if (work.mode != kModeCausticResolve) round.weights.push_back(work.paths);
        if (work.mode == kModeImage || work.mode == kModePass) round.pixels += work.threads;
        if (work.mode == kModeCausticResolve) round.resolved += work.threads;
        if (work.mode != kModeCaustic) return;
        Check(work.first == round.traced, what + ": a part that does not follow the last one");
        round.traced += work.threads;
        ++round.parts;
    };
    ImageRequest image;
    image.width = image.height = 64;
    image.samples = 12;
    uint64_t build = 0;
    for (const bool parts : {false, true}) {
        // A tiny target cuts the dispatches into the smallest parts.
        SetEnvironment("PRISM_GPU_BATCH_TARGET_MS", parts ? "0.001" : "10000");
        for (const uint32_t noisy : {0u, 1000u}) {
            const std::string what = std::string("GPU path counts, ") + (noisy ? "adaptive" : "fixed") + (parts ? ", in parts" : "");
            fake.prepare(lights);
            fake.data.build = ++build; // what the last view cost is not known
            fake.work.clear();
            fake.noisy = noisy;
            image.adaptive.threshold = noisy ? 0.01f : 0.0f;
            image.adaptive.minSamples = 4;
            fake.RenderImage(scene, image);
            std::vector<Round> rounds(1);
            for (FakeGpu::Work const& work : fake.work) {
                if (work.mode == kModeImage && rounds.back().resolved) rounds.emplace_back();
                add(rounds.back(), work, what);
            }
            Check(rounds.size() == 12u && rounds.front().pixels == 4096u, what + ": " + std::to_string(rounds.size()) + " rounds");
            const uint32_t last = rounds.back().pixels;
            Check(noisy ? last >= noisy && last < 2048u : last == 4096u, what + ": " + std::to_string(last) + " pixels at the end");
            Check(parts ? rounds.front().parts > 1u : rounds.front().parts == 1u, what + ": the light paths' parts");
            for (Round const& round : rounds) check(round, true, what);
        }
        // Passes bring the film back to the host.
        std::vector<Color3> colors(4096, Color3(0.0f));
        std::vector<float> coverage(4096, 0.0f);
        std::vector<unsigned> states(4096, 0u);
        std::vector<uint8_t> active(4096, 1);
        for (size_t p = 0; p < active.size(); p += 3) active[p] = 0;
        const std::vector<PixelTile> tiles{{0, 0, 64, 32}, {16, 40, 32, 16}};
        PassRequest pass;
        pass.width = pass.height = 64;
        pass.tiles = tiles;
        pass.traceColor = true;
        pass.colors = colors.data();
        pass.coverage = coverage.data();
        pass.rngStates = states.data();
        for (uint8_t const* mask : {static_cast<uint8_t const*>(nullptr), static_cast<uint8_t const*>(active.data())}) {
            const std::string what = std::string("GPU path counts, a pass") + (mask ? " of active pixels" : "") + (parts ? ", in parts" : "");
            pass.activePixels = mask;
            fake.work.clear();
            fake.RenderPass(scene, pass);
            Round round;
            for (FakeGpu::Work const& work : fake.work) add(round, work, what);
            Check(mask || round.parts == (parts ? 2u : 1u), what + ": the light paths' parts");
            Check(mask ? round.pixels > 1500u && round.pixels < 2560u : round.pixels == 2560u, what + ": its pixels");
            check(round, false, what);
        }
    }
    SetEnvironment("PRISM_GPU_BATCH_TARGET_MS", "");
    // Without targets there is a light path for every pixel.
    fake.prepare(lights);
    fake.data.causticAim = false;
    fake.work.clear();
    image.adaptive = {};
    image.samples = 1;
    fake.RenderImage(scene, image);
    uint32_t traced = 0;
    for (FakeGpu::Work const& work : fake.work) traced += work.mode == kModeCaustic ? work.threads : 0u;
    Check(traced == 4096u, "GPU path counts: " + std::to_string(traced) + " light paths that are not aimed for 4096 pixels");
}

void GpuFrames(SceneManager& scene, std::vector<LightRecord> const& lights)
{
    using namespace prism::device;
    FakeGpu fake(lights);
    uint64_t before = CausticTargetBuilds();
    auto built = [&] { return CausticTargetBuilds() - std::exchange(before, CausticTargetBuilds()); };
    PreviewRequest preview;
    preview.width = preview.height = 16;
    preview.previewWidth = preview.previewHeight = 8;
    preview.writePixel = [](unsigned, unsigned, Color3 const&, float, RayHit const*) {};
    fake.RenderPreview(scene, preview);
    Check(built() == 0 && fake.aimed.empty(), "GPU frames: a preview builds targets");
    ImageRequest image;
    image.width = image.height = 8;
    for (int blocked = 0; blocked < 4; ++blocked) {
        ImageRequest request = image;
        std::vector<LightAovPixel> aovs;
        if (blocked == 0) request.pixelCenters = true;
        if (blocked == 1) request.camera.orthographic = true;
        if (blocked == 2) request.lightAovs = &aovs;
        if (blocked == 3) fake.data.environmentMis = false;
        Check(!fake.RenderImage(scene, request).empty() && built() == 0 && fake.aimed.empty(),
              "GPU frames: blocked frame " + std::to_string(blocked) + " builds targets");
        fake.data.environmentMis = true;
    }
    const std::atomic<bool> stopped{true};
    ImageRequest cancelled = image;
    cancelled.cancel = &stopped;
    Check(fake.RenderImage(scene, cancelled).empty() && fake.aimed.empty() && !fake.data.causticAimKnown &&
              fake.data.lightAlias.size() == 3,
          "GPU frames: a cancelled frame leaves targets");
    (void)built();
    // The frames after it, in the same scene data: the pass's own list, once.
    Check(!fake.RenderImage(scene, image).empty() && built() == 1, "GPU frames: a frame with light paths builds no targets");
    const std::vector<float4> list = CausticTargets(scene, lights);
    (void)built();
    Check(!fake.aimed.empty() && fake.aimed.back() == 3u && fake.data.lightAlias.size() == 3 + list.size() &&
              std::memcmp(fake.data.lightAlias.data() + 3, list.data(), list.size() * sizeof(float4)) == 0,
          "GPU frames: the light paths get another list");
    fake.aimed.clear();
    Check(!fake.RenderImage(scene, image).empty() && built() == 0 && !fake.aimed.empty() && fake.aimed.back() == 3u,
          "GPU frames: another frame builds them again");
    // Progressive passes: the same rule and the same stop.
    std::vector<Color3> colors(64, Color3(0.0f));
    std::vector<float> coverage(64, 0.0f);
    std::vector<unsigned> states(64, 0u);
    const std::vector<PixelTile> tiles{{0, 0, 8, 8}};
    PassRequest pass;
    pass.width = pass.height = 8;
    pass.tiles = tiles;
    pass.traceColor = true;
    pass.colors = colors.data();
    pass.coverage = coverage.data();
    pass.rngStates = states.data();
    fake.prepare(lights);
    fake.aimed.clear();
    pass.abandoned = [] { return true; };
    fake.RenderPass(scene, pass);
    Check(!fake.data.causticAimKnown && fake.aimed.empty(), "GPU frames: an abandoned pass leaves targets");
    pass.abandoned = {};
    (void)built();
    fake.RenderPass(scene, pass);
    fake.RenderPass(scene, pass);
    Check(built() == 1 && !fake.aimed.empty() && fake.aimed.back() == 3u, "GPU frames: two passes do not build the targets once");
    // A device that cannot take the list fails the render; the next one tries again.
    fake.prepare(lights);
    fake.refuses = true;
    std::string error;
    try {
        fake.RenderImage(scene, image);
    } catch (std::exception const& failure) {
        error = failure.what();
    }
    Check(error.find("fake refusal") != std::string::npos && !fake.data.causticAimKnown, "GPU frames: a refused list is no error");
    fake.refuses = false;
    Check(!fake.RenderImage(scene, image).empty() && fake.data.causticAimOffset == 3u, "GPU frames: no list after a refused one");
}

// The CPU device builds the targets for frames that trace light paths alone,
// and once per state of the scene.
void Frames()
{
    using namespace prism::device;
    TestScene s;
    s.attach(s.box(Float3(-0.5f, 0.0f, -0.5f), Float3(0.5f, 1.0f, 0.5f), &s.glass));
    s.attach(s.box(Float3(-9.0f, -0.1f, -9.0f), Float3(9.0f, 0.0f, 9.0f), &s.wood));
    prism::SceneLight light;
    light.position = Float3(0.0f, 5.0f, 0.0f);
    light.radius = 0.1f;
    light.area = 4.0f * 3.1415927f * 0.01f;
    light.radiance = Color3(10.0f);
    s.scene.lights.push_back(light);
    ColorTexture colour(Color3(0.0f));
    ConstantColorBackground black(&colour);
    s.scene.environment = &black;
    s.scene.causticPassMode = prism::CausticPassMode::On;
    s.scene.bind(0, {&s.glass, {}});
    s.scene.bind(1, {&s.wood, {}});
    s.scene.commitScene();
    const auto cpu = std::make_unique<CpuDevice>();
    cpu->SceneChanged(s.scene);
    uint64_t before = CausticTargetBuilds();
    auto built = [&] { return CausticTargetBuilds() - std::exchange(before, CausticTargetBuilds()); };

    cpu->Prepare(s.scene);
    Check(built() == 0, "frames: preparing the scene builds targets");
    PreviewRequest preview;
    preview.width = preview.height = 16;
    preview.previewWidth = preview.previewHeight = 8;
    preview.writePixel = [](unsigned, unsigned, Color3 const&, float, RayHit const*) {};
    Check(cpu->RenderPreview(s.scene, preview) && built() == 0, "frames: a preview builds targets");

    ImageRequest image;
    image.width = image.height = 8;
    for (int blocked = 0; blocked < 4; ++blocked) {
        ImageRequest request = image;
        std::vector<LightAovPixel> aovs;
        if (blocked == 0) request.pixelCenters = true;
        if (blocked == 1) request.camera.orthographic = true;
        if (blocked == 2) request.lightAovs = &aovs;
        if (blocked == 3) s.scene.environmentSampling = false;
        Check(!cpu->RenderImage(s.scene, request).empty() && built() == 0,
              "frames: blocked frame " + std::to_string(blocked) + " builds targets");
        s.scene.environmentSampling = true;
    }

    const std::atomic<bool> stopped{true};
    ImageRequest cancelled = image;
    cancelled.cancel = &stopped;
    Check(cpu->RenderImage(s.scene, cancelled).empty(), "frames: a cancelled frame gives an image");
    (void)built();
    // Several at once, after the cancelled one: it has left nothing half done.
    std::vector<std::thread> threads;
    std::atomic<int> images{0};
    for (int i = 0; i < 4; ++i)
        threads.emplace_back([&] { images += !cpu->RenderImage(s.scene, image).empty(); });
    for (std::thread& thread : threads) thread.join();
    Check(images == 4 && built() == 1, "frames: four frames at once do not build the targets once");
    Check(!cpu->RenderImage(s.scene, image).empty() && built() == 0, "frames: another frame builds them again");
    cpu->SceneChanged(s.scene);
    Check(built() == 0 && !cpu->RenderImage(s.scene, image).empty() && built() == 1, "frames: a changed scene keeps its targets");

    // A stop amid the pilot rays.
    std::atomic<int> asked{0};
    LightTable const lights = [&] {
        LightTable table;
        table.records = {TestScene::Lamp(Float3(0.0f, 5.0f, 0.0f), 0.1f)};
        return table;
    }();
    const std::vector<float4> whole = CausticTargets(s.scene, lights.records);
    const std::vector<float4> part = CausticTargets(s.scene, lights.records, true, [&] { return ++asked > 8; });
    Check(whole.size() > kCausticAimCells && part.size() < kCausticAimCells && asked < 32, "frames: a stop does not end the pilot rays");
    // A stop that is true once: nothing, whatever it says later.
    std::atomic<bool> first{true};
    Check(!FrameCausticTargets(s.scene, lights.records, [&] { return first.exchange(false); }),
          "frames: a stop that ends keeps an incomplete list");
    GpuFrames(s.scene, lights.records);
    GpuPathCounts(s.scene, lights.records);
}

// The discs of distant lights in a list, and their shares.
struct SunDisc {
    float4 sphere;
    float share, density, sum;
};
std::vector<SunDisc> DiscsOf(std::vector<float4> const& aim)
{
    std::vector<SunDisc> discs;
    if (aim.empty() || asuint(aim[0].w) == 0u) return discs;
    const size_t first = asuint(aim[0].w);
    for (size_t k = 0; k < asuint(aim[first].x); ++k) {
        const float4 share = aim[first + 2 + 2 * k];
        discs.push_back({aim[first + 1 + 2 * k], share.x, share.y, share.z});
    }
    return discs;
}

// What stays the same for every list: the shares add up to all of the light
// paths with the scene's disc, each at least half even, and the smooth points
// lie in some disc.
std::vector<SunDisc> SunDiscs(std::string const& name, TestScene& s)
{
    s.scene.commitScene();
    LightRecord sun{};
    sun.info = uint4(kLightDistant, 0u, kLightTextureNone, 0u);
    sun.p0.w = 1.0f;
    sun.n = float4(0.0f, -1.0f, 0.0f, 1.0f);
    const std::vector<float4> aim = CausticTargets(s.scene, {sun});
    const std::vector<SunDisc> discs = DiscsOf(aim);
    Check(!discs.empty() && discs.size() <= prism::device::kCausticAimTargets && asuint(aim[0].x) == 0u &&
              aim.size() == 2 + 2 * discs.size(),
          name + ": " + std::to_string(discs.size()) + " discs");
    double sum = kCausticAimBase, area = 0.0;
    for (SunDisc const& d : discs) area += double(d.sphere.w) * d.sphere.w;
    for (SunDisc const& d : discs) {
        const double r2 = double(d.sphere.w) * d.sphere.w, share = (1.0 - kCausticAimBase) * 0.5 * (r2 / area + 1.0 / double(discs.size()));
        sum += d.share;
        Check(std::fabs(d.share - share) < 1e-5 * share && std::fabs(d.density * 3.14159265358979 * r2 / share - 1.0) < 1e-5 &&
                  std::fabs(d.sum - sum) < 1e-5,
              name + ": a disc has another share");
    }
    Check(std::fabs(sum - 1.0) < 1e-5, name + ": the shares do not add up to 1");
    size_t outside = 0;
    for (Float3 const& p : s.points)
        outside += std::none_of(discs.begin(), discs.end(), [&](SunDisc const& d) { return Holds(d.sphere, p); });
    Check(outside == 0, name + ": " + std::to_string(outside) + " smooth points outside every disc");
    return discs;
}

// The discs for a ball's own surface: as wide as the ball, and a share of at
// least its even part.
void OwnDisc(std::string const& name, std::vector<SunDisc> const& discs, Float3 centre, float radius, float loose = 1.01f)
{
    const auto own = std::find_if(discs.begin(), discs.end(), [&](SunDisc const& d) {
        return d.sphere.w < loose * radius && Holds(d.sphere, centre);
    });
    Check(own != discs.end() && own->share > 0.43f / float(discs.size()), name + ": the ball has no disc of its own");
}

void Discs()
{
    auto ball = [](TestScene& s, Float3 centre, float radius) {
        auto sphere = std::make_unique<Sphere>(centre, radius, &s.glass);
        s.attach(sphere.get());
        s.expectSphere(centre, radius);
        s.geometry.push_back(std::move(sphere));
    };
    {
        TestScene s;
        ball(s, Float3(0.0f, 4.0f, 0.0f), 4.0f);
        Mesh* floor = s.box(Float3(-60.0f, -2.0f, -60.0f), Float3(60.0f, 0.0f, 60.0f), &s.glass);
        s.attach(floor);
        s.expect(floor->vertices);
        const std::vector<SunDisc> discs = SunDiscs("a ball on a mirror floor", s);
        Check(discs.size() == 2, "a ball on a mirror floor: not two discs");
        OwnDisc("a ball on a mirror floor", discs, Float3(0.0f, 4.0f, 0.0f), 4.0f);
    }
    {
        TestScene s;
        ball(s, Float3(30.0f, 90.0f, 25.0f), 4.0f);
        Mesh* pane = s.box(Float3(-140.0f, 0.0f, 0.0f), Float3(140.0f, 280.0f, 1.0f), &s.glass);
        s.attach(pane);
        s.expect(pane->vertices);
        const std::vector<SunDisc> discs = SunDiscs("a ball beside a window", s);
        Check(discs.size() == 2, "a ball beside a window: not two discs");
        OwnDisc("a ball beside a window", discs, Float3(30.0f, 90.0f, 25.0f), 4.0f);
    }
    {
        // Far from the origin and in small units a disc is hardly wider than its ball.
        TestScene s;
        ball(s, Float3(1000.0f, 0.0f, 1000.0f), 0.04f);
        OwnDisc("a ball at 1000", SunDiscs("a ball at 1000", s), Float3(1000.0f, 0.0f, 1000.0f), 0.04f, 1.07f);
        TestScene small;
        ball(small, Float3(0.003f, 0.0f, 0.0f), 0.0005f);
        OwnDisc("a ball of 0.0005", SunDiscs("a ball of 0.0005", small), Float3(0.003f, 0.0f, 0.0f), 0.0005f);
        // Nothing that a float can weigh: the scene's disc alone.
        TestScene none;
        ball(none, Float3(0.0f), 1e-20f);
        ball(none, Float3(0.0f, 1.0f, 0.0f), 0.1f);
        none.points.clear();
        Check(SunDiscs("a ball of nothing", none).size() == 1, "a ball of nothing has a disc");
    }
    // A thousand balls on a mirror floor beside a large one: few discs, the
    // same whatever the order, and none of the small ones is left to the
    // floor's.
    std::vector<BatchedSpheres::Entry> balls;
    std::mt19937 generator(5);
    std::uniform_real_distribution<float> uniform(-1.0f, 1.0f);
    while (balls.size() < 990) {
        const Float3 at(5.0f * uniform(generator), 0.05f, 5.0f * uniform(generator));
        if (std::max(std::fabs(at.x()), std::fabs(at.z())) > 2.0f) balls.push_back({at, 0.05f, nullptr});
    }
    for (int i = 0; i < 10; ++i) // by themselves, at the floor's centre
        balls.push_back({Float3(0.2f * uniform(generator), 0.05f, 0.2f * uniform(generator)), 0.05f, nullptr});
    balls.push_back({Float3(4.0f, 1.0f, 0.0f), 1.0f, nullptr});
    std::vector<SunDisc> first;
    for (int order = 0; order < 3; ++order) {
        if (order > 0) std::shuffle(balls.begin(), balls.end(), generator);
        TestScene s;
        Mesh* floor = s.box(Float3(-20.0f, -0.1f, -20.0f), Float3(20.0f, 0.0f, 20.0f), &s.glass);
        if (order == 0) s.attach(floor);
        auto batch = std::make_unique<BatchedSpheres>();
        batch->entries = balls;
        for (auto& entry : batch->entries) entry.material = &s.glass, s.expectSphere(entry.center, entry.radius);
        s.attach(batch.get());
        s.geometry.push_back(std::move(batch));
        if (order > 0) s.attach(floor);
        const std::vector<SunDisc> discs = SunDiscs("a thousand balls on a floor", s);
        size_t floors = 0;
        for (Float3 const& p : s.points)
            floors += std::none_of(discs.begin(), discs.end(), [&](SunDisc const& d) { return d.sphere.w < 5.0f && Holds(d.sphere, p); });
        Check(discs.size() >= 16 && floors == 0, "a thousand balls on a floor: " + std::to_string(floors) + " points in wide discs alone");
        if (order == 0) first = discs;
        Check(first.size() == discs.size() && std::memcmp(first.data(), discs.data(), first.size() * sizeof(SunDisc)) == 0,
              "a thousand balls on a floor: the discs depend on their order");
    }
    // The same objects as placements of their own, in two orders.
    std::vector<SunDisc> placed[2];
    for (int order = 0; order < 2; ++order) {
        TestScene s;
        for (int i = 0; i < 5; ++i) {
            const int k = order ? 4 - i : i;
            ball(s, Float3(3.0f * float(k), 0.5f, 0.2f * float(k)), 0.1f + 0.1f * float(k));
        }
        placed[order] = SunDiscs("five balls", s);
    }
    Check(placed[0].size() == 5 && placed[1].size() == 5 && std::memcmp(placed[0].data(), placed[1].data(), 5 * sizeof(SunDisc)) == 0,
          "five balls: the discs depend on the placements' order");
}

// The choice between distant lights and lamps with their list: probabilities
// that add up to 1, the lamps' in the proportions they have without it, and a
// lamp's part that does not depend on the ground's size.
void Shares()
{
    using namespace prism::device;
    prism::SceneLight sun;
    sun.shape = prism::LightShape::Distant;
    sun.normal = Float3(0.6f, -0.8f, 0.0f);
    sun.oneMinusCosHalfAngle = 0.01f;
    sun.cosHalfAngle = 0.99f;
    sun.radiance = Color3(3.0f / (2.0f * 3.1415927f * 0.01f)); // irradiance 3
    prism::SceneLight other = sun;
    other.normal = Float3(-0.6f, -0.8f, 0.0f);
    other.radiance = Color3(1.0f / (2.0f * 3.1415927f * 0.01f));
    auto lamp = [](float x, float radiance) {
        prism::SceneLight light;
        light.position = Float3(x, 5.0f, 0.0f);
        light.radius = 0.1f;
        light.area = 4.0f * 3.1415927f * 0.01f;
        light.radiance = Color3(radiance);
        return light;
    };
    ColorTexture colour(Color3(0.0f));
    ConstantColorBackground black(&colour);
    // The probabilities of the records: the table keeps this order, lamps first.
    auto choice = [&](float ground, std::vector<prism::SceneLight> const& lights, bool listed, std::string const& name) {
        TestScene s;
        s.attach(s.box(Float3(-0.5f, 0.0f, -0.5f), Float3(0.5f, 1.0f, 0.5f), &s.glass));
        s.attach(s.box(Float3(-ground, -0.1f, -ground), Float3(ground, 0.0f, ground), &s.wood));
        s.scene.bind(0, {&s.glass, {}});
        s.scene.bind(1, {&s.wood, {}});
        s.scene.environment = &black;
        s.scene.lights = lights;
        s.scene.commitScene();
        const LightTable table = BuildLightTable(s.scene);
        const CausticChoice made =
            ChooseCausticLights(table.records, listed ? CausticTargets(s.scene, table.records, false) : std::vector<float4>());
        std::vector<double> pmf(lights.size(), 0.0);
        double sum = 0.0, mass = 0.0;
        std::vector<double> drawn(lights.size(), 0.0);
        for (float4 const& entry : made.alias) {
            pmf.at(asuint(entry.w)) = entry.z;
            sum += entry.z;
            // What the alias table draws.
            drawn.at(asuint(entry.w)) += double(entry.x) / double(made.alias.size());
            drawn.at(asuint(made.alias.at(asuint(entry.y)).w)) += (1.0 - double(entry.x)) / double(made.alias.size());
        }
        // Both ends' number for a lamp: n.w over the mass is its probability.
        const auto aim = listed ? CausticTargets(s.scene, table.records, false) : std::vector<float4>();
        const double share = DiscsOf(aim).empty() ? 1.0 : double(aim[asuint(aim[0].w)].y);
        for (size_t i = 0; i < lights.size(); ++i) {
            const double own = table.records[i].n.w * (table.records[i].info.x == kLightDistant ? share : 1.0);
            mass += own;
            Check(std::fabs(own / made.mass / pmf[i] - 1.0) < 1e-5 && std::fabs(drawn[i] - pmf[i]) < 1e-5,
                  name + ": a light is drawn with another probability than the density says");
        }
        Check(made.alias.size() == lights.size() && std::fabs(sum - 1.0) < 1e-5 && std::fabs(mass / made.mass - 1.0) < 1e-5,
              name + ": the probabilities do not add up to 1");
        return pmf;
    };
    std::vector<double> first;
    for (const float ground : {10.0f, 100.0f, 1e4f}) {
        const std::string name = "a ground of " + std::to_string(int(ground));
        const std::vector<double> plain = choice(ground, {lamp(0.0f, 10.0f), lamp(1.0f, 30.0f), other, sun}, false, name + ", no discs");
        const std::vector<double> pmf = choice(ground, {lamp(0.0f, 10.0f), lamp(1.0f, 30.0f), other, sun}, true, name);
        std::cout << name << ": lamps " << pmf[0] << " and " << pmf[1] << ", suns " << pmf[2] << " and " << pmf[3] << " (by n.w: "
                  << plain[0] << ", " << plain[1] << ", " << plain[2] << ", " << plain[3] << ")\n";
        if (first.empty()) first = pmf;
        for (size_t i = 0; i < pmf.size(); ++i)
            Check(std::fabs(pmf[i] / first[i] - 1.0) < 1e-3, name + ": the lights' parts depend on its size");
        Check(std::fabs(pmf[1] / pmf[0] - plain[1] / plain[0]) < 1e-4 && std::fabs(pmf[3] / pmf[2] - 3.0) < 1e-4,
              name + ": the lamps' or the suns' own proportions change");
        // The power of the suns through the sphere of the unit cube, and that of the lamps.
        const double suns = (3.0 + 1.0) * 3.14159265 * 0.75, lamps = (10.0 + 30.0) * 3.14159265 * 4.0 * 3.14159265 * 0.01;
        Check(std::fabs((pmf[2] + pmf[3]) / (suns / (suns + lamps)) - 1.0) < 0.005, name + ": the suns' part is not that of their power");
    }
    // A lamp far brighter leaves the suns their least part.
    for (const float ground : {10.0f, 1e4f}) {
        const std::vector<double> pmf = choice(ground, {lamp(0.0f, 1e6f), sun}, true, "a bright lamp");
        Check(std::fabs(pmf[1] - 0.1) < 1e-4, "a bright lamp: the sun's part is not the least");
    }
    // Alone, whatever the ground.
    Check(std::fabs(choice(1e4f, {sun}, true, "a sun alone")[0] - 1.0) < 1e-6, "a sun alone does not have all light paths");
}

// The light paths per camera sample: fewer where they are aimed, by the lights'
// parts of them; a distant light's count as unaimed.
void PathCounts()
{
    using namespace prism::device;
    // The aimed part that a number of paths stands for.
    auto aimed = [](float paths) { return (1.0 / double(paths) - 1.0) / (double(kCausticAimCost) - 1.0); };
    auto per = [](std::vector<LightRecord> const& lights, float height, bool floor = false) {
        TestScene s(lights);
        s.attach(s.box(Float3(-0.5f, height, -0.5f), Float3(0.5f, height + 1.0f, 0.5f), &s.glass));
        if (floor) s.attach(s.box(Float3(-90.0f, -0.1f, -90.0f), Float3(90.0f, 0.0f, 90.0f), &s.glass));
        s.build();
        const float plain = CausticPathsPerSample(s.lights.records, s.aim);
        Check(plain > 0.0f && plain <= 1.0f, "path counts: out of range");
        Check(plain == CausticPathsPerSample(s.lights.records, s.aim), "path counts: not repeatable");
        return plain;
    };
    // Point lamps: the same from every fixed point on them.
    auto point = [](float height, float weight) {
        LightRecord light = TestScene::Lamp(Float3(0.0f, height, 0.0f), 0.0f);
        light.info.x = kLightPoint;
        light.n.w = weight;
        return light;
    };
    const LightRecord lamp = point(10.0f, 1.0f);
    const double far = aimed(per({lamp}, 0.0f)), near = aimed(per({lamp}, 8.0f)), wide = aimed(per({lamp}, 0.0f, true));
    std::cout << "path counts: aimed far " << far << ", near " << near << ", beside a wide floor " << wide << "\n";
    Check(std::fabs(far - 0.875) < 1e-4, "path counts: a small target far away does not get all but the least unaimed share");
    Check(near < far - 0.02, "path counts: a target moved to the lamp keeps the number of paths");
    Check(std::fabs(wide - 1.0 / 32.0) < 0.01, "path counts: beside a wide surface more than the least share is aimed");
    // Two lamps: by the parts of the light paths they get.
    const LightRecord second = point(2.0f, 3.0f);
    const double alone = aimed(per({second}, 0.0f)), both = aimed(per({lamp, second}, 0.0f));
    Check(alone < far - 0.02 && alone > 0.02, "path counts: two lamps too alike to tell by");
    Check(std::fabs(both - (0.25 * far + 0.75 * alone)) < 1e-4, "path counts: two lamps do not count by their parts");
    // A lamp in many pieces is the lamp, at the cost of one.
    LightRecord piece = lamp;
    piece.n.w = 1e-5f;
    const double pieces = aimed(per(std::vector<LightRecord>(100000, piece), 0.0f));
    Check(std::fabs(pieces - far) < 1e-4, "path counts: a lamp in pieces");
    // Without a list every path is unaimed.
    Check(CausticPathsPerSample({lamp}, {}) == 1.0f, "path counts: without targets");

    // Lamps and a sun: the lamps' aimed part times their part of the choice.
    prism::SceneLight sun;
    sun.shape = prism::LightShape::Distant;
    sun.normal = Float3(0.6f, -0.8f, 0.0f);
    sun.oneMinusCosHalfAngle = 0.01f;
    sun.cosHalfAngle = 0.99f;
    sun.radiance = Color3(30.0f);
    prism::SceneLight ball;
    ball.position = Float3(0.0f, 5.0f, 0.0f);
    ball.radius = 0.1f;
    ball.area = 4.0f * 3.1415927f * 0.01f;
    ball.radiance = Color3(10.0f);
    ColorTexture colour(Color3(0.0f));
    ConstantColorBackground black(&colour);
    TestScene s;
    s.attach(s.box(Float3(-0.5f, 0.0f, -0.5f), Float3(0.5f, 1.0f, 0.5f), &s.glass));
    s.scene.bind(0, {&s.glass, {}});
    s.scene.environment = &black;
    s.scene.commitScene();
    auto of = [&](std::vector<prism::SceneLight> const& lights, double* lampsPart) {
        s.scene.lights = lights;
        const LightTable table = BuildLightTable(s.scene);
        const std::vector<float4> aim = CausticTargets(s.scene, table.records);
        *lampsPart = 0.0;
        for (float4 const& entry : ChooseCausticLights(table.records, aim).alias)
            if (table.records[asuint(entry.w)].info.x != kLightDistant) *lampsPart += entry.z;
        return aimed(CausticPathsPerSample(table.records, aim));
    };
    double part = 0.0;
    const double lampAlone = of({ball}, &part);
    Check(std::fabs(part - 1.0) < 1e-6 && lampAlone > 0.1, "path counts: a lamp alone");
    const double mixed = of({ball, sun}, &part);
    std::cout << "path counts: a lamp " << lampAlone << ", with a sun " << mixed << ", the lamp's part " << part << "\n";
    Check(part > 0.02 && part < 0.98, "path counts: the lamp or the sun has no part to tell by");
    Check(std::fabs(mixed - lampAlone * part) < 0.01 * lampAlone, "path counts: a sun's paths do not count as unaimed");
    Check(std::fabs(of({sun}, &part)) < 1e-6, "path counts: a sun alone");

    Check(CausticPathCount(0, 0.5f) == 0u && CausticPathCount(1, 0.3f) == 1u && CausticPathCount(100, 0.25f) == 25u &&
              CausticPathCount(101, 0.25f) == 26u && CausticPathCount(100, 1.0f) == 100u && CausticPathCount(100, 1e-9f) == 1u,
          "path counts: of a round");
}

// The box in a distant light's record holds the scene, wherever and however
// large it is, and little more; the lamps' list is the same with and without
// such a light.
void Suns()
{
    using namespace prism::device;
    prism::SceneLight sun;
    sun.shape = prism::LightShape::Distant;
    sun.normal = Float3(0.6f, -0.8f, 0.0f);
    sun.oneMinusCosHalfAngle = 0.01f;
    sun.cosHalfAngle = 0.99f;
    sun.radiance = Color3(3.0f);
    prism::SceneLight lamp;
    lamp.position = Float3(0.0f, 5.0f, 0.0f);
    lamp.radius = 0.1f;
    lamp.area = 4.0f * 3.1415927f * 0.01f;
    lamp.radiance = Color3(10.0f);
    ColorTexture colour(Color3(0.0f));
    ConstantColorBackground black(&colour);
    struct Place {
        Float3 at;
        float size;
    };
    for (Place const& place : {Place{Float3(0.0f), 1.0f}, Place{Float3(1000.0f, 0.0f, -1000.0f), 1.0f},
                               Place{Float3(10000.0f, -10000.0f, 0.0f), 1.0f}, Place{Float3(0.0f), 0.01f},
                               Place{Float3(3.0f, 2.0f, 1.0f), 1e5f}}) {
        const std::string name = "suns, size " + std::to_string(place.size) + " at " + std::to_string(place.at.x()) + ": ";
        TestScene s;
        const Float3 low = place.at - Float3(0.5f, 0.0f, 1.0f) * place.size, high = place.at + Float3(0.5f, 1.5f, 2.0f) * place.size;
        s.attach(s.box(low, high, &s.glass));
        s.scene.bind(0, {&s.glass, {}});
        s.scene.environment = &black;
        s.scene.lights = {sun};
        s.scene.commitScene();
        LightTable table = BuildLightTable(s.scene);
        Check(table.records.size() == 1u && table.records[0].info.x == kLightDistant, name + "one record");
        if (table.records.empty()) return;
        const LightRecord record = table.records[0];
        const float reach = std::max({std::fabs(place.at.x()), std::fabs(place.at.y()), std::fabs(place.at.z())});
        // The faces keep a distance of some rounding steps of their place, and at most 1% of the size.
        const double least = 4.0 * 6e-8 * (reach + place.size), most = 0.01 * place.size + 1e-5 * reach;
        for (int i = 0; i < 3; ++i) {
            const double centre = i == 0 ? record.p0.x : i == 1 ? record.p0.y : record.p0.z;
            const double half = i == 0 ? record.v.x : i == 1 ? record.v.y : record.v.z;
            const double under = double(low[i]) - (centre - half), over = centre + half - double(high[i]);
            Check(under >= least && over >= least && under <= most && over <= most,
                  name + "margins " + std::to_string(under) + " and " + std::to_string(over));
        }
        const double diagonal = std::hypot(double(record.v.x), double(record.v.y), double(record.v.z));
        Check(std::fabs(record.p0.w - diagonal) < 1e-5 * diagonal && record.v.w == 0.0f, name + "the half diagonal");
        const std::vector<float4> aim = CausticTargets(s.scene, table.records);
        const std::vector<SunDisc> discs = DiscsOf(aim);
        Check(causticLightEligible(record) && discs.size() == 1u && asuint(aim[0].x) == 0u && Holds(discs[0].sphere, low) &&
                  Holds(discs[0].sphere, high) &&
                  discs[0].sphere.w < 1.003 * 0.5 * (high - low).length() + 2e-6 * (reach + place.size),
              name + "traced, from the glass's own disc");
        Check(!CausticPassSceneBlocker(s.scene, &table), name + "the pass runs with a distant light alone");

        // As the GPU devices get it.
        RefuseCausticSuns(table);
        const LightRecord bare = [&] {
            LightRecord fields = record;
            light_table_detail::SetDistantLightFields(fields, sun);
            fields.n.w = record.n.w;
            return fields;
        }();
        Check(table.causticSunsRefused && !causticLightEligible(table.records[0]) &&
                  std::memcmp(&table.records[0], &bare, sizeof(LightRecord)) == 0,
              name + "refused, the record of a scene without a box");
        const char* blocker = CausticPassSceneBlocker(s.scene, &table);
        Check(blocker && std::string(blocker).find("CPU") != std::string::npos, name + "the reason names the CPU");
        Check(!BuildCausticAlias(table), name + "refused, no light to start from");
    }

    // Nothing in the scene: no box.
    TestScene empty;
    empty.scene.environment = &black;
    empty.scene.lights = {sun};
    empty.scene.commitScene();
    const LightTable none = BuildLightTable(empty.scene);
    Check(LightSceneBounds(empty.scene) == LightSceneBox{} && none.records.size() == 1u && !causticLightEligible(none.records[0]),
          "suns: an empty scene has a box");
    const char* unbound = CausticPassSceneBlocker(empty.scene, &none);
    Check(unbound && std::string(unbound).find("no finite bounds") != std::string::npos,
          "suns: without a box the reason is not the scene's bounds");

    // The lamps' list. The lamp's record itself differs: its selection probability does.
    TestScene s;
    s.attach(s.box(Float3(-0.5f, 0.0f, -0.5f), Float3(0.5f, 1.0f, 0.5f), &s.glass));
    s.attach(s.box(Float3(-9.0f, -0.1f, -9.0f), Float3(9.0f, 0.0f, 9.0f), &s.wood));
    s.scene.bind(0, {&s.glass, {}});
    s.scene.bind(1, {&s.wood, {}});
    s.scene.environment = &black;
    s.scene.commitScene();
    s.scene.lights = {lamp};
    LightTable alone = BuildLightTable(s.scene);
    s.scene.lights = {lamp, sun};
    LightTable both = BuildLightTable(s.scene);
    const std::vector<float4> a = CausticTargets(s.scene, alone.records), b = CausticTargets(s.scene, both.records);
    std::vector<float4> lamps(b.begin(), b.begin() + std::ptrdiff_t(std::min(a.size(), b.size())));
    Check(DiscsOf(a).empty() && DiscsOf(b).size() == 1u && asuint(b[0].w) == a.size() && a[0].w == 0.0f, "suns: the discs end the list");
    lamps[0].w = 0.0f;
    Check(a.size() > kCausticAimCells && std::memcmp(a.data(), lamps.data(), a.size() * sizeof(float4)) == 0,
          "suns: a distant light changes the lamps' list");
    std::atomic<int> polled{0};
    Check(CausticTargets(s.scene, both.records, true, [&] { return ++polled > 1; }).size() < a.size(),
          "suns: a stopped list is whole");
    // Left out, the lamp takes all light paths, as without the distant light.
    RefuseCausticSuns(both);
    Check(both.causticSunsRefused && !alone.causticSunsRefused && BuildCausticAlias(both) && BuildCausticAlias(alone) &&
              both.records.size() == 2u && std::fabs(both.records[0].n.w / both.causticMass - 1.0f) < 1e-6f,
          "suns: a refused distant light keeps light paths");
    s.scene.causticPassMode = prism::CausticPassMode::On;
    Check(CausticPassSceneEnabled(s.scene, &both), "suns: a refused distant light stops the lamps' pass");
}

} // namespace

int main()
{
    device = rtcNewDevice(nullptr);
    if (!device) return 1;
    Kinds();
    Many();
    Wide();
    Uneven();
    NotFinite();
    Cells();
    Frames();
    Suns();
    Discs();
    Shares();
    PathCounts();
    rtcReleaseDevice(device);
    if (failures) return 1;
    std::cout << "caustic targets ok\n";
    return 0;
}
