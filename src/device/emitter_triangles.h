#pragma once

// Emissive triangles of a scene's placements for the light table
// (light_table.h): their records' vertices, and the hits the light samples of
// triangles of varying emission evaluate their materials at.

#include "scene/scene_manager.h"

#include <unordered_set>
#include <vector>

namespace prism::device::light_table_detail {

// The materials a placement can resolve to (SceneManager::getMaterial).
template <class F>
void ForEachPlacementMaterial(SceneManager& scene, int id, Geometry* geometry, F const& visit)
{
    if (auto binding = scene.placement_materials.find(id); binding != scene.placement_materials.end()) {
        if (binding->second.fallback) visit(binding->second.fallback);
        binding->second.triangles.forEach(visit);
    }
    if (auto* mesh = dynamic_cast<Mesh*>(geometry)) {
        if (mesh->material_override) visit(mesh->material_override);
        for (auto const& [index, material] : mesh->materials) visit(material);
    }
}

inline Material* PrimitiveMaterial(SceneManager& scene, int id, Geometry* geometry, unsigned primitive,
                                   bool instanced)
{
    if (auto binding = scene.placement_materials.find(id); binding != scene.placement_materials.end()) {
        if (Material* triangle = binding->second.triangles.at(size_t(primitive))) return triangle;
        if (binding->second.fallback) return binding->second.fallback;
    }
    try {
        return geometry->getMaterial(int(primitive), instanced ? unsigned(id) : RTC_INVALID_GEOMETRY_ID);
    } catch (std::exception const&) {
        return nullptr;
    }
}

// An emissive triangle of a placement: its world-space vertices in the
// light record's order (the second and third swapped on placements that flip
// orientation, so the record's normal is the front normal of the hits) and
// the geometric normal Embree reports for it (in the space of its vertex
// buffer, before the placement's transform).
struct EmitterTriangle {
    int placement = 0;
    unsigned primitive = 0;
    Material* material = nullptr;
    Float3 p[3];
    Float3 objectNormal;
    bool swapped = false;
    bool instanced = false;
};

// The hit of a ray from `origin` along `direction` (with `footprint`) that
// reaches the point of `triangle` with Embree barycentrics (u, v) at
// distance t: the hit SceneManager::prepareHit makes of that intersection.
// An empty footprint looks textures up at
// their finest level. `layer` and `time`: a blurring render's (its moving
// placements at that time).
inline RayHit EmitterHit(SceneManager& scene, EmitterTriangle const& triangle, float u, float v,
                         Float3 const& origin, Float3 const& direction, float t,
                         prism::RayFootprint const& footprint = {},
                         prism::motion::Layer const* layer = nullptr, float time = 0.0f)
{
    RTCRayHit query{};
    query.ray.org_x = origin.x();
    query.ray.org_y = origin.y();
    query.ray.org_z = origin.z();
    query.ray.dir_x = direction.x();
    query.ray.dir_y = direction.y();
    query.ray.dir_z = direction.z();
    query.ray.tnear = 0.0f;
    query.ray.tfar = t;
    query.ray.mask = unsigned(-1);
    query.hit.Ng_x = triangle.objectNormal.x();
    query.hit.Ng_y = triangle.objectNormal.y();
    query.hit.Ng_z = triangle.objectNormal.z();
    query.hit.u = u;
    query.hit.v = v;
    query.hit.primID = triangle.primitive;
    for (auto& id : query.hit.instID) id = RTC_INVALID_GEOMETRY_ID;
    if (triangle.instanced) {
        query.hit.geomID = 0u;
        query.hit.instID[0] = unsigned(triangle.placement);
    } else {
        query.hit.geomID = unsigned(triangle.placement);
    }
    prism::PathRay ray;
    ray.ray = query.ray;
    ray.footprint = footprint;
    if (layer) {
        ray.motion = layer;
        ray.ray.time = time;
        if (layer->find(triangle.placement)) {
            // A moving placement is an instance of the layer.
            query.hit.geomID = 0u;
            query.hit.instID[0] = unsigned(triangle.placement);
        }
    }
    return scene.prepareHit(query, ray);
}

inline Color3 NonNegative(Color3 const& c)
{
    return Color3(std::isfinite(c.x()) ? std::max(0.0f, c.x()) : 0.0f,
                  std::isfinite(c.y()) ? std::max(0.0f, c.y()) : 0.0f,
                  std::isfinite(c.z()) ? std::max(0.0f, c.z()) : 0.0f);
}

// The triangles of varying emission grouped by placement, then material.
struct VaryingEmitters {
    std::vector<EmitterTriangle> triangles;
    std::vector<size_t> groups;   // first triangle of each group; one more entry: the end
};

// False: more than `limit` triangles.
bool CollectVaryingEmitters(SceneManager& scene, size_t limit, VaryingEmitters* result,
                            std::unordered_set<int> const* excluded = nullptr);

// Whether a group's emission is nonzero at the centre of one of up to
// kEmissionProbeTriangles of its triangles, spread over it.
bool GroupEmits(SceneManager& scene, EmitterTriangle const* triangles, size_t count, size_t* evaluations);

} // namespace prism::device::light_table_detail
