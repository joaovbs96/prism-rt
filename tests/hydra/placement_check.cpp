#include "integration_fixture.h"
#include "hydra/scene_bridge_impl.h"

namespace prism::hydra::test {

size_t PlacementCheck::Misplaced(SceneBridge const& bridge)
{
    std::lock_guard lock(bridge._impl->mutex);
    if (!bridge._impl->snapshot || !bridge._impl->snapshot->scene) return 0;
    Snapshot const& snapshot = *bridge._impl->snapshot;
    size_t misplaced = 0;
    for (auto const& [id, geometry] : snapshot.scene->placements()) {
        Geometry const* owned = nullptr;
        for (Snapshot::SphereBatch const& batch : snapshot.sphereBatches)
            if (batch.geometry && int(batch.geomId) == id) owned = batch.geometry.get();
        auto const prim = snapshot.geomToPrimId.find(unsigned(id));
        if (!owned && prim != snapshot.geomToPrimId.end() && prim->second >= 0) {
            auto const prototype = snapshot.prototypes.find(snapshot.primPaths.at(size_t(prim->second)));
            if (prototype != snapshot.prototypes.end()) owned = prototype->second.storage->geometry.get();
        }
        misplaced += !owned || owned != geometry;
    }
    return misplaced;
}

uint64_t PlacementCheck::SceneState(SceneBridge const& bridge)
{
    std::lock_guard lock(bridge._impl->mutex);
    return bridge._impl->snapshot && bridge._impl->snapshot->scene ? bridge._impl->snapshot->scene->state : 0;
}

} // namespace prism::hydra::test
