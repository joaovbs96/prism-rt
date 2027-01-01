#include "texture_plan_scene.h"

#include "motion/motion_layer.h"
#include "scene/batched_spheres.h"
#include "scene/scene_manager.h"
#include "texture/texture_service.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <tuple>
#include <unordered_map>

namespace prism::device::gpu {

namespace {

// Whether paths meet the material without a footprint: the glass solver's chains
// and the caustic pass's light paths, which read level 0.
bool ReadWithoutFootprint(SceneManager const& scene, Material const& material)
{
    if (scene.mneeMode != prism::MneeMode::Off && material.smoothGlassIor() > 0.0f) return true;
    return scene.causticPassMode != prism::CausticPassMode::Off &&
        (material.smoothLobes() || material.thinTransmissive() || !material.noCutout());
}

// The material of a primitive as SceneManager::getMaterial finds it.
Material* PlacedMaterial(SceneManager& scene, int id, Geometry* geometry, unsigned primitive)
{
    if (auto const* binding = scene.binding(id)) {
        if (Material* own = binding->triangles.at(size_t(primitive))) return own;
        if (binding->fallback) return binding->fallback;
    }
    try {
        return geometry->getMaterial(primitive, scene.instanced(id) ? unsigned(id) : RTC_INVALID_GEOMETRY_ID);
    } catch (std::exception const&) {
        return nullptr;
    }
}

size_t PrimitiveCount(Geometry const* geometry)
{
    if (auto const* mesh = dynamic_cast<Mesh const*>(geometry)) return mesh->indices.size() / 3;
    if (auto const* spheres = dynamic_cast<BatchedSpheres const*>(geometry)) return spheres->entries.size();
    return geometry->type == RTC_GEOMETRY_TYPE_SPHERE_POINT ? 1 : 0;
}

PlanGeometry MakeGeometry(Geometry const* geometry, size_t primitives)
{
    PlanGeometry result;
    if (auto const* mesh = dynamic_cast<Mesh const*>(geometry)) {
        result.positions = mesh->vertices.data();
        result.vertices = mesh->vertices.size();
        if (mesh->texcoords.size() >= mesh->vertices.size()) result.texcoords = mesh->texcoords.data();
        result.indices = mesh->indices.data();
        result.triangles = primitives;
        return result;
    }
    result.spheres.resize(primitives);
    for (size_t i = 0; i < primitives; ++i)
        geometry->analyticSphere(unsigned(i), &result.spheres[i].center, &result.spheres[i].radius);
    return result;
}

} // namespace

ScenePlanInput MakeScenePlanInput(SceneManager& scene,
                                  std::vector<std::shared_ptr<const prism::TextureResource>> const& images,
                                  std::vector<StreamedImage> const& stored, std::vector<bool> const& pinned)
{
    ScenePlanInput result;
    TexturePlanInput& input = result.input;
    input.images.resize(images.size());
    std::unordered_multimap<std::string, uint32_t> index; // files several images share
    for (size_t i = 0; i < images.size(); ++i) {
        input.images[i].image = stored[i];
        input.images[i].whole = (i < pinned.size() && pinned[i]) || scene.textureFiltering != prism::TextureFiltering::Filtered;
        index.emplace(images[i]->preparedPath().string(), uint32_t(i));
    }
    std::vector<bool> read(images.size(), false); // by a material that says where

    std::unordered_map<Material*, uint32_t> materials;
    auto material = [&](Material* placed) {
        auto [found, added] = materials.emplace(placed, uint32_t(input.materials.size()));
        if (!added) return found->second;
        PlanMaterial& plan = input.materials.emplace_back();
        if (!placed) return found->second;
        const bool whole = ReadWithoutFootprint(scene, *placed);
        for (prism::TextureUse const& use : placed->textureUses()) {
            if (use.kind == prism::TextureUse::Kind::Unseen) continue;
            const auto [begin, end] = index.equal_range(use.image->preparedPath().string());
            for (auto image = begin; image != end; ++image) {
                read[image->second] = true;
                if (whole || use.kind != prism::TextureUse::Kind::Mapped) input.images[image->second].whole = true;
                else plan.lookups.push_back({image->second, use.map, use.tiled, use.tileU, use.tileV});
            }
        }
        return found->second;
    };
    auto keepWhole = [&](uint32_t used) {
        for (PlanLookup const& lookup : input.materials[used].lookups) input.images[lookup.image].whole = true;
    };

    std::unordered_map<Geometry*, uint32_t> geometries;
    std::vector<size_t> primitives; // per geometry
    // Placements of equal geometry and binding share their materials.
    struct Table {
        uint32_t material = 0;
        std::vector<uint32_t> const* perPrimitive = nullptr;
    };
    std::map<std::tuple<Geometry*, Material*, void const*>, Table> tables;
    for (auto const& [id, geometry] : scene.placements()) {
        if (!geometry || scene.disabled_placements.contains(id)) continue;
        const bool curves = scene.curves(id);
        auto [known, added] = geometries.emplace(geometry, uint32_t(input.geometries.size()));
        if (added) {
            primitives.push_back(curves ? 1 : PrimitiveCount(geometry));
            input.geometries.push_back(curves ? PlanGeometry{} : MakeGeometry(geometry, primitives.back()));
        }
        const size_t count = primitives[known->second];
        if (count == 0) continue;
        auto const* binding = scene.binding(id);
        const auto key = std::tuple{geometry, binding ? binding->fallback : nullptr,
                                    binding ? binding->triangles.storage() : nullptr};
        auto table = tables.find(key);
        if (table == tables.end()) {
            std::vector<uint32_t> perPrimitive(count);
            Material* last = nullptr;
            for (size_t p = 0; p < count; ++p) {
                Material* placed = PlacedMaterial(scene, id, geometry, unsigned(p));
                perPrimitive[p] = p > 0 && placed == last ? perPrimitive[p - 1] : material(placed);
                last = placed;
            }
            Table made{perPrimitive.front(), nullptr};
            if (std::any_of(perPrimitive.begin(), perPrimitive.end(), [&](uint32_t m) { return m != made.material; })) {
                result.tables.push_back(std::make_unique<std::vector<uint32_t>>(std::move(perPrimitive)));
                made.perPrimitive = result.tables.back().get();
            }
            table = tables.emplace(key, made).first;
        }
        // Curves are not measured, nor what moves during the shutter.
        if (curves || (scene.motion && scene.motion->placements.contains(id))) {
            if (!table->second.perPrimitive) keepWhole(table->second.material);
            else for (uint32_t used : *table->second.perPrimitive) keepWhole(used);
            continue;
        }
        PlanInstance instance;
        instance.geometry = known->second;
        instance.material = table->second.material;
        instance.materials = table->second.perPrimitive ? table->second.perPrimitive->data() : nullptr;
        if (scene.instanced(id))
            if (RTCGeometry embree = rtcGetGeometry(scene.scene, unsigned(id)))
                rtcGetGeometryTransform(embree, 0.0f, RTC_FORMAT_FLOAT3X4_ROW_MAJOR, instance.toWorld.data());
        input.instances.push_back(instance);
    }
    for (size_t i = 0; i < images.size(); ++i)
        if (!read[i]) input.images[i].whole = true;
    return result;
}

} // namespace prism::device::gpu
