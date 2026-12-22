#pragma once

// The CPU backend's volumes (shaders/integrator/volumes.h): the integrator's
// records of the scene's volumes and each grid's words for PNanoVDB.
// Included by cpu_backend.h after the integrator, with PRISM_FEATURE_VOLUMES.

#include "device/volume_record.h"
#include "scene/volume_grid.h"

#include <memory>
#include <vector>

namespace prism::device {

struct CpuVolumes {
    std::shared_ptr<const prism::volume::VolumeSet> set;
    std::vector<VolumeRecord> records;  // the volumes', then the emission's
    uint volumeCount = 0;
    std::vector<pnanovdb_buf_t> buffers;
    std::vector<float const*> majorants;
    std::vector<float const*> tables;  // null: none

    static std::shared_ptr<const CpuVolumes> Build(std::shared_ptr<const prism::volume::VolumeSet> set)
    {
        auto volumes = std::make_shared<CpuVolumes>();
        std::vector<prism::volume::Placed const*> ordered;
        for (const bool emission : {false, true}) {
            for (prism::volume::Placed const& placed : set->volumes)
                if (placed.emission == emission) ordered.push_back(&placed);
            if (!emission) volumes->volumeCount = uint(ordered.size());
        }
        for (prism::volume::Placed const* entry : ordered) {
            prism::volume::Placed const& placed = *entry;
            prism::volume::Grid const& grid = *placed.grid;
            volumes->records.push_back(MakeVolumeRecord(placed));
            volumes->buffers.push_back(
                pnanovdb_make_buf(const_cast<uint32_t*>(grid.words.data()), uint64_t(grid.words.size())));
            volumes->majorants.push_back(placed.table ? placed.table->majorant.data() : grid.majorant.data());
            volumes->tables.push_back(placed.table ? placed.table->values.data() : nullptr);
        }
        volumes->set = std::move(set);
        return volumes;
    }
};

} // namespace prism::device
