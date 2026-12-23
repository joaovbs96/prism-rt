// The GPU scene stores a triangle prototype's normals, texture coordinates
// and tangents (GpuPrototype.attributes): normals per vertex beside the
// positions, texture coordinates and tangents only when they carry something:
// - AppendAttribute packs an attribute after the earlier ones, pads a short
//   array with zeros and appends nothing for an absent one;
// - ReadsAsAbsent accepts only arrays that shade as zeros;
// - BuildGpuScene keeps every normal and leaves out the texture coordinates
//   and tangents of meshes without texture coordinates, and every vertex shades (read through the
//   prototype's first entries, as accessors.hlsl does) as with the full
//   layout, one entry per vertex;
// - a build that takes a previous build's arrays gives the same layout.
// CPU only, no device.
#include "device/gpu/gpu_scene.h"
#include "scene/geometry.h"
#include "scene/scene_manager.h"
#include "scene/scene_internal.h"
#include "../scene_api_test_util.h"

#include <prism/renderer.h>
#include <prism/scene.h>

#include <algorithm>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <unordered_set>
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

std::shared_ptr<const std::vector<float>> Floats(std::vector<float> values)
{
    return std::make_shared<const std::vector<float>>(std::move(values));
}

// A box as a triangle list (no shared vertices across faces: 24 corners),
// with texture coordinates when `uvs` is set.
prism::MeshDesc Box(float size, bool uvs)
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
    if (uvs) {
        std::vector<float> st;
        for (int face = 0; face < 6; ++face)
            st.insert(st.end(), {0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f});
        mesh.uvs = prism::BufferView::Of(Floats(st), 2, prism::DataType::Float32);
        mesh.uvsInterpolation = prism::Interpolation::FaceVarying;
    }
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

// The meshes of the triangle prototypes, in BuildGpuScene's order (by
// placement id, each geometry at its first use).
std::vector<Mesh const*> PrototypeMeshes(SceneManager const& scene)
{
    std::vector<int> placements;
    for (auto const& [id, geometry] : scene.placements())
        if (!scene.disabled_placements.contains(id)) placements.push_back(id);
    std::sort(placements.begin(), placements.end());
    std::vector<Mesh const*> meshes;
    std::unordered_set<Geometry const*> seen;
    for (int id : placements) {
        Geometry const* geometry = scene.placedGeometry(id);
        if (geometry && seen.insert(geometry).second) meshes.push_back(dynamic_cast<Mesh const*>(geometry));
    }
    return meshes;
}

// Reads vertex `v` (a positions index) of `proto`'s attribute as the kernels do.
std::vector<float> Read(std::vector<float> const& array, uint32_t first, GpuPrototype const& proto, uint32_t v,
                        size_t components)
{
    std::vector<float> value(components, 0.0f);
    if (first == kAttributeAbsent) return value;
    const size_t i = size_t(first) + (v - proto.info.y);
    for (size_t c = 0; c < components; ++c) value[c] = array[components * i + c];
    return value;
}

// What the full layout held at vertex `k` of a mesh: its value, or zeros
// past the end of a short (or absent) array.
std::vector<float> Former(float const* source, size_t sourceFloats, size_t k, size_t components)
{
    std::vector<float> value(components, 0.0f);
    for (size_t c = 0; c < components; ++c)
        if (components * k + c < sourceFloats) value[c] = source[components * k + c];
    return value;
}

// A tangent as the kernels use it: its direction and the sign of its handedness.
std::vector<float> Shaded(std::vector<float> tangent)
{
    tangent[3] = tangent[3] < 0.0f ? -1.0f : 1.0f;
    return tangent;
}

bool AnyNonZero(float const* values, size_t floats)
{
    for (size_t i = 0; i < floats; ++i)
        if (values[i] != 0.0f) return true;
    return false;
}

bool TangentsCarry(std::vector<float> const& tangents)
{
    for (size_t i = 0; i < tangents.size(); ++i)
        if (i % 4 == 3 ? tangents[i] < 0.0f : tangents[i] != 0.0f) return true;
    return false;
}

