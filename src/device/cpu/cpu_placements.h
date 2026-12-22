#pragma once

// The CPU device's per-placement facts, indexed by placement id (the Embree
// geometry or instance id): what the integrator asks of a hit (its geometry,
// material binding, link masks, emitter tables) in one array read instead of
// a hash lookup per question. Built with the scene state (CpuSceneState),
// which is rebuilt whenever the scene changes; it points into the scene and
// the light table and lives no longer than they do.

#include "device/light_table.h"
#include "scene/scene_manager.h"

#include <cstdint>
#include <utility>
#include <vector>

namespace prism::device {

struct CpuPlacement {
    Geometry* geometry = nullptr;                                // null: no such placement
    SceneManager::PlacementMaterialBinding const* binding = nullptr;
    bool sphere = false;    // analytic spheres (RTC_GEOMETRY_TYPE_SPHERE_POINT)
    bool triangle = false;  // RTC_GEOMETRY_TYPE_TRIANGLE
    bool curve = false;     // RTC_GEOMETRY_TYPE_ROUND_LINEAR_CURVE (CurveGeometry)
    bool instanced = false; // its geometry is in intersection_geometry
    std::pair<uint32_t, uint32_t> linkMasks{0u, 0u};             // placement_link_masks (absent: 0, 0)
    std::vector<float> const* varyingEmitter = nullptr;          // LightTable::varyingEmitters
    std::vector<uint32_t> const* sphereEmitters = nullptr;       // LightTable::sphereEmitters
    SceneManager::HitPlacement hit;                              // SceneManager::hitPlacement
};

class CpuPlacements {
public:
    // Placement ids above this are looked up in the scene's maps instead
    // (Embree ids are dense in practice; this bounds the table's size).
    static constexpr unsigned kMaxTableId = 1u << 24;

    static CpuPlacements Build(SceneManager const& scene, LightTable const* lights)
    {
        CpuPlacements t;
        unsigned top = 0;
        for (auto const& [id, geometry] : scene.geometry)
            if (id >= 0 && unsigned(id) < kMaxTableId) top = std::max(top, unsigned(id) + 1u);
        t.m_byId.resize(top);
        t.m_complete = true;
        for (auto const& [id, geometry] : scene.geometry) {
            if (id < 0 || unsigned(id) >= kMaxTableId) {
                t.m_complete = false;
                continue;
            }
            CpuPlacement& p = t.m_byId[unsigned(id)];
            p.geometry = geometry;
            p.sphere = geometry && geometry->type == RTC_GEOMETRY_TYPE_SPHERE_POINT;
            p.triangle = geometry && geometry->type == RTC_GEOMETRY_TYPE_TRIANGLE;
            p.curve = geometry && geometry->type == RTC_GEOMETRY_TYPE_ROUND_LINEAR_CURVE;
            p.instanced = scene.intersection_geometry.contains(id);
            if (geometry) p.hit = scene.hitPlacement(unsigned(id));
            if (auto b = scene.placement_materials.find(id); b != scene.placement_materials.end()) p.binding = &b->second;
            if (auto m = scene.placement_link_masks.find(id); m != scene.placement_link_masks.end())
                p.linkMasks = m->second;
            if (lights) {
                if (auto v = lights->varyingEmitters.find(id); v != lights->varyingEmitters.end())
                    p.varyingEmitter = &v->second;
                if (auto s = lights->sphereEmitters.find(id); s != lights->sphereEmitters.end())
                    p.sphereEmitters = &s->second;
            }
        }
        return t;
    }

    // The placement, or null when the table does not know it (then ask the scene).
    CpuPlacement const* find(unsigned id) const
    {
        return id < m_byId.size() && m_byId[id].geometry ? &m_byId[id] : nullptr;
    }
    // Whether an id the table does not hold is no placement at all.
    bool complete() const { return m_complete; }

    // SceneManager::getMaterial, through the table: the primitive's material
    // in the placement's binding, the binding's fallback, else the geometry's.
    static Material* MaterialOf(CpuPlacement const& p, unsigned primitive, unsigned instance)
    {
        if (p.binding) {
            if (Material* m = p.binding->triangles.at(size_t(primitive))) return m;
            if (p.binding->fallback) return p.binding->fallback;
        }
        return p.geometry->getMaterial(primitive, instance);
    }

private:
    std::vector<CpuPlacement> m_byId;
    bool m_complete = true;
};

} // namespace prism::device
