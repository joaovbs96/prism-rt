// BuildGpuScene's use of a device's previous build:
// - an edit of placements alone (an instance's transform) keeps every
//   prototype key, takes the geometry arrays from the previous build, and gives
//   the scene data a build from nothing gives;
// - an edit of one mesh's points changes that prototype's key alone (a device
//   keeps the other prototypes' acceleration structures), and the scene data
//   again equals a build from nothing;
// - SameGeometry decides by the keys, also against a build whose arrays moved
//   on, and by the arrays for builds without the same keys;
// - instance moves alone: MoveGpuInstances gives what a build from nothing
//   does, also when a move changes the scene's bounds; one that shifts them and
//   keeps their size makes no light table.
// CPU only, no device.
#include "device/gpu/gpu_scene.h"
#include "device/light_table.h"
#include "scene/scene_manager.h"
#include "scene/scene_internal.h"
#include "../scene_api_test_util.h"

#include <prism/renderer.h>
#include <prism/scene.h>

#include <cstring>
#include <iostream>
#include <optional>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace prism::device::gpu;

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

template <class T> bool Same(std::vector<T> const& a, std::vector<T> const& b)
{
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0);
}

// Every array a device uploads, and the prototype keys.
void CheckEqual(GpuSceneData const& a, GpuSceneData const& b, std::string const& what)
{
    check(Same(a.positions, b.positions) && Same(a.normals, b.normals) && Same(a.texcoords, b.texcoords) &&
              Same(a.tangents, b.tangents) && Same(a.indices, b.indices) && Same(a.prototypes, b.prototypes) &&
              Same(a.spheres, b.spheres),
          what + ": the geometry equals a build from nothing");
    check(Same(a.instances, b.instances) && Same(a.instanceTransforms, b.instanceTransforms) &&
              Same(a.primitiveMaterials, b.primitiveMaterials) && Same(a.materials, b.materials),
          what + ": the instances and materials equal a build from nothing");
    check(Same(a.primvarValues, b.primvarValues) && Same(a.primvars, b.primvars) && a.primvarNames == b.primvarNames,
          what + ": the primvars equal a build from nothing");
    check(Same(a.lights, b.lights) && Same(a.lightAlias, b.lightAlias), what + ": the lights equal a build from nothing");
    check(a.lightSceneRadius == b.lightSceneRadius, what + ": the radius the lights use equals a build from nothing's");
    check(a.prototypeKeys == b.prototypeKeys, what + ": the prototype keys equal a build from nothing's");
}

std::shared_ptr<const std::vector<float>> Floats(std::vector<float> values)
{
    return std::make_shared<const std::vector<float>>(std::move(values));
}

prism::MeshDesc Box(float size)
{
    std::vector<float> points;
    for (int i = 0; i < 8; ++i)
        points.insert(points.end(), {(i & 1 ? 0.5f : -0.5f) * size, (i & 2 ? 1.0f : 0.0f) * size,
                                     (i & 4 ? 0.5f : -0.5f) * size});
    auto counts = std::make_shared<const std::vector<int32_t>>(6, 4);
    auto indices = std::make_shared<const std::vector<int32_t>>(std::vector<int32_t>{
        0, 1, 3, 2, 4, 6, 7, 5, 0, 4, 5, 1, 2, 3, 7, 6, 0, 2, 6, 4, 1, 5, 7, 3});
    prism::MeshDesc mesh;
    mesh.points = prism::Constant(prism::BufferView::Of(Floats(points), 3, prism::DataType::Float32));
    mesh.faceVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
    mesh.faceVertexIndices = prism::BufferView::Of(indices, 1, prism::DataType::Int32);
    mesh.subdivision.scheme = prism::SubdivisionDesc::Scheme::None;
    return mesh;
}

prism::Matrix4d Translation(double x, double y, double z)
{
    prism::Matrix4d m;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) m[size_t(r)][c] = r == c ? 1.0 : 0.0;
    m[3][0] = x;
    m[3][1] = y;
    m[3][2] = z;
    return m;
}

const char* kGlass = R"(<?xml version="1.0"?>
<materialx version="1.39">
  <open_pbr_surface name="surface" type="surfaceshader">
    <input name="base_weight" type="float" value="0" />
    <input name="specular_roughness" type="float" value="0" />
    <input name="transmission_weight" type="float" value="1" />
  </open_pbr_surface>
  <surfacematerial name="Glass" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="surface" />
  </surfacematerial>
</materialx>)";

} // namespace

