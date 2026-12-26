// The approximate preview's filter on Metal (src/device/metal/
// metal_preview_filter.mm), after shaders/gpu/approximate_filter.hlsl: one
// pixel per thread. Both shader paths compile this file. The SPIRV-Cross path
// (SPIR-V) binds each buffer at the index of its binding; the shader
// converter's reads them from a descriptor heap of the same order.

struct Params {
    uint width;
    uint height;
    uint mode;
    int step; // the pass's step (mode 4)
};

#ifdef __spirv__
[[vk::binding(0, 0)]] RWStructuredBuffer<float4> g_colour;   // the input colour, then the output, RGBA
[[vk::binding(1, 0)]] StructuredBuffer<float4> g_guides;     // the input guides
[[vk::binding(2, 0)]] RWStructuredBuffer<float4> g_prepared; // the filter's guides, two per pixel
[[vk::binding(3, 0)]] RWStructuredBuffer<float4> g_direct;   // the light being filtered
[[vk::binding(4, 0)]] StructuredBuffer<float4> g_source;
[[vk::binding(5, 0)]] RWStructuredBuffer<float4> g_target;
[[vk::binding(6, 0)]] RWStructuredBuffer<float> g_scale;     // the firefly factor
[[vk::binding(7, 0)]] ConstantBuffer<Params> g_params;
RWStructuredBuffer<float4> colourBuffer() { return g_colour; }
StructuredBuffer<float4> guidesBuffer() { return g_guides; }
RWStructuredBuffer<float4> preparedBuffer() { return g_prepared; }
RWStructuredBuffer<float4> directBuffer() { return g_direct; }
StructuredBuffer<float4> sourceBuffer() { return g_source; }
RWStructuredBuffer<float4> targetBuffer() { return g_target; }
RWStructuredBuffer<float> scaleBuffer() { return g_scale; }
Params filterParams() { return g_params; }
#else
RWStructuredBuffer<float4> colourBuffer() { return ResourceDescriptorHeap[0]; }
StructuredBuffer<float4> guidesBuffer() { return ResourceDescriptorHeap[1]; }
RWStructuredBuffer<float4> preparedBuffer() { return ResourceDescriptorHeap[2]; }
RWStructuredBuffer<float4> directBuffer() { return ResourceDescriptorHeap[3]; }
StructuredBuffer<float4> sourceBuffer() { return ResourceDescriptorHeap[4]; }
RWStructuredBuffer<float4> targetBuffer() { return ResourceDescriptorHeap[5]; }
RWStructuredBuffer<float> scaleBuffer() { return ResourceDescriptorHeap[6]; }
Params filterParams()
{
    StructuredBuffer<Params> params = ResourceDescriptorHeap[7];
    return params[0];
}
#endif

FilterGuide loadGuide(uint i)
{
    const float4 w0 = preparedBuffer()[2u * i];
    FilterGuide g;
    g.normal = w0.xyz;
    g.distance = w0.w;
    g.none = asuint(preparedBuffer()[2u * i + 1u].x);
    return g;
}

void storeGuide(uint i, FilterGuide g)
{
    preparedBuffer()[2u * i] = float4(g.normal, g.distance);
    preparedBuffer()[2u * i + 1u] = float4(asfloat(g.none), 0.0f, 0.0f, 0.0f);
}

float4 loadColour(uint i) { return colourBuffer()[i]; }
float4 loadInputGuide(uint i) { return guidesBuffer()[i]; }
float4 loadDirect(uint i) { return directBuffer()[i]; }
void storeDirect(uint i, float4 value) { directBuffer()[i] = value; }
float4 loadSource(uint i) { return sourceBuffer()[i]; }
void storeTarget(uint i, float4 value) { targetBuffer()[i] = value; }
float loadScale(uint i) { return scaleBuffer()[i]; }
void storeScale(uint i, float value) { scaleBuffer()[i] = value; }
void storeOutput(uint i, float4 value) { colourBuffer()[i] = value; }

// Signed zeros, infinities and NaNs are kept as on the host (SPIR-V
// SignedZeroInfNanPreserve, for DXC's optimizer).
#ifdef __spirv__
[[vk::ext_capability(4466)]]
#endif
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
#ifdef __spirv__
    vk::ext_execution_mode(4461, 32);
#endif
    const Params params = filterParams();
    filterStep(params.mode, id.x, uint2(params.width, params.height), params.step);
}
