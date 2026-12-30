// The density of aimed light paths (causticAimDensity, shaders/integrator/caustic.h)
// in a compute kernel: one value per query (caustic_aim_vulkan.cpp).

#define PRISM_FEATURE_CAUSTIC_PASS 1
#define PRISM_FEATURE_CAUSTIC_AIM 1
#include "integrator/caustic.h"

struct Query {
    float4 y;  // w: what the light emits (causticEmits)
    float4 n;  // w: the light's index
    float4 w;  // w: the first entry of the list of targets
};

struct Params {
    uint count;
};

[[vk::push_constant]] Params g_params;
[[vk::binding(0, 0)]] StructuredBuffer<float4> g_entries;
[[vk::binding(1, 0)]] StructuredBuffer<Query> g_queries;
[[vk::binding(2, 0)]] RWStructuredBuffer<float> g_values;

struct Backend {
    uint first;

    uint causticAimTargets() { return asuint(g_entries[first].x); }
    float4 causticAimEntry(uint i) { return g_entries[first + i]; }
};

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_params.count) return;
    const Query q = g_queries[id.x];
    Backend backend;
    backend.first = asuint(q.w.w);
    g_values[id.x] = causticAimDensity(backend, asuint(q.y.w), asuint(q.n.w), q.y.xyz, q.n.xyz, q.w.xyz);
}
