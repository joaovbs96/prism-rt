// Light paths from distant lights (sampleCausticSun, causticSunDensity and
// causticSunStart, shaders/integrator/caustic.h) in a compute kernel: what each
// gives for a query (caustic_sun_queries.h).

#define PRISM_FEATURE_CAUSTIC_PASS 1
#define PRISM_FEATURE_CAUSTIC_SUN 1
#include "integrator/caustic.h"

struct Query {
    float4 random;  // the point on the disc, the direction
    float4 x;       // a point of a line; w: the choice of the disc
    float4 w;       // its direction; w: the first entry of the list
    float4 p;       // a point of a line through the box; w: the light's index
    float4 d;       // its direction
};

struct Result {
    float4 p;       // the light path drawn; w: 1 valid, 2 delta (bits)
    float4 w;       // its direction; w: its density (0: delta)
    float4 weight;  // w: the density across the line through x along w
    float4 start;   // where the drawn line enters the box; w: 1 it does (bits)
    float4 enters;  // the same for the line through p along d
};

struct Params {
    uint count;
};

#ifdef PRISM_TEST_COUNT_BUFFER
[[vk::binding(4, 0)]] StructuredBuffer<Params> g_params;
uint queryCount() { return g_params[0].count; }
#else
[[vk::push_constant]] Params g_params;
uint queryCount() { return g_params.count; }
#endif
[[vk::binding(0, 0)]] StructuredBuffer<float4> g_entries;
[[vk::binding(1, 0)]] StructuredBuffer<LightRecord> g_lights;
[[vk::binding(2, 0)]] StructuredBuffer<Query> g_queries;
[[vk::binding(3, 0)]] RWStructuredBuffer<Result> g_results;

struct Backend {
    uint first;

    uint causticAimTargets() { return asuint(g_entries[first].x); }
    float4 causticAimEntry(uint i) { return g_entries[first + i]; }
    uint causticSunList() { return asuint(g_entries[first].w); }
};

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= queryCount()) return;
    const Query q = g_queries[id.x];
    const LightRecord light = g_lights[asuint(q.p.w)];
    Backend backend;
    backend.first = asuint(q.w.w);
    const CausticEmission e = sampleCausticSun(backend, light, q.random.xy, q.random.zw, q.x.w);
    Result r;
    r.p = float4(e.p, asfloat((e.valid ? 1u : 0u) | (e.delta ? 2u : 0u)));
    r.w = float4(e.w, e.delta ? 0.0f : e.density);
    r.weight = float4(e.weight, causticSunDensity(backend, light, q.x.xyz, q.w.xyz));
    const CausticSunStart drawn = causticSunStart(light, e.p, e.w);
    r.start = float4(drawn.origin, asfloat(drawn.valid ? 1u : 0u));
    const CausticSunStart enters = causticSunStart(light, q.p.xyz, q.d.xyz);
    r.enters = float4(enters.origin, asfloat(enters.valid ? 1u : 0u));
    g_results[id.x] = r;
}
