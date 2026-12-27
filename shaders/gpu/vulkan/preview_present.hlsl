// The previews kept on a Vulkan device (src/device/vulkan/vulkan_card_preview.cpp), before
// shaders/gpu/preview_present.hlsl: buffers by device address.

struct Params {
    uint64_t traced;  // the colour, RGBA float
    uint64_t hits;    // three planes of float4 (gpu_store_primary_hit)
    uint64_t colour;  // the filter's input
    uint64_t guides;  // the filter's guides, 4 words per pixel
    uint64_t kept;    // the filtered RGBA, then the depth, then the hits' placement and primitive
    uint64_t target;  // the picture: RGBA float, then the depth
    uint width;
    uint height;
    uint previewWidth;
    uint previewHeight;
    uint mode;        // bit 0: finish; bit 1: with the output matrix
    uint rowThreads;
    float values[10]; // gather: the depth's z and w rows, then its bias; finish: the output matrix
};

[[vk::push_constant]] Params params;

float4 loadPixel(uint64_t base, uint i) { return vk::RawBufferLoad<float4>(base + 16ull * i); }
void storePixel(uint64_t base, uint i, float4 value) { vk::RawBufferStore<float4>(base + 16ull * i, value); }

#define LOAD_TRACED(i) loadPixel(params.traced, i)
#define LOAD_HIT(i) loadPixel(params.hits, i)
#define STORE_COLOUR(i, v) storePixel(params.colour, i, v)
#define STORE_GUIDE(i, v) storePixel(params.guides, i, v)
#define LOAD_KEPT(i) loadPixel(params.kept, i)
#define STORE_KEPT_DEPTH(count, i, v) vk::RawBufferStore<float>(params.kept + 16ull * (count) + 4ull * (i), v)
#define LOAD_KEPT_DEPTH(count, i) vk::RawBufferLoad<float>(params.kept + 16ull * (count) + 4ull * (i))
#define STORE_KEPT_HIT(count, i, v) vk::RawBufferStore<uint2>(params.kept + 20ull * (count) + 8ull * (i), v)
#define STORE_PICTURE(i, v) storePixel(params.target, i, v)
#define STORE_PICTURE_DEPTH(i, v) \
    vk::RawBufferStore<float>(params.target + 16ull * params.width * params.height + 4ull * (i), v)
