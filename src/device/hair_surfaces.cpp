#include "device/hair_surfaces.h"

#include "device/emitter_triangles.h"
#include "renderer/logger.h"
#include "scene/scene_manager.h"

namespace prism::device {

void WarnHairOnSurfaces(SceneManager& scene)
{
    for (auto const& [id, geometry] : scene.placements()) {
        if (!geometry || geometry->type == RTC_GEOMETRY_TYPE_ROUND_LINEAR_CURVE ||
            scene.disabled_placements.contains(id))
            continue;
        bool hair = false;
        light_table_detail::ForEachPlacementMaterial(scene, id, geometry, [&](Material* material) {
            hair = hair || (material && material->hairBsdf());
        });
        if (!hair) continue;
        prism::logging::Current().warnOnce("hair", "hairOnSurface",
                                           "a material with a hair BSDF is bound to geometry other than curves; "
                                           "hair BSDFs scatter only on curves, so that surface renders black.");
        return;
    }
}

} // namespace prism::device