void CheckLayout(SceneManager const& scene, GpuSceneData const& data, std::string const& what)
{
    const std::vector<Mesh const*> meshes = PrototypeMeshes(scene);
    check(meshes.size() == data.prototypes.size(), what + ": one prototype per geometry");
    size_t texcoords = 0, tangents = 0, absentTexcoords = 0, presentTexcoords = 0;
    for (size_t p = 0; p < data.prototypes.size() && p < meshes.size(); ++p) {
        GpuPrototype const& proto = data.prototypes[p];
        Mesh const* mesh = meshes[p];
        if (proto.info.x != kProtoTriangles || !mesh) continue;
        const size_t vertices = mesh->vertices.size();
        check(proto.attributes.w == vertices, what + ": the prototype records its vertex count");
        const bool hasNormals = AnyNonZero(reinterpret_cast<float const*>(mesh->normals.data()),
                                           3 * mesh->normals.size());
        const bool hasTexcoords = AnyNonZero(reinterpret_cast<float const*>(mesh->texcoords.data()),
                                             2 * mesh->texcoords.size());
        const bool hasTangents = TangentsCarry(mesh->tangents);
        check(hasNormals, what + ": every mesh has normals");
        check(proto.attributes.x == proto.info.y, what + ": normals are stored per vertex, beside the positions");
        check((proto.attributes.y == kAttributeAbsent) == !hasTexcoords,
              what + ": texture coordinates are stored exactly when the mesh has them");
        check((proto.attributes.z == kAttributeAbsent) == !hasTangents,
              what + ": tangents are stored exactly when they have a direction");
        check(hasTangents == hasTexcoords, what + ": a box has tangents exactly when it has texture coordinates");
        (hasTexcoords ? presentTexcoords : absentTexcoords) += 1;
        if (hasTexcoords) texcoords += vertices;
        if (hasTangents) tangents += vertices;
        bool same = true;
        for (uint32_t k = 0; k < vertices; ++k) {
            const uint32_t v = proto.info.y + k;
            same = same &&
                Read(data.normals, proto.attributes.x, proto, v, 3) ==
                    Former(reinterpret_cast<float const*>(mesh->normals.data()), 3 * mesh->normals.size(), k, 3) &&
                Read(data.texcoords, proto.attributes.y, proto, v, 2) ==
                    Former(reinterpret_cast<float const*>(mesh->texcoords.data()), 2 * mesh->texcoords.size(), k, 2) &&
                Shaded(Read(data.tangents, proto.attributes.z, proto, v, 4)) ==
                    Shaded(Former(mesh->tangents.data(), mesh->tangents.size(), k, 4));
        }
        check(same, what + ": prototype " + std::to_string(p) + " shades as with the full layout");
    }
    check(data.normals.size() == data.positions.size() && data.texcoords.size() == 2 * texcoords &&
              data.tangents.size() == 4 * tangents,
          what + ": the arrays hold only the meshes that have each attribute (texture coordinates " +
              std::to_string(data.texcoords.size()) + " floats for " + std::to_string(texcoords) + " vertices)");
    check(absentTexcoords > 0 && presentTexcoords > 0,
          what + ": the scene has meshes with and without texture coordinates");
    check(data.texcoords.size() < 2 * data.positions.size() / 3 && data.tangents.size() < 4 * data.positions.size() / 3,
          what + ": meshes without texture coordinates take no room for them or their tangents");
}

} // namespace

