// The meshes of a loaded file (loaded_meshes.h).

#include "loaded_meshes.h"

#include "scene_impl.h"

#include <tbb/parallel_for.h>

namespace prism::detail {

using namespace scene_detail;

namespace {

struct Part {
    InstanceId instance;
    MeshId prototype;
    Matrix4d world;
    std::vector<MaterialId> materials;  // of its slots, as bound
    MeshDesc const* desc = nullptr;
    std::unique_ptr<Mesh, mesh::ConvertedMeshDeleter> mesh;  // null: no triangles
    std::vector<int> coarseFaces;
    size_t firstVertex = 0, firstTriangle = 0;
};

bool IsDisplay(std::string_view name) { return name == "displayColor" || name == "displayOpacity"; }

bool Merges(Scene::Impl& impl, InstanceTable::Instance const& placement, MeshDesc const& desc)
{
    if (desc.instanced || desc.faceVertexCounts.empty() ||
        desc.subdivision.scheme != SubdivisionDesc::Scheme::None || Deforms(desc)) return false;
    if (!placement.visible() || placement.shadowCatcher() || !placement.motion().empty() || !placement.primvars().empty() ||
        !placement.lightLinkCategories().empty() || !placement.shadowLinkCategories().empty()) return false;
    for (Primvar const& primvar : desc.primvars)
        if (IsDisplay(primvar.name) && primvar.interpolation == Interpolation::Constant) return false;
    for (MaterialId id : placement.materials()) {
        if (!id) continue;
        auto const& material = impl.materials.get(id.v, "material").compiled;
        if (!material || material->hasDisplacement()) return false;
    }
    return true;
}

// As the commit finds it for the placement's shape.
bool TangentFree(Scene::Impl& impl, std::vector<MaterialId> const& materials)
{
    for (size_t slot = 0; slot < materials.size(); ++slot) {
        const MaterialId id = materials[slot];
        // Slot 0 without a material is the grey Diffuse.
        if (!id && slot == 0) continue;
        if (!id || !impl.materials.get(id.v, "material").compiled->tangentIndependent()) return false;
    }
    return true;
}

template <class T>
BufferView Owned(std::shared_ptr<std::vector<T>> const& values, uint32_t components, DataType type)
{
    return BufferView::Of(std::shared_ptr<const std::vector<T>>(values), components, type);
}

} // namespace

LoadedGeometry ListLoadedMeshes(Scene& scene, std::vector<InstanceId> const& instances,
                                std::vector<std::string> const& materialNames, bool merge)
{
    Scene::Impl& impl = SceneAccess::impl(scene);
    LoadedGeometry result;
    std::map<uint64_t, size_t> placements;  // of each mesh
    impl.instances.forEach([&](uint64_t, InstanceTable::Instance const& instance) {
        const PrototypeId prototype = instance.prototype();
        if (prototype.kind() == PrototypeId::Kind::Mesh) ++placements[prototype.value()];
    });
    std::vector<Part> parts;
    std::set<MaterialId> bound;
    for (InstanceId id : instances) {
        const InstanceTable::Instance placement = impl.instances.get(id.v);
        const PrototypeId prototype = placement.prototype();
        bound.insert(placement.materials().begin(), placement.materials().end());
        if (merge && prototype.kind() == PrototypeId::Kind::Mesh && placements[prototype.value()] == 1) {
            MeshDesc const& desc = impl.meshes.get(prototype.value(), "mesh").desc;
            if (Merges(impl, placement, desc)) {
                parts.push_back({id, prototype.mesh(), placement.world(), placement.materials(), &desc});
                continue;
            }
        }
        result.instances.push_back(id);
    }
    for (MaterialId id : bound) {
        if (!id) continue;
        Material const* material = impl.materials.get(id.v, "material").compiled.get();
        auto const* mdl = dynamic_cast<MDLMaterial const*>(material);
        if (material == ErrorMaterial::Shared() || (mdl && !mdl->is_valid())) ++result.failedMaterials;
        else if (mdl) ++result.materials;
    }

    mesh::SubdivisionSettings settings;
    settings.sharedTangents = mesh::ResolveSharedTangents(impl.options.sharedTangents);
    tbb::parallel_for(size_t(0), parts.size(), [&](size_t i) {
        Part& part = parts[i];
        part.mesh.reset(new Mesh());
        const bool tangentFree = TangentFree(impl, part.materials);
        if (!mesh::BuildPolygonMesh(SourceOf(*part.desc, {}), part.world, *part.mesh, part.coarseFaces,
                                    mesh::SharesTangents(settings, tangentFree), nullptr, !tangentFree))
            part.mesh.reset();
    });
    size_t vertices = 0, triangles = 0;
    std::map<std::string, int> primvars;  // the components of every primvar a part has
    for (Part& part : parts) {
        if (!part.mesh) continue;
        part.firstVertex = vertices;
        part.firstTriangle = triangles;
        vertices += part.mesh->vertices.size();
        triangles += part.mesh->indices.size() / 3;
        for (auto const& primvar : part.mesh->primvars) {
            int& components = primvars[primvar.name];
            components = std::max(components, primvar.components);
        }
    }

    // The material of each slot of a part: an empty slot takes slot 0's.
    auto materialsOf = [](Part const& part) {
        std::vector<MaterialId> materials = part.materials;
        if (materials.empty()) materials.emplace_back();
        for (MaterialId& id : materials)
            if (!id) id = materials.front();
        return materials;
    };
    auto slotOf = [](Part const& part, size_t triangle, size_t slots) {
        BufferView const& faceSlots = part.desc->faceMaterialSlots;
        const size_t face = size_t(part.coarseFaces[triangle]);
        const int slot = face < faceSlots.count ? IntAt(faceSlots, face) : 0;
        return slot > 0 && size_t(slot) < slots ? size_t(slot) : size_t(0);
    };
    std::set<MaterialId> used;
    for (Part const& part : parts) {
        if (!part.mesh) continue;
        const std::vector<MaterialId> materials = materialsOf(part);
        std::vector<bool> seen(materials.size(), false);
        for (size_t t = 0; t < part.coarseFaces.size(); ++t) seen[slotOf(part, t, materials.size())] = true;
        for (size_t slot = 0; slot < materials.size(); ++slot)
            if (seen[slot]) used.insert(materials[slot]);
    }
    std::map<std::string, size_t> order;
    for (size_t i = 0; i < materialNames.size(); ++i) order.emplace(materialNames[i], i + 1);
    InstanceDesc merged;
    merged.primId = 0;
    merged.materials.assign(used.begin(), used.end());
    auto rank = [&](MaterialId id) {
        if (!id) return size_t(0);
        const auto found = order.find(impl.materials.get(id.v, "material").desc.name);
        return found != order.end() ? found->second : materialNames.size() + 1;
    };
    std::stable_sort(merged.materials.begin(), merged.materials.end(),
                     [&](MaterialId a, MaterialId b) { return rank(a) < rank(b); });
    std::map<MaterialId, int32_t> slots;
    for (size_t slot = 0; slot < merged.materials.size(); ++slot) slots[merged.materials[slot]] = int32_t(slot);

    auto points = std::make_shared<std::vector<float>>(3 * vertices);
    auto normals = std::make_shared<std::vector<float>>(3 * vertices);
    auto uvs = std::make_shared<std::vector<float>>(2 * vertices);
    auto indices = std::make_shared<std::vector<uint32_t>>(3 * triangles);
    auto faceSlots = std::make_shared<std::vector<int32_t>>(triangles);
    auto singleSided = std::make_shared<std::vector<uint8_t>>(triangles);
    std::vector<std::shared_ptr<std::vector<float>>> values;
    for (auto const& [name, components] : primvars)
        values.push_back(std::make_shared<std::vector<float>>(vertices * size_t(components)));
    tbb::parallel_for(size_t(0), parts.size(), [&](size_t i) {
        Part const& part = parts[i];
        if (!part.mesh) return;
        Mesh const& m = *part.mesh;
        for (size_t v = 0; v < m.vertices.size(); ++v) {
            const size_t at = part.firstVertex + v;
            for (size_t c = 0; c < 3; ++c) {
                (*points)[3 * at + c] = m.vertices[v][c];
                (*normals)[3 * at + c] = m.normals[v][c];
            }
            (*uvs)[2 * at] = m.texcoords[v].u();
            (*uvs)[2 * at + 1] = m.texcoords[v].v();
        }
        for (size_t k = 0; k < m.indices.size(); ++k)
            (*indices)[3 * part.firstTriangle + k] = uint32_t(part.firstVertex + m.indices[k]);
        const std::vector<MaterialId> materials = materialsOf(part);
        for (size_t t = 0; t < part.coarseFaces.size(); ++t) {
            (*faceSlots)[part.firstTriangle + t] = slots.at(materials[slotOf(part, t, materials.size())]);
            (*singleSided)[part.firstTriangle + t] = m.single_sided_all ? 1 : 0;
        }
        size_t p = 0;
        for (auto const& [name, components] : primvars) {
            std::vector<float>& out = *values[p++];
            const auto own = std::find_if(m.primvars.begin(), m.primvars.end(),
                                          [&](Mesh::Primvar const& primvar) { return primvar.name == name; });
            for (size_t v = 0; v < m.vertices.size(); ++v)
                for (int c = 0; c < components; ++c) {
                    // A primvar the part does not have: the value its readers fall back to.
                    float value = IsDisplay(name) ? 1.0f : 0.0f;
                    if (own != m.primvars.end())
                        value = c < own->components
                            ? m.primvarValues[v * size_t(m.primvarStride) + size_t(own->offset + c)] : 0.0f;
                    out[(part.firstVertex + v) * size_t(components) + size_t(c)] = value;
                }
        }
    });

    // Last to first, so that the merged mesh takes the first one's place in the scene.
    for (auto part = parts.rbegin(); part != parts.rend(); ++part) {
        scene.remove(part->instance);
        scene.remove(part->prototype);
    }
    if (triangles) {
        MeshDesc desc;
        desc.points = Constant(Owned(points, 3, DataType::Float32));
        desc.faceVertexIndices = Owned(indices, 1, DataType::UInt32);
        desc.normals = Owned(normals, 3, DataType::Float32);
        desc.uvs = Owned(uvs, 2, DataType::Float32);
        desc.uvsInterpolation = Interpolation::Vertex;
        size_t p = 0;
        for (auto const& [name, components] : primvars)
            desc.primvars.push_back({name, Interpolation::Vertex,
                                     Owned(values[p++], uint32_t(components), DataType::Float32)});
        desc.faceMaterialSlots = Owned(faceSlots, 1, DataType::Int32);
        if (std::find(singleSided->begin(), singleSided->end(), uint8_t(1)) != singleSided->end())
            desc.singleSidedFaces = Owned(singleSided, 1, DataType::UInt8);
        const MeshId mesh = scene.addMesh(desc);
        merged.prototype = mesh;
        result.meshes.push_back(mesh);
        result.instances.insert(result.instances.begin(), scene.addInstance(merged));
        result.triangles = triangles;
    }
    for (InstanceId id : result.instances) {
        const PrototypeId prototype = impl.instances.get(id.v).prototype();
        if (prototype.kind() != PrototypeId::Kind::Mesh) continue;
        const MeshId mesh = prototype.mesh();
        if (std::find(result.meshes.begin(), result.meshes.end(), mesh) != result.meshes.end()) continue;
        result.meshes.push_back(mesh);
        BufferView const& counts = impl.meshes.get(mesh.v, "mesh").desc.faceVertexCounts;
        for (size_t face = 0; face < counts.count; ++face) result.triangles += size_t(std::max(0, IntAt(counts, face) - 2));
    }
    return result;
}

} // namespace prism::detail
