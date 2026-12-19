// BuildGpuScene's per-primitive material tables of a prototype's instances.
// Placements of equal bindings share one table; each instance must still get
// the materials of its own binding, its own per-face slots and, with
// prism:geometry:honorDoubleSided, its own culled triangles:
// - every entry resolves to the material SceneManager resolves for that
//   placement and primitive (one GPU record per material);
// - the cull bit of every entry is SceneManager::culledBackFace;
// - instances of equal bindings share a table, other bindings do not, and
//   placements of equal materials share the scene's triangle table.
// CPU only, no device.
#include "device/gpu/gpu_scene.h"
#include "device/gpu/instance_split.h"
#include "material/program/gpu_program_code.h"
#include "scene/scene_manager.h"
#include "scene/scene_internal.h"
#include "../scene_api_test_util.h"

#include <prism/renderer.h>
#include <prism/scene.h>

#include <algorithm>
#include <iostream>
#include <map>
#include <memory>
#include <set>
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

template <class T> prism::BufferView View(std::vector<T> values, uint32_t components, prism::DataType type)
{
    return prism::BufferView::Of(std::make_shared<const std::vector<T>>(std::move(values)), components, type);
}

// A box of six quads (twelve triangles) with per-face material slots 0, 1,
// 0, 2, 1, 0; faces 1 and 4 single-sided.
prism::MeshDesc Box()
{
    std::vector<float> points;
    for (int i = 0; i < 8; ++i)
        points.insert(points.end(), {i & 1 ? 0.5f : -0.5f, i & 2 ? 1.0f : 0.0f, i & 4 ? 0.5f : -0.5f});
    prism::MeshDesc mesh;
    mesh.points = prism::Constant(View(points, 3, prism::DataType::Float32));
    mesh.faceVertexCounts = View(std::vector<int32_t>(6, 4), 1, prism::DataType::Int32);
    mesh.faceVertexIndices = View(std::vector<int32_t>{0, 1, 3, 2, 4, 6, 7, 5, 0, 4, 5, 1,
                                                       2, 3, 7, 6, 0, 2, 6, 4, 1, 5, 7, 3},
                                  1, prism::DataType::Int32);
    mesh.faceMaterialSlots = View(std::vector<int32_t>{0, 1, 0, 2, 1, 0}, 1, prism::DataType::Int32);
    mesh.singleSidedFaces = View(std::vector<uint8_t>{0, 1, 0, 0, 1, 0}, 1, prism::DataType::UInt8);
    mesh.subdivision.scheme = prism::SubdivisionDesc::Scheme::None;
    return mesh;
}

// A quad without material slots (its binding has no triangle table).
prism::MeshDesc Quad()
{
    prism::MeshDesc mesh;
    mesh.points = prism::Constant(View(std::vector<float>{-0.5f, 0, 0, 0.5f, 0, 0, 0.5f, 1, 0, -0.5f, 1, 0}, 3,
                                       prism::DataType::Float32));
    mesh.faceVertexCounts = View(std::vector<int32_t>{4}, 1, prism::DataType::Int32);
    mesh.faceVertexIndices = View(std::vector<int32_t>{0, 1, 2, 3}, 1, prism::DataType::Int32);
    mesh.subdivision.scheme = prism::SubdivisionDesc::Scheme::None;
    return mesh;
}

prism::Matrix4d Translation(double x)
{
    prism::Matrix4d m;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) m[size_t(r)][c] = r == c ? 1.0 : 0.0;
    m[3][0] = x;
    return m;
}

// The material SceneManager resolves for a placement's primitive.
Material* Resolve(SceneManager& scene, int id, uint32_t primitive)
{
    if (auto binding = scene.placement_materials.find(id); binding != scene.placement_materials.end()) {
        if (Material* triangle = binding->second.triangles.at(size_t(primitive))) return triangle;
        if (binding->second.fallback) return binding->second.fallback;
    }
    return scene.geometry.at(id)->getMaterial(primitive, unsigned(id));
}

} // namespace