int main()
{
    // AppendAttribute alone.
    {
        std::vector<float> array;
        const float a[] = {1, 2, 3, 4, 5, 6};
        check(AppendAttribute(array, 3, 2, a, 6) == 0 && array.size() == 6, "the first attribute starts at 0");
        check(AppendAttribute(array, 3, 4, nullptr, 0) == kAttributeAbsent && array.size() == 6,
              "an absent attribute appends nothing");
        const float b[] = {7, 8, 9};
        check(AppendAttribute(array, 3, 2, b, 3) == 2 && array.size() == 12, "the next starts after the first");
        check(array[6] == 7 && array[8] == 9 && array[9] == 0 && array[11] == 0, "a short array is padded with zeros");
        const float c[] = {1, 1, 1, 1, 1, 1, 1, 1, 1};
        check(AppendAttribute(array, 3, 2, c, 9) == 4 && array.size() == 18, "a long array is cut to the vertices");
        check(AppendAttribute(array, 3, 0, c, 9) == kAttributeAbsent, "a prototype without vertices stores nothing");

        const float zeros[] = {0, 0, 0, 0, 0, 0, 0, 0};
        const float negativeZero[] = {0, -0.0f, 0, 0};
        const float tiny[] = {0, 0, 1e-38f, 0};
        const float handed[] = {0, 0, 0, 1, 0, 0, 0, 0};
        const float leftHanded[] = {0, 0, 0, 1, 0, 0, 0, -1};
        const float nan[] = {0, 0, 0, std::numeric_limits<float>::quiet_NaN()};
        check(ReadsAsAbsent(zeros, 8, 2, false) && ReadsAsAbsent(nullptr, 0, 3, false), "zeros read as absent");
        check(!ReadsAsAbsent(negativeZero, 4, 2, false), "a negative zero is kept, bit for bit");
        check(!ReadsAsAbsent(tiny, 4, 2, false), "a denormal is kept");
        check(!ReadsAsAbsent(handed, 8, 4, false), "a handedness counts without `handedness`");
        check(ReadsAsAbsent(handed, 8, 4, true), "zero-length tangents with a positive handedness read as absent");
        check(!ReadsAsAbsent(leftHanded, 8, 4, true), "a negative handedness is kept");
        check(!ReadsAsAbsent(nan, 4, 4, true), "a NaN handedness is kept");
    }

    try {
        prism::Renderer renderer(prism::test::TestRendererOptions());
        prism::Scene api = renderer.createScene();
        std::vector<prism::MeshId> meshes;
        for (int i = 0; i < 4; ++i) {
            meshes.push_back(api.addMesh(Box(0.5f + 0.25f * float(i), i % 2 == 1)));
            prism::InstanceDesc instance;
            instance.prototype = meshes.back();
            instance.transform = prism::Constant(Translation(1.5 * i, 0.0, 0.0));
            api.addInstance(instance);
        }
        // A second placement of a mesh without texture coordinates.
        prism::InstanceDesc twin;
        twin.prototype = meshes[0];
        twin.transform = prism::Constant(Translation(0.0, 0.0, 2.0));
        const prism::InstanceId twinId = api.addInstance(twin);
        prism::SpheresDesc spheres;
        spheres.centers = prism::Constant(prism::BufferView::Of(Floats({0, 1, -2}), 3, prism::DataType::Float32));
        spheres.radii = prism::BufferView::Of(Floats({0.4f}), 1, prism::DataType::Float32);
        prism::InstanceDesc ball;
        ball.prototype = api.addSpheres(spheres);
        api.addInstance(ball);
        api.commit();

        SceneManager* scene = &prism::detail::SceneAccess::committed(api);
        GpuSceneData first = BuildGpuScene(*scene, true);
        CheckLayout(*scene, first, "a build from nothing");
        bool sphereAbsent = false;
        for (GpuPrototype const& proto : first.prototypes)
            if (proto.info.x == kProtoSpheres)
                sphereAbsent = proto.attributes.x == kAttributeAbsent && proto.attributes.y == kAttributeAbsent &&
                    proto.attributes.z == kAttributeAbsent && proto.attributes.w == 0;
        check(sphereAbsent, "a sphere prototype stores no vertex attributes");

        // A placement edit: the arrays move from the previous build.
        api.setTransform(twinId, prism::Constant(Translation(0.5, 0.25, 2.5)));
        api.commit();
        scene = &prism::detail::SceneAccess::committed(api);
        GpuSceneData moved = BuildGpuScene(*scene, true, &first);
        CheckLayout(*scene, moved, "a build from the previous one");
        GpuSceneData fresh = BuildGpuScene(*scene, true);
        check(moved.prototypes.size() == fresh.prototypes.size() &&
                  std::memcmp(moved.prototypes.data(), fresh.prototypes.data(),
                              moved.prototypes.size() * sizeof(GpuPrototype)) == 0 &&
                  moved.texcoords == fresh.texcoords && moved.normals == fresh.normals &&
                  moved.tangents == fresh.tangents,
              "a build from the previous one has the layout of a build from nothing");
    } catch (std::exception const& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
    if (failures) return 1;
    std::cout << "gpu vertex attribute checks passed\n";
    return 0;
}
