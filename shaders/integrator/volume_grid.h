#pragma once

// Volume grids: NanoVDB float grids read through PNanoVDB.h (NanoVDB's C and
// HLSL port), so every device runs the same lookup code. Compiled as C++
// (after shaders/integrator/cpp/hlsl_math.h) and as HLSL; the include path
// holds NanoVDB's headers. A grid is the bytes of one NanoVDB grid, read as
// 32-bit words: a StructuredBuffer<uint> in HLSL, a pointer in C++ (made with
// pnanovdb_make_buf). C++ addresses with 64-bit offsets, HLSL with 32-bit
// ones (PNanoVDB's defaults: no 64-bit integers in the kernels).

#ifdef __HLSL_VERSION
#define PNANOVDB_HLSL
#else
#define PNANOVDB_C
#endif
#include "nanovdb/PNanoVDB.h"

// The value of a float grid at a voxel (the background outside its tree).
inline float volumeGridVoxel(pnanovdb_buf_t buf, PNANOVDB_INOUT(pnanovdb_readaccessor_t) acc, pnanovdb_coord_t ijk)
{
    const pnanovdb_address_t address =
        pnanovdb_readaccessor_get_value_address(PNANOVDB_GRID_TYPE_FLOAT, buf, acc, PNANOVDB_REF(ijk));
    return pnanovdb_read_float(buf, address);
}

// a + w (b - a): NanoVDB's TrilinearSampler (math/SampleFromVoxels.h).
inline float volumeGridLerp(float a, float b, float w) { return a + w * (b - a); }

// The trilinear value at an index-space position of the float grid at byte
// `gridOffset` of `buf` (a multiple of 32, NanoVDB's alignment): the voxel
// values sit at integer index coordinates. NanoVDB's TrilinearSampler
// (createSampler<1>) arithmetic.
inline float volumeGridSampleIndex(pnanovdb_buf_t buf, uint gridOffset, float3 index)
{
    pnanovdb_grid_handle_t grid;
    grid.address = pnanovdb_address_offset(pnanovdb_address_null(), gridOffset);
    const pnanovdb_root_handle_t root = pnanovdb_tree_get_root(buf, pnanovdb_grid_get_tree(buf, grid));
    pnanovdb_readaccessor_t acc;
    pnanovdb_readaccessor_init(PNANOVDB_REF(acc), root);

    const float fx = floor(index.x), fy = floor(index.y), fz = floor(index.z);
    const float u = index.x - fx, v = index.y - fy, w = index.z - fz;
    pnanovdb_coord_t ijk;
    ijk.x = int(fx);
    ijk.y = int(fy);
    ijk.z = int(fz);

    // v[i][j][k] at ijk + (i, j, k).
    float v000, v001, v010, v011, v100, v101, v110, v111;
    v000 = volumeGridVoxel(buf, PNANOVDB_REF(acc), ijk);
    ijk.z += 1;
    v001 = volumeGridVoxel(buf, PNANOVDB_REF(acc), ijk);
    ijk.y += 1;
    v011 = volumeGridVoxel(buf, PNANOVDB_REF(acc), ijk);
    ijk.z -= 1;
    v010 = volumeGridVoxel(buf, PNANOVDB_REF(acc), ijk);
    ijk.x += 1;
    ijk.y -= 1;
    v100 = volumeGridVoxel(buf, PNANOVDB_REF(acc), ijk);
    ijk.z += 1;
    v101 = volumeGridVoxel(buf, PNANOVDB_REF(acc), ijk);
    ijk.y += 1;
    v111 = volumeGridVoxel(buf, PNANOVDB_REF(acc), ijk);
    ijk.z -= 1;
    v110 = volumeGridVoxel(buf, PNANOVDB_REF(acc), ijk);

    return volumeGridLerp(volumeGridLerp(volumeGridLerp(v000, v001, w), volumeGridLerp(v010, v011, w), v),
                          volumeGridLerp(volumeGridLerp(v100, v101, w), volumeGridLerp(v110, v111, w), v), u);
}

// The trilinear value at a world-space position: the grid's own map (PNanoVDB's
// float map) to index space, then volumeGridSampleIndex.
inline float volumeGridSampleTrilinear(pnanovdb_buf_t buf, uint gridOffset, float3 position)
{
    pnanovdb_grid_handle_t grid;
    grid.address = pnanovdb_address_offset(pnanovdb_address_null(), gridOffset);
    pnanovdb_vec3_t world;
    world.x = position.x;
    world.y = position.y;
    world.z = position.z;
    const pnanovdb_vec3_t index = pnanovdb_grid_world_to_indexf(buf, grid, PNANOVDB_REF(world));
    return volumeGridSampleIndex(buf, gridOffset, float3(index.x, index.y, index.z));
}
