#pragma once

// The CPU backend's volumes (shaders/integrator/volumes.h): the integrator's
// records of the scene's volumes and each grid's words for PNanoVDB.
// Included by cpu_backend.h after the integrator, with PRISM_FEATURE_VOLUMES.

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
            Matrix4d const& m = placed.worldToIndex;
            VolumeRecord r;
            // index_j = sum_i p_i m[i][j] + m[3][j] (row vectors).
            r.toIndex0 = float4(float(m[0][0]), float(m[1][0]), float(m[2][0]), float(m[3][0]));
            r.toIndex1 = float4(float(m[0][1]), float(m[1][1]), float(m[2][1]), float(m[3][1]));
            r.toIndex2 = float4(float(m[0][2]), float(m[1][2]), float(m[2][2]), float(m[3][2]));
            r.boxMin = float3(grid.boxMin[0], grid.boxMin[1], grid.boxMin[2]);
            r.boxMax = float3(grid.boxMax[0], grid.boxMax[1], grid.boxMax[2]);
            r.sigmaA = float3(placed.sigmaA[0], placed.sigmaA[1], placed.sigmaA[2]);
            r.sigmaS = float3(placed.sigmaS[0], placed.sigmaS[1], placed.sigmaS[2]);
            r.g = placed.g;
            r.majorantScale = maxComponent(r.sigmaA + r.sigmaS);
            r.cellsX = grid.cells[0];
            r.cellsY = grid.cells[1];
            r.cellsZ = grid.cells[2];
            r.cellSize = float3(grid.cellSize[0], grid.cellSize[1], grid.cellSize[2]);
            r.tableSize = placed.table ? placed.table->intervals : 0u;
            r.tableScale = placed.table ? placed.table->scale : 0.0f;
            if (placed.table) r.majorantScale = 1.0f;
            volumes->records.push_back(r);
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
