#include "device/mnee_scene.h"

#include "device/emitter_triangles.h"
#include "device/light_table.h"
#include "scene/scene_manager.h"
#include "scene/volume_grid.h"

#include <algorithm>
#include <cmath>

namespace prism::device {

bool MneeLightsEligible(LightTable const& lights)
{
    for (LightRecord const& light : lights.records) {
        const uint32_t type = light.info.x;
        if (type != kLightSphere && type != kLightDisk && type != kLightRect && type != kLightTriangle) continue;
        if ((light.info.y & kLightTextured) != 0u || (light.info.w != 0u && light.info.w != ~0u)) continue;
        if ((light.info.y & kLightVaryingEmission) != 0u && (light.info.y & kLightDiffuseEmission) == 0u) continue;
        return true;
    }
    return false;
}

bool MneeSceneHasGlass(SceneManager const& scene)
{
    auto glass = [](Material const* material) { return material && material->smoothGlassIor() > 0.0f; };
    for (auto const& [id, geometry] : scene.placements()) {
        auto const* binding = scene.binding(id);
        if (!binding || scene.disabled_placements.contains(id)) continue;
        if (glass(binding->fallback)) return true;
        for (size_t i = 0; i < binding->triangles.size(); ++i)
            if (glass(binding->triangles.at(i))) return true;
    }
    return false;
}

bool MneeSceneEnabled(SceneManager const& scene, LightTable const* lights)
{
    if (scene.mneeMode == prism::MneeMode::Off || scene.lightLinking || !lights) return false;
    // Its glass chains are solved without the volumes' transmittance.
    if (prism::volume::HasVolumes(scene.volumes)) return false;
    return MneeLightsEligible(*lights) && MneeSceneHasGlass(scene);
}

MneeGlassBounds MneeGlassBoxes(SceneManager& scene)
{
    using light_table_detail::ForEachPlacementMaterial;
    MneeGlassBounds bounds;
    for (auto const& [id, geometry] : scene.placements()) {
        if (!geometry || scene.disabled_placements.contains(id)) continue;
        bool glass = false;
        ForEachPlacementMaterial(scene, id, geometry, [&](Material* material) {
            if (material && material->smoothGlassIor() > 0.0f) glass = true;
        });
        if (!glass) continue;
        // Other geometry has no MNEE frame (CpuBackend::surfaceFrame), so a
        // path through it fails whatever the segment meets.
        if (geometry->type != RTC_GEOMETRY_TYPE_TRIANGLE) continue;
        auto* mesh = dynamic_cast<Mesh*>(geometry);
        if (!mesh || bounds.boxes.size() >= MneeGlassBounds::kMaxBoxes) return {};
        std::array<float, 12> transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        if (scene.instanced(id) && scene.scene)
            if (RTCGeometry embree = rtcGetGeometry(scene.scene, unsigned(id)))
                rtcGetGeometryTransform(embree, 0.0f, RTC_FORMAT_FLOAT3X4_ROW_MAJOR, transform.data());
        float const* vertices = geometry->geom ? static_cast<float const*>(
            rtcGetGeometryBufferData(geometry->geom, RTC_BUFFER_TYPE_VERTEX, 0)) : nullptr;
        std::array<float, 6> box{INFINITY, INFINITY, INFINITY, -INFINITY, -INFINITY, -INFINITY};
        float reach = 0.0f;
        for (unsigned index : mesh->indices) {
            float v[3];
            if (vertices) {
                v[0] = vertices[3 * size_t(index)];
                v[1] = vertices[3 * size_t(index) + 1];
                v[2] = vertices[3 * size_t(index) + 2];
            } else {
                v[0] = mesh->vertices[index].x();
                v[1] = mesh->vertices[index].y();
                v[2] = mesh->vertices[index].z();
            }
            for (int a = 0; a < 3; ++a) {
                const float w = transform[4 * a] * v[0] + transform[4 * a + 1] * v[1] + transform[4 * a + 2] * v[2] +
                    transform[4 * a + 3];
                box[a] = std::min(box[a], w);
                box[3 + a] = std::max(box[3 + a], w);
                reach = std::max(reach, std::abs(w));
            }
        }
        if (!(reach < INFINITY)) return {};
        if (!(box[0] <= box[3])) continue; // no triangles
        // Embree's hits lie on their triangles up to the rounding of the
        // vertices and of the transform: pad by much more than that.
        const float pad = 1e-4f * reach + 1e-6f;
        for (int a = 0; a < 3; ++a) {
            box[a] -= pad;
            box[3 + a] += pad;
        }
        bounds.boxes.push_back(box);
    }
    bounds.complete = true;
    return bounds;
}

} // namespace prism::device