int main()
{
    try {
        prism::Renderer renderer(prism::test::TestRendererOptions());
        prism::Scene api = renderer.createScene();
        std::vector<prism::MeshId> meshes;
        std::vector<prism::InstanceId> instances;
        for (int i = 0; i < 4; ++i) {
            meshes.push_back(api.addMesh(Box(0.5f + 0.25f * float(i))));
            prism::InstanceDesc instance;
            instance.prototype = meshes.back();
            instance.transform = prism::Constant(Translation(1.5 * i, 0.0, 0.0));
            instances.push_back(api.addInstance(instance));
        }
        // A second placement of the first mesh: one prototype, two instances.
        prism::InstanceDesc twin;
        twin.prototype = meshes[0];
        twin.transform = prism::Constant(Translation(0.0, 0.0, 2.0));
        const prism::InstanceId twinId = api.addInstance(twin);
        prism::SpheresDesc spheres;
        spheres.centers = prism::Constant(prism::BufferView::Of(Floats({0, 1, -2, 1, 1, -2}), 3,
                                                                prism::DataType::Float32));
        spheres.radii = prism::BufferView::Of(Floats({0.4f, 0.3f}), 1, prism::DataType::Float32);
        prism::InstanceDesc ball;
        ball.prototype = api.addSpheres(spheres);
        api.addInstance(ball);
        api.commit();

        SceneManager* scene = &prism::detail::SceneAccess::committed(api);
        GpuSceneData first = BuildGpuScene(*scene, true);
        check(first.keyed && first.prototypeKeys.size() == first.prototypes.size() && first.prototypes.size() == 5,
              "a build keys each prototype (four meshes and the spheres)");

        // Placements alone: the keys stay, the arrays move. The moved
        // placement is one of a mesh's two (an instance of its prototype; a
        // mesh placed once is baked into world space, so moving it is a
        // geometry edit, as is hiding a mesh's only placement).
        api.setTransform(twinId, prism::Constant(Translation(0.5, 0.25, 2.5)));
        api.commit();
        scene = &prism::detail::SceneAccess::committed(api);
        const std::vector<PrototypeKey> firstKeys = first.prototypeKeys;
        GpuSceneData moved = BuildGpuScene(*scene, true, &first);
        check(first.positions.empty() && first.indices.empty() && first.prototypes.empty(),
              "a placement edit takes the previous build's geometry arrays");
        check(SameGeometry(first, moved), "SameGeometry keeps the geometry of a build whose arrays moved on");
        CheckEqual(moved, BuildGpuScene(*scene, true), "a placement edit");
        check(moved.prototypeKeys == firstKeys, "a placement edit keeps every prototype key");

        // Moves of an instance within the scene's bounds, then mirrored.
        for (bool mirror : {false, true}) {
            const uint64_t from = scene->state;
            GpuSceneData previous = moved;
            prism::Matrix4d world = Translation(0.25, 0.25, 2.5);
            if (mirror) world[0][0] = -1.0;
            api.setTransform(twinId, prism::Constant(world));
            api.commit();
            scene = &prism::detail::SceneAccess::committed(api);
            const std::string what = mirror ? "a mirroring move" : "a move";
            check(scene->moves && scene->moves->from == from && scene->moves->placements.size() == 1,
                  what + " commits the moved placement alone");
            const auto records = scene->moves ? MoveGpuInstances(*scene, previous, scene->moves->placements)
                                              : std::nullopt;
            check(records && records->records.size() == 1 && !records->lights, what + " moves one instance record");
            moved = BuildGpuScene(*scene, true);
            CheckEqual(previous, moved, what);
        }
        {
            GpuSceneData previous = moved;
            api.setTransform(twinId, prism::Constant(Translation(0.25, 0.25, 4.0)));
            api.commit();
            scene = &prism::detail::SceneAccess::committed(api);
            const auto records = scene->moves ? MoveGpuInstances(*scene, previous, scene->moves->placements)
                                              : std::nullopt;
            check(records && records->records.size() == 1, "a move that changes the scene's bounds");
            moved = BuildGpuScene(*scene, true);
            CheckEqual(previous, moved, "a move that changes the scene's bounds");
        }

        {
            // Two placements of one mesh under a distant light; one passes the
            // other, and the box around both shifts by its own length. An
            // emissive mesh stands in the first: with its triangles a new light
            // table would be a full preparation.
            prism::Scene pair = renderer.createScene();
            prism::InstanceDesc placed;
            placed.prototype = pair.addMesh(Box(1.0f));
            placed.transform = prism::Constant(Translation(8.0, 0.0, 0.0));
            pair.addInstance(placed);
            placed.transform = prism::Constant(Translation(0.0, 0.0, 0.0));
            const prism::InstanceId mover = pair.addInstance(placed);
            prism::MaterialDesc glow;
            glow.kind = prism::MaterialDesc::Kind::Emissive;
            placed.prototype = pair.addMesh(Box(0.5f));
            placed.transform = prism::Constant(Translation(8.0, 0.25, 0.0));
            placed.materials = {pair.addMaterial(glow)};
            pair.addInstance(placed);
            prism::LightDesc sun;
            sun.shape = prism::LightDesc::Shape::Distant;
            pair.addLight(sun);
            pair.commit();
            GpuSceneData data = BuildGpuScene(prism::detail::SceneAccess::committed(pair), true);
            const float radius = data.lightSceneRadius;
            const prism::device::LightSceneBox box = prism::device::LightSceneBounds(prism::detail::SceneAccess::committed(pair));
            pair.setTransform(mover, prism::Constant(Translation(16.0, 0.0, 0.0)));
            pair.commit();
            SceneManager& shifted = prism::detail::SceneAccess::committed(pair);
            const auto records = shifted.moves ? MoveGpuInstances(shifted, data, shifted.moves->placements) : std::nullopt;
            check(data.lights.size() > data.analyticLights && data.analyticLights == 1u, "a distant light and emissive triangles");
            const GpuSceneData rebuilt = BuildGpuScene(shifted, true);
            check(rebuilt.lightSceneRadius == radius &&
                      prism::device::LightSceneBounds(shifted).centre.x > box.centre.x + 7.0f,
                  "the move shifts the scene's box and keeps its size");
            check(records && records->records.size() == 1 && !records->lights,
                  "a move that shifts the scene's box moves one instance record");
            CheckEqual(data, rebuilt, "a move that shifts the scene's box");
            // With the caustic pass the record holds the box: a full preparation.
            prism::MaterialDesc glass;
            glass.kind = prism::MaterialDesc::Kind::MaterialXString;
            glass.document = kGlass;
            placed.materials = {pair.addMaterial(glass)};
            placed.prototype = pair.addMesh(Box(0.25f));
            pair.addInstance(placed);
            pair.commit();
            SceneManager& traced = prism::detail::SceneAccess::committed(pair);
            traced.causticPassMode = prism::CausticPassMode::On;
            traced.mneeMode = prism::MneeMode::Off; // which would prepare the scene too
            GpuSceneData passed = BuildGpuScene(traced, true);
            check(!passed.mnee && passed.causticSun && passed.lights[0].p0.w > 0.0f, "the pass traces from the distant light");
            pair.setTransform(mover, prism::Constant(Translation(0.0, 0.0, 0.0)));
            pair.commit();
            SceneManager& back = prism::detail::SceneAccess::committed(pair);
            back.causticPassMode = prism::CausticPassMode::On;
            back.mneeMode = prism::MneeMode::Off;
            check(back.moves && !MoveGpuInstances(back, passed, back.moves->placements),
                  "a move under the pass keeps the distant light's box");
            check(std::memcmp(&BuildGpuScene(back, true).lights[0].p0, &passed.lights[0].p0, sizeof(float4)) != 0,
                  "the move shifts the box in the record");
        }
        {
            // Without the pass: a move that changes the scene's size weighs the
            // distant light again, and still leaves the box out.
            prism::Scene lone = renderer.createScene();
            prism::InstanceDesc placed;
            placed.prototype = lone.addMesh(Box(1.0f));
            placed.transform = prism::Constant(Translation(8.0, 0.0, 0.0));
            lone.addInstance(placed);
            const prism::InstanceId mover = lone.addInstance(placed);
            prism::LightDesc sun;
            sun.shape = prism::LightDesc::Shape::Distant;
            lone.addLight(sun);
            lone.commit();
            GpuSceneData data = BuildGpuScene(prism::detail::SceneAccess::committed(lone), true);
            lone.setTransform(mover, prism::Constant(Translation(20.0, 0.0, 0.0)));
            lone.commit();
            SceneManager& wider = prism::detail::SceneAccess::committed(lone);
            const auto records = wider.moves ? MoveGpuInstances(wider, data, wider.moves->placements) : std::nullopt;
            check(records && records->lights, "a move that changes the scene's size weighs a distant light again");
            CheckEqual(data, BuildGpuScene(wider, true), "a move that changes the scene's size");
        }

        // One mesh's points: its key alone changes.
        std::vector<float> points;
        for (int i = 0; i < 8; ++i)
            points.insert(points.end(), {i & 1 ? 0.6f : -0.4f, i & 2 ? 1.2f : 0.0f, i & 4 ? 0.5f : -0.5f});
        api.updateMeshPoints(meshes[3], prism::Constant(prism::BufferView::Of(Floats(points), 3,
                                                                               prism::DataType::Float32)));
        api.commit();
        scene = &prism::detail::SceneAccess::committed(api);
        GpuSceneData edited = BuildGpuScene(*scene, true, &moved);
        check(!moved.positions.empty(), "a geometry edit leaves the previous build's arrays");
        check(!SameGeometry(moved, edited), "a geometry edit changes the geometry");
        CheckEqual(edited, BuildGpuScene(*scene, true), "a geometry edit");
        size_t changed = 0, kept = 0;
        for (PrototypeKey const& key : edited.prototypeKeys) {
            bool found = false;
            for (PrototypeKey const& old : moved.prototypeKeys) found = found || old == key;
            (found ? kept : changed) += 1;
        }
        check(changed == 1 && kept + 1 == edited.prototypeKeys.size(),
              "a geometry edit of one mesh changes one prototype key (changed " + std::to_string(changed) + ")");

        // Builds without the same keys compare their arrays.
        GpuSceneData copy = edited;
        copy.prototypeKeys.assign(copy.prototypeKeys.size(), PrototypeKey{});
        check(SameGeometry(copy, edited), "other keys over the same arrays are the same geometry");
        copy.positions[0] += 1.0f;
        check(!SameGeometry(copy, edited), "other keys over other arrays are other geometry");
    } catch (std::exception const& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
    if (failures) return 1;
    std::cout << "gpu scene reuse checks passed\n";
    return 0;
}