int main()
{
    try {
        prism::Renderer renderer(prism::test::TestRendererOptions());
        prism::Scene api = renderer.createScene();
        std::vector<prism::MaterialId> colors;
        for (int i = 0; i < 4; ++i) {
            prism::MaterialDesc material;
            material.kind = prism::MaterialDesc::Kind::Diffuse;
            material.color = prism::Color3(i == 0 ? 0.8f : 0.1f, i == 1 ? 0.8f : 0.1f, i == 2 ? 0.8f : 0.1f);
            colors.push_back(api.addMaterial(material));
        }
        const prism::MeshId box = api.addMesh(Box());
        const prism::MeshId quad = api.addMesh(Quad());
        // Instances, in placement order. Boxes: 0 and 3 equal, 1 the same
        // materials in another order, 2 slot 0 alone (the other slots fall
        // back to it), 4 as 0 but single-sided as a whole placement (below),
        // 5 slot 0 as 0's and slots 1 and 2 swapped (another triangle table,
        // the same fallback). Quads: 6 and 7 differ in their fallback alone.
        struct Placed {
            prism::MeshId mesh;
            std::vector<prism::MaterialId> materials;
            size_t distinct;  // distinct materials of its triangles
        };
        const std::vector<Placed> bindings = {
            {box, {colors[0], colors[1], colors[2]}, 3},
            {box, {colors[2], colors[1], colors[0]}, 3},
            {box, {colors[3]}, 1},
            {box, {colors[0], colors[1], colors[2]}, 3},
            {box, {colors[0], colors[1], colors[2]}, 3},
            {box, {colors[0], colors[2], colors[1]}, 3},
            {quad, {colors[1]}, 1},
            {quad, {colors[2]}, 1},
        };
        for (size_t i = 0; i < bindings.size(); ++i) {
            prism::InstanceDesc instance;
            instance.prototype = bindings[i].mesh;
            instance.transform = prism::Constant(Translation(1.5 * double(i)));
            instance.materials = bindings[i].materials;
            api.addInstance(instance);
        }
        prism::detail::SceneRenderSettings settings;
        settings.honorDoubleSided = true;
        prism::detail::SceneAccess::setRenderSettings(api, settings);
        api.commit();
        SceneManager& scene = prism::detail::SceneAccess::committed(api);

        std::vector<int> ids;
        for (auto const& [id, geometry] : scene.geometry) ids.push_back(id);
        std::sort(ids.begin(), ids.end());
        check(ids.size() == bindings.size(), "one placement per instance");
        if (ids.size() == bindings.size()) scene.single_sided_placements.insert(ids[4]);
        check(scene.cullsBackFaces(), "the scene culls back faces");
        if (ids.size() == bindings.size()) {
            auto storage = [&](size_t i) { return scene.placement_materials.at(ids[i]).triangles.storage(); };
            check(storage(0) != nullptr && storage(0) == storage(3) && storage(0) == storage(4),
                  "placements of equal materials share one triangle table, also with others between them");
            check(storage(0) != storage(1) && storage(0) != storage(5), "other materials, other triangle tables");
        }

        for (bool culling : {false, true}) {
            scene.honorDoubleSided = culling;
            const std::string mode = culling ? " (culling)" : " (no culling)";
            const GpuSceneData data = BuildGpuScene(scene, false);
            check(data.instances.size() == ids.size() && data.prototypes.size() == 2,
                  "two prototypes, one record per instance" + mode);
            std::map<Material*, uint32_t> records;
            std::set<uint32_t> recordsSeen;
            std::map<int, uint32_t> tableOf;
            for (GpuInstance const& instance : data.instances) {
                const int id = int(instance.info.w);
                tableOf[id] = instance.info.z;
                Placed const& placed = bindings.at(size_t(id - ids[0]));
                const uint32_t primitives = data.prototypes[instance.info.x].info.w;
                check(primitives == (placed.mesh == box ? 12u : 2u), "the prototype's triangles" + mode);
                bool anyCulled = false;
                std::set<Material*> materials;
                for (uint32_t p = 0; p < primitives; ++p) {
                    const uint32_t entry = data.primitiveMaterials[instance.info.z + p];
                    const uint32_t record = entry & kPrimitiveMaterialMask;
                    Material* material = Resolve(scene, id, p);
                    materials.insert(material);
                    auto [known, fresh] = records.emplace(material, record);
                    check(known->second == record, "placement " + std::to_string(id) + " triangle " +
                                                       std::to_string(p) + ": its own material" + mode);
                    if (fresh) check(recordsSeen.insert(record).second, "one GPU record per material" + mode);
                    const bool culled = (entry & kPrimitiveCullBackFace) != 0u;
                    check(culled == scene.culledBackFace(id, int(p)), "placement " + std::to_string(id) +
                                                                          " triangle " + std::to_string(p) +
                                                                          ": its culling" + mode);
                    anyCulled = anyCulled || culled;
                }
                check(anyCulled == ((instance.info.y & kInstanceCullBackFaces) != 0u),
                      "placement " + std::to_string(id) + ": the instance's culling flag" + mode);
                check(materials.size() == placed.distinct,
                      "placement " + std::to_string(id) + ": the materials of its binding" + mode);
            }
            if (ids.size() == bindings.size()) {
                check(tableOf[ids[0]] == tableOf[ids[3]], "equal bindings share a table" + mode);
                check(tableOf[ids[0]] != tableOf[ids[1]] && tableOf[ids[0]] != tableOf[ids[2]] &&
                          tableOf[ids[0]] != tableOf[ids[5]] && tableOf[ids[6]] != tableOf[ids[7]],
                      "other bindings have their own tables" + mode);
                check((tableOf[ids[0]] != tableOf[ids[4]]) == culling,
                      "a single-sided placement has its own table only with culling" + mode);
            }
        }

        // ApplyMdlShaderCode's opaque instances (scanned once per table):
        // each instance's flag is that of its own table, with a cutout in
        // some tables and not in others.
        {
            scene.honorDoubleSided = false;
            prism::MaterialDesc cutout;
            cutout.kind = prism::MaterialDesc::Kind::Diffuse;
            cutout.opacity = 0.5f;
            const prism::MaterialId cutoutId = api.addMaterial(cutout);
            std::vector<prism::InstanceId> cutouts;
            for (int i = 0; i < 3; ++i) {
                prism::InstanceDesc instance;
                instance.prototype = box;
                instance.transform = prism::Constant(Translation(20.0 + 1.5 * double(i)));
                instance.materials = {colors[0], cutoutId, colors[2]};
                cutouts.push_back(api.addInstance(instance));
            }
            api.commit();
            SceneManager& edited = prism::detail::SceneAccess::committed(api);
            GpuSceneData data = BuildGpuScene(edited, false);
            prism::material::MdlShaderCode code;
            code.success = true;
            ApplyMdlShaderCode(data, code);
            size_t opaque = 0, notOpaque = 0;
            for (GpuInstance const& instance : data.instances) {
                const uint32_t primitives = data.prototypes[instance.info.x].info.w;
                bool expected = true;
                for (uint32_t p = 0; p < primitives && expected; ++p)
                    expected = AlwaysBlocksShadows(
                        data.materials[data.primitiveMaterials[instance.info.z + p] & kPrimitiveMaterialMask]);
                const bool flagged = (instance.info.y & kInstanceOpaque) != 0u;
                check(flagged == expected, "placement " + std::to_string(instance.info.w) +
                                               ": the opaque flag of its own table");
                (flagged ? opaque : notOpaque) += 1;
            }
            check(opaque == bindings.size() && notOpaque == cutouts.size(),
                  "the cutout's instances alone are not opaque (" + std::to_string(opaque) + " opaque, " +
                      std::to_string(notOpaque) + " not)");
            check(data.hasCutouts, "the scene has cutouts");
        }
    } catch (std::exception const& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
    if (failures) return 1;
    std::cout << "gpu scene material table checks passed\n";
    return 0;
}
