// Before and after the filter of an approximate preview that stays on the device, one pixel per
// thread. The platform's file (vulkan/ or metal/preview_present.hlsl) comes before this one: it
// declares `params` and the images' accesses below as macros, so that each platform's code is
// what a file of its own would give.
//   0 gather: the traced colour and the primary hits (top row first) into the filter's colour and
//     guides and the kept depth and hits (bottom row first)
//   1 finish: the filtered colour magnified to the view between pixel centres and taken to the
//     output space, and the depth magnified in blocks, as the render buffers store them
//   5 samples, with STORE_SAMPLE: the finish of CardSamples' pixels (src/device/card_picture.h), one
//     per thread, into memory that no host copies
//
// params: width, height, previewWidth, previewHeight; mode (bit 0: finish; bit 1: with the output
//   matrix; bit 2: samples); rowThreads (a row of the dispatch); values[10] (gather: the depth's z
//   and w rows, then its bias; finish: the output matrix)
// LOAD_TRACED(i)                 the traced colour, RGBA
// LOAD_HIT(i)                    three planes of float4 (gpu_store_primary_hit)
// STORE_COLOUR(i, v)             the filter's input
// STORE_GUIDE(i, v)              the filter's guides
// LOAD_KEPT(i)                   the filtered RGBA
// STORE_KEPT_DEPTH(count, i, v), LOAD_KEPT_DEPTH(count, i), STORE_KEPT_HIT(count, i, v)
//                                of a preview of `count` pixels; a hit is its placement and primitive
// STORE_PICTURE(i, v), STORE_PICTURE_DEPTH(i, v)  the view's
// STORE_SAMPLE(i, v), STORE_SAMPLE_DEPTH(i, v)    optional: the samples'

#ifdef STORE_SAMPLE
static const uint kSampleSide = 16u; // CardSamples::kSide
static uint g_sample = 0u;           // of this thread
// The pixel of the view that CardSamples::Place gives.
uint samplePixel(uint i)
{
    const uint x = (2u * (i % kSampleSide) + 1u) * params.width / (2u * kSampleSide);
    const uint y = (2u * (i / kSampleSide) + 1u) * params.height / (2u * kSampleSide);
    return y * params.width + x;
}
#endif

bool finiteBits(float value) { return (asuint(value) & 0x7f800000u) != 0x7f800000u; }

void gather(uint i)
{
    const uint count = params.previewWidth * params.previewHeight;
    const uint s = (params.previewHeight - 1u - i / params.previewWidth) * params.previewWidth + i % params.previewWidth;
    float4 colour = LOAD_TRACED(s);
    colour.a = clamp(colour.a, 0.0f, 1.0f);
    STORE_COLOUR(i, colour);

    const float4 position = LOAD_HIT(s);
    float3 normal = (float3)0.0f;
    float depth = 1.0f;
    uint2 hit = uint2(~0u, ~0u);
    if (position.w != 0.0f) {
        const float3 n = LOAD_HIT(count + s).xyz;
        if (finiteBits(n.x) && finiteBits(n.y) && finiteBits(n.z)) normal = n;
        hit = asuint(LOAD_HIT(2u * count + s).zw);
        const float4 p = float4(position.xyz, 1.0f);
        const float z = dot(p, float4(params.values[0], params.values[1], params.values[2], params.values[3]));
        const float w = dot(p, float4(params.values[4], params.values[5], params.values[6], params.values[7]));
        if (abs(w) > 1e-12f) depth = params.values[8] + z / w;
    }
    // The host's preview has no distance in its guides either (PrimaryHit).
    STORE_GUIDE(i, float4(normal, 0.0f));
    STORE_KEPT_DEPTH(count, i, depth);
    STORE_KEPT_HIT(count, i, hit);
}

void finish(uint i)
{
    const uint count = params.previewWidth * params.previewHeight;
    const uint x = i % params.width, y = i / params.width;
    float4 v;
    if (params.previewWidth == params.width && params.previewHeight == params.height) {
        v = LOAD_KEPT(i);
    } else {
        const float fx = clamp((float(x) + 0.5f) * float(params.previewWidth) / float(params.width) - 0.5f, 0.0f,
                               float(params.previewWidth - 1u));
        const float fy = clamp((float(y) + 0.5f) * float(params.previewHeight) / float(params.height) - 0.5f, 0.0f,
                               float(params.previewHeight - 1u));
        const uint x0 = uint(fx), y0 = uint(fy);
        const uint x1 = min(x0 + 1u, params.previewWidth - 1u), y1 = min(y0 + 1u, params.previewHeight - 1u);
        const float tx = fx - float(x0), ty = fy - float(y0);
        v = lerp(lerp(LOAD_KEPT(y0 * params.previewWidth + x0),
                      LOAD_KEPT(y0 * params.previewWidth + x1), tx),
                 lerp(LOAD_KEPT(y1 * params.previewWidth + x0),
                      LOAD_KEPT(y1 * params.previewWidth + x1), tx), ty);
    }
    if (params.mode & 2u)
        v.rgb = float3(params.values[0] * v.r + params.values[1] * v.g + params.values[2] * v.b,
                       params.values[3] * v.r + params.values[4] * v.g + params.values[5] * v.b,
                       params.values[6] * v.r + params.values[7] * v.g + params.values[8] * v.b);
#ifdef STORE_SAMPLE
    if (params.mode & 4u) STORE_SAMPLE(g_sample, v);
    else
#endif
    STORE_PICTURE(i, v);

    const uint px = ((x + 1u) * params.previewWidth - 1u) / params.width;
    const uint py = ((y + 1u) * params.previewHeight - 1u) / params.height;
    const float depth = LOAD_KEPT_DEPTH(count, py * params.previewWidth + px);
#ifdef STORE_SAMPLE
    if (params.mode & 4u) STORE_SAMPLE_DEPTH(g_sample, depth);
    else
#endif
    STORE_PICTURE_DEPTH(i, depth);
}

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint i = id.x + id.y * params.rowThreads;
    if (params.mode & 1u) {
#ifdef STORE_SAMPLE
        // One call of finish for both, so that the samples have the picture's own values.
        const bool samples = (params.mode & 4u) != 0u;
        g_sample = i;
        if (i < (samples ? kSampleSide * kSampleSide : params.width * params.height))
            finish(samples ? samplePixel(i) : i);
#else
        if (i < params.width * params.height) finish(i);
#endif
    } else {
        if (i < params.previewWidth * params.previewHeight) gather(i);
    }
}
