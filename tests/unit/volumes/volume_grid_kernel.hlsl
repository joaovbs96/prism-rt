// The shared volume grid lookup (shaders/integrator/volume_grid.h) in a
// compute kernel: one trilinear sample of the grid at byte `gridOffset` per
// point (volume_grid_vulkan.cpp).

#include "integrator/volume_grid.h"

struct Params {
    uint count;
    uint gridOffset;
};

[[vk::push_constant]] Params g_params;
[[vk::binding(0, 0)]] StructuredBuffer<uint> g_grids;
[[vk::binding(1, 0)]] StructuredBuffer<float4> g_points;
[[vk::binding(2, 0)]] RWStructuredBuffer<float> g_values;

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_params.count) return;
    const float4 p = g_points[id.x];
    g_values[id.x] = volumeGridSampleTrilinear(g_grids, g_params.gridOffset, float3(p.x, p.y, p.z));
}
