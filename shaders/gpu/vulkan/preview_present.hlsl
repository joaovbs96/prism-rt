// Before and after the filter of an approximate preview that stays on the device
// (src/device/vulkan/vulkan_card_preview.cpp): buffers by device address, one pixel per thread.
//   0 gather: the traced colour and the primary hits (top row first) into the filter's colour and
//     guides and the kept depth and hits (bottom row first)
//   1 finish: the filtered colour magnified to the view between pixel centres and taken to the
//     output space, and the depth magnified in blocks, as the render buffers store them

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

bool finiteBits(float value) { return (asuint(value) & 0x7f800000u) != 0x7f800000u; }

void gather(uint i)
{
    const uint count = params.previewWidth * params.previewHeight;
    const uint s = (params.previewHeight - 1u - i / params.previewWidth) * params.previewWidth + i % params.previewWidth;
    float4 colour = loadPixel(params.traced, s);
    colour.a = clamp(colour.a, 0.0f, 1.0f);
    storePixel(params.colour, i, colour);

    const float4 position = loadPixel(params.hits, s);
    float3 normal = (float3)0.0f;
    float depth = 1.0f;
    uint2 hit = uint2(~0u, ~0u);
    if (position.w != 0.0f) {
        const float3 n = loadPixel(params.hits, count + s).xyz;
        if (finiteBits(n.x) && finiteBits(n.y) && finiteBits(n.z)) normal = n;
        hit = asuint(loadPixel(params.hits, 2u * count + s).zw);
        const float4 p = float4(position.xyz, 1.0f);
        const float z = dot(p, float4(params.values[0], params.values[1], params.values[2], params.values[3]));
        const float w = dot(p, float4(params.values[4], params.values[5], params.values[6], params.values[7]));
        if (abs(w) > 1e-12f) depth = params.values[8] + z / w;
    }
    // The host's preview has no distance in its guides either (PrimaryHit).
    storePixel(params.guides, i, float4(normal, 0.0f));
    vk::RawBufferStore<float>(params.kept + 16ull * count + 4ull * i, depth);
    vk::RawBufferStore<uint2>(params.kept + 20ull * count + 8ull * i, hit);
}

void finish(uint i)
{
    const uint count = params.previewWidth * params.previewHeight;
    const uint x = i % params.width, y = i / params.width;
    float4 v;
    if (params.previewWidth == params.width && params.previewHeight == params.height) {
        v = loadPixel(params.kept, i);
    } else {
        const float fx = clamp((float(x) + 0.5f) * float(params.previewWidth) / float(params.width) - 0.5f, 0.0f,
                               float(params.previewWidth - 1u));
        const float fy = clamp((float(y) + 0.5f) * float(params.previewHeight) / float(params.height) - 0.5f, 0.0f,
                               float(params.previewHeight - 1u));
        const uint x0 = uint(fx), y0 = uint(fy);
        const uint x1 = min(x0 + 1u, params.previewWidth - 1u), y1 = min(y0 + 1u, params.previewHeight - 1u);
        const float tx = fx - float(x0), ty = fy - float(y0);
        v = lerp(lerp(loadPixel(params.kept, y0 * params.previewWidth + x0),
                      loadPixel(params.kept, y0 * params.previewWidth + x1), tx),
                 lerp(loadPixel(params.kept, y1 * params.previewWidth + x0),
                      loadPixel(params.kept, y1 * params.previewWidth + x1), tx), ty);
    }
    if (params.mode & 2u)
        v.rgb = float3(params.values[0] * v.r + params.values[1] * v.g + params.values[2] * v.b,
                       params.values[3] * v.r + params.values[4] * v.g + params.values[5] * v.b,
                       params.values[6] * v.r + params.values[7] * v.g + params.values[8] * v.b);
    storePixel(params.target, i, v);

    const uint px = ((x + 1u) * params.previewWidth - 1u) / params.width;
    const uint py = ((y + 1u) * params.previewHeight - 1u) / params.height;
    const float depth =
        vk::RawBufferLoad<float>(params.kept + 16ull * count + 4ull * (py * params.previewWidth + px));
    vk::RawBufferStore<float>(params.target + 16ull * params.width * params.height + 4ull * i, depth);
}

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint i = id.x + id.y * params.rowThreads;
    if (params.mode & 1u) {
        if (i < params.width * params.height) finish(i);
    } else {
        if (i < params.previewWidth * params.previewHeight) gather(i);
    }
}
