// The approximate preview's filter on Vulkan (src/device/vulkan/
// vulkan_preview_filter.cpp), after shaders/gpu/approximate_filter.hlsl:
// buffers by device address, one pixel per thread.

struct Params {
    uint64_t colour;   // the input colour, RGBA float
    uint64_t guides;   // the input guides
    uint64_t prepared; // the filter's guides
    uint64_t direct;   // the light being filtered
    uint64_t source;
    uint64_t target;
    uint64_t scale;    // the firefly factor, one float per pixel
    uint64_t output;   // the output colour, RGBA float
    uint width;
    uint height;
    uint mode;
    int step;          // the pass's step (mode 4)
    uint rowThreads;   // threads per row of the dispatch (rows past the device's group count limit)
};

[[vk::push_constant]] Params params;

float4 loadPixel(uint64_t base, uint i) { return vk::RawBufferLoad<float4>(base + 16ull * i); }
void storePixel(uint64_t base, uint i, float4 value) { vk::RawBufferStore<float4>(base + 16ull * i, value); }

FilterGuide loadGuide(uint i)
{
    const uint64_t a = params.prepared + 32ull * i;
    const float4 w0 = vk::RawBufferLoad<float4>(a);
    const float4 w1 = vk::RawBufferLoad<float4>(a + 16ull);
    FilterGuide g;
    g.normal = w0.xyz;
    g.distance = w0.w;
    g.none = asuint(w1.x);
    return g;
}

void storeGuide(uint i, FilterGuide g)
{
    const uint64_t a = params.prepared + 32ull * i;
    vk::RawBufferStore<float4>(a, float4(g.normal, g.distance));
    vk::RawBufferStore<float4>(a + 16ull, float4(asfloat(g.none), 0.0f, 0.0f, 0.0f));
}

float4 loadColour(uint i) { return loadPixel(params.colour, i); }
float4 loadInputGuide(uint i) { return loadPixel(params.guides, i); }
float4 loadDirect(uint i) { return loadPixel(params.direct, i); }
void storeDirect(uint i, float4 value) { storePixel(params.direct, i, value); }
float4 loadSource(uint i) { return loadPixel(params.source, i); }
void storeTarget(uint i, float4 value) { storePixel(params.target, i, value); }
float loadScale(uint i) { return vk::RawBufferLoad<float>(params.scale + 4ull * i); }
void storeScale(uint i, float value) { vk::RawBufferStore<float>(params.scale + 4ull * i, value); }
void storeOutput(uint i, float4 value) { storePixel(params.output, i, value); }

// Signed zeros, infinities and NaNs are kept as on the host (SPIR-V
// SignedZeroInfNanPreserve).
[[vk::ext_capability(4466)]]
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    vk::ext_execution_mode(4461, 32);
    filterStep(params.mode, id.x + id.y * params.rowThreads, uint2(params.width, params.height), params.step);
}
