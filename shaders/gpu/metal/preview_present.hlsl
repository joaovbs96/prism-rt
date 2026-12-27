// The previews kept on a Metal device (src/device/metal/metal_card_preview.mm), before
// shaders/gpu/preview_present.hlsl. The buffers are bound as those of
// preview_filter.hlsl.

struct PresentParams {
    uint width;
    uint height;
    uint previewWidth;
    uint previewHeight;
    uint mode;
    uint rowThreads;
    float values[10];
};

#ifdef __spirv__
[[vk::binding(0, 0)]] StructuredBuffer<float4> g_traced; // the traced colour
[[vk::binding(1, 0)]] StructuredBuffer<float4> g_hits; // the primary hits, three planes
[[vk::binding(2, 0)]] RWStructuredBuffer<float4> g_guides; // the filter's guides
[[vk::binding(3, 0)]] RWStructuredBuffer<float4> g_kept; // the filter's colour, in place
[[vk::binding(4, 0)]] RWStructuredBuffer<uint> g_keptValues; // the depth, then the hits of the kept preview
[[vk::binding(5, 0)]] RWStructuredBuffer<float4> g_picture; // the view's colour
[[vk::binding(6, 0)]] RWStructuredBuffer<float> g_pictureDepth; // the view's depth
[[vk::binding(7, 0)]] StructuredBuffer<PresentParams> g_params; // one
StructuredBuffer<float4> tracedBuffer() { return g_traced; }
StructuredBuffer<float4> hitsBuffer() { return g_hits; }
RWStructuredBuffer<float4> guidesBuffer() { return g_guides; }
RWStructuredBuffer<float4> keptBuffer() { return g_kept; }
RWStructuredBuffer<uint> keptValuesBuffer() { return g_keptValues; }
RWStructuredBuffer<float4> pictureBuffer() { return g_picture; }
RWStructuredBuffer<float> pictureDepthBuffer() { return g_pictureDepth; }
StructuredBuffer<PresentParams> paramsBuffer() { return g_params; }
#else
StructuredBuffer<float4> tracedBuffer() { return ResourceDescriptorHeap[0]; }
StructuredBuffer<float4> hitsBuffer() { return ResourceDescriptorHeap[1]; }
RWStructuredBuffer<float4> guidesBuffer() { return ResourceDescriptorHeap[2]; }
RWStructuredBuffer<float4> keptBuffer() { return ResourceDescriptorHeap[3]; }
RWStructuredBuffer<uint> keptValuesBuffer() { return ResourceDescriptorHeap[4]; }
RWStructuredBuffer<float4> pictureBuffer() { return ResourceDescriptorHeap[5]; }
RWStructuredBuffer<float> pictureDepthBuffer() { return ResourceDescriptorHeap[6]; }
StructuredBuffer<PresentParams> paramsBuffer() { return ResourceDescriptorHeap[7]; }
#endif

#define params (paramsBuffer()[0])
#define LOAD_TRACED(i) tracedBuffer()[i]
#define LOAD_HIT(i) hitsBuffer()[i]
#define STORE_COLOUR(i, v) keptBuffer()[i] = v
#define STORE_GUIDE(i, v) guidesBuffer()[i] = v
#define LOAD_KEPT(i) keptBuffer()[i]
#define STORE_KEPT_DEPTH(count, i, v) keptValuesBuffer()[i] = asuint(v)
#define LOAD_KEPT_DEPTH(count, i) asfloat(keptValuesBuffer()[i])
#define STORE_KEPT_HIT(count, i, v) storeKeptHit((count) + 2u * (i), v)
#define STORE_PICTURE(i, v) pictureBuffer()[i] = v
#define STORE_PICTURE_DEPTH(i, v) pictureDepthBuffer()[i] = v
#define STORE_SAMPLE(i, v) pictureBuffer()[i] = v // the samples' buffer is bound in the picture's place
#define STORE_SAMPLE_DEPTH(i, v) pictureDepthBuffer()[i] = v

void storeKeptHit(uint at, uint2 hit)
{
    keptValuesBuffer()[at] = hit.x;
    keptValuesBuffer()[at + 1u] = hit.y;
}
