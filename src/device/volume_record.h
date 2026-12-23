#pragma once

// The integrator's record of a placed volume (shaders/integrator/volumes.h),
// for every device.

#include "integrator/cpp/hlsl_math.h"
#include "integrator/volumes.h"
#include "scene/volume_grid.h"

namespace prism::device {

inline VolumeRecord MakeVolumeRecord(prism::volume::Placed const& placed)
{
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
    if (placed.table) r.majorantScale = 1.0f; // its majorant cells hold the extinction
    return r;
}

} // namespace prism::device
