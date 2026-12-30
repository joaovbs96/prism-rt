// Where the caustic pass aims its light paths (BuildCausticTargets,
// src/device/caustic_scene.h): spheres that hold every vertex of the scene's
// smooth surfaces and nothing for the others, for meshes with one material or
// some smooth triangles, instances moved and scaled unevenly, single and
// batched analytic spheres and curves; at most 32 of them, the same list
// whatever the order of the placements; and nothing for surfaces too wide to
// aim at, alone or beside one that is not.
#include "device/caustic_scene.h"
#include "device/light_table.h"
#include "integrator/caustic.h"
#include "scene/batched_spheres.h"
#include "scene/curve_geometry.h"
#include "scene/scene_manager.h"

#include <embree4/rtcore.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

using prism::device::BuildCausticTargets;
using prism::device::LightTable;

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
    // rows: 3 x 4, row-major.
    int instance(Geometry* prototype, std::array<float, 12> const& rows)
    {
        RTCScene of = rtcNewScene(device);
        prototype->setupEmbree(device, of);
        rtcCommitScene(of);
        prototypes.push_back(of);
        RTCGeometry geom = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_INSTANCE);
        rtcSetGeometryInstancedScene(geom, of);
        rtcSetGeometryTransform(geom, 0, RTC_FORMAT_FLOAT3X4_ROW_MAJOR, rows.data());
        rtcCommitGeometry(geom);
        const int id = int(rtcAttachGeometry(scene.scene, geom));
        rtcReleaseGeometry(geom);
        scene.place(id, prototype, true);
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
        const bool any = BuildCausticTargets(scene, lights);
        Check(any == !lights.causticAim.empty(), "the result and the list disagree");
        if (!any) return {};
        const uint targets = asuint(lights.causticAim[0].x);
        return {lights.causticAim.begin() + 1, lights.causticAim.begin() + 1 + targets};
    }
    bool leftOut() const { return !lights.causticAim.empty() && asuint(lights.causticAim[0].z) != 0u; }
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

} // namespace

int main()
{
    device = rtcNewDevice(nullptr);
    if (!device) return 1;
    Kinds();
    Many();
    Wide();
    rtcReleaseDevice(device);
    if (failures) return 1;
    std::cout << "caustic targets ok\n";
    return 0;
}
