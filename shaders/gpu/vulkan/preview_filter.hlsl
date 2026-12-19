// The approximate preview's filter on Vulkan (src/device/vulkan/
// vulkan_preview_filter.cpp), after shaders/gpu/approximate_filter.hlsl:
// buffers by device address, one pixel per thread, in the host's layout
// (rows top-down as the session stores them). Each mode is one step of
// FilterApproximatePreview:
//   0 prepare: the input colour (RGBA) and guides (ApproximateGuidePixel,
//     16 words) into the direct light (and with kFilterSplit the rest) and
//     the filter's guides (FilterGuide, 16 words)
//   1 the firefly clamp's factor of each pixel, from its 8 neighbours
//   2 the factor applied to the direct light (and the rest)
//   3 the 3x3 luminance variance of `source` into w, rgb kept, to `target`
//   4 one a-trous pass from `source` to `target` at `step`
//   5 the filtered light (and the rest) added into the output colour, whose
//     coverage is the input's

struct Params {
    uint64_t colour;   // the input colour, RGBA float
    uint64_t guides;   // the input guides
    uint64_t prepared; // the filter's guides
    uint64_t direct;   // the direct light (or all of it)
    uint64_t indirect; // the rest
    uint64_t source;
    uint64_t target;
    uint64_t scale;    // the firefly factor, one float per pixel
    uint64_t output;   // the output colour, RGBA float
    uint width;
    uint height;
    uint mode;
    uint flags;        // kFilter*
    int step;          // the pass's step (mode 4)
    uint rowThreads;   // threads per row of the dispatch (rows past the device's group count limit)
};

[[vk::push_constant]] Params params;

float4 loadPixel(uint64_t base, uint i) { return vk::RawBufferLoad<float4>(base + 16ull * i); }
void storePixel(uint64_t base, uint i, float4 value) { vk::RawBufferStore<float4>(base + 16ull * i, value); }

FilterGuide loadGuide(uint i)
{
    const uint64_t a = params.prepared + 64ull * i;
    const float4 w0 = vk::RawBufferLoad<float4>(a);
    const float4 w1 = vk::RawBufferLoad<float4>(a + 16ull);
    const float4 w2 = vk::RawBufferLoad<float4>(a + 32ull);
    const float4 w3 = vk::RawBufferLoad<float4>(a + 48ull);
    FilterGuide g;
    g.normal = w0.xyz;
    g.distance = w0.w;
    g.inverseDistance = w1.x;
    g.instance = asuint(w1.y);
    g.none = asuint(w1.z);
    g.position = float3(w1.w, w2.x, w2.y);
    g.primaryNormal = float3(w2.z, w2.w, w3.x);
    g.primaryInverseDistance = w3.y;
    g.primaryInstance = asuint(w3.z);
    g.primaryNone = asuint(w3.w);
    return g;
}

void storeGuide(uint i, FilterGuide g)
{
    const uint64_t a = params.prepared + 64ull * i;
    vk::RawBufferStore<float4>(a, float4(g.normal, g.distance));
    vk::RawBufferStore<float4>(a + 16ull, float4(g.inverseDistance, asfloat(g.instance), asfloat(g.none), g.position.x));
    vk::RawBufferStore<float4>(a + 32ull, float4(g.position.yz, g.primaryNormal.xy));
    vk::RawBufferStore<float4>(a + 48ull,
                               float4(g.primaryNormal.z, g.primaryInverseDistance, asfloat(g.primaryInstance),
                                      asfloat(g.primaryNone)));
}

// The firefly clamp's luminance of a pixel: the direct light and the rest.
float fireflyLuminance(uint i)
{
    const bool split = (params.flags & kFilterSplit) != 0u;
    const float4 d = loadPixel(params.direct, i);
    const float4 r = split ? loadPixel(params.indirect, i) : (float4)0.0f;
    precise float3 v = d.xyz + (split ? r.xyz : (float3)0.0f);
    precise float l0 = filterFlush(0.0f + filterFlush(kFilterRed * filterFlush(v.x)));
    precise float l1 = filterFlush(l0 + filterFlush(kFilterGreen * filterFlush(v.y)));
    precise float l2 = filterFlush(l1 + filterFlush(kFilterBlue * filterFlush(v.z)));
    return l2;
}

void prepare(uint i)
{
    const bool split = (params.flags & kFilterSplit) != 0u;
    const float4 colour = loadPixel(params.colour, i);
    const uint64_t a = params.guides + 64ull * i;
    const float4 w0 = vk::RawBufferLoad<float4>(a);        // direct, distance
    const float4 w1 = vk::RawBufferLoad<float4>(a + 16ull); // normal, instance
    const float4 w2 = vk::RawBufferLoad<float4>(a + 32ull); // position, primary normal x
    const float4 w3 = vk::RawBufferLoad<float4>(a + 48ull); // primary normal yz, distance, instance
    float3 direct = (float3)0.0f, rest = (float3)0.0f;
    [unroll] for (uint c = 0u; c < 3u; ++c) {
        const float total = isfinite(colour[c]) ? filterMax(filterFlush(colour[c]), 0.0f) : 0.0f;
        if (!split) {
            direct[c] = total;
            continue;
        }
        const float d = isfinite(w0[c]) ? filterClamp(filterFlush(w0[c]), 0.0f, total) : total;
        direct[c] = d;
        precise float r = filterFlush(total - d);
        rest[c] = r;
    }
    storePixel(params.direct, i, float4(direct, 0.0f));
    if (split) storePixel(params.indirect, i, float4(rest, 0.0f));
    FilterGuide g;
    g.none = filterUnit(w1.xyz, g.normal);
    g.distance = filterFlush(w0.w);
    g.inverseDistance = filterDivide(1.0f, filterMax(g.distance, kFilterTiny));
    g.instance = asuint(w1.w);
    g.position = float3(filterFlush(w2.x), filterFlush(w2.y), filterFlush(w2.z));
    g.primaryNone = filterUnit(float3(w2.w, w3.x, w3.y), g.primaryNormal);
    g.primaryInverseDistance = filterDivide(1.0f, filterMax(filterFlush(w3.z), kFilterTiny));
    g.primaryInstance = asuint(w3.w);
    storeGuide(i, g);
}

void fireflyScale(uint i)
{
    const int w = int(params.width), h = int(params.height);
    const int x = int(i % params.width), y = int(i / params.width);
    precise double sum = 0.0;
    int n = 0;
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
            const int sx = x + dx, sy = y + dy;
            if ((dx == 0 && dy == 0) || sx < 0 || sy < 0 || sx >= w || sy >= h) continue;
            precise double s = sum + (double)fireflyLuminance(uint(sy * w + sx));
            sum = s;
            ++n;
        }
    const float l = fireflyLuminance(i);
    float limit = l;
    if (n > 0) {
        precise double mean = sum / (double)n;
        precise float scaled = filterFlush(8.0f * filterFlush((float)mean));
        precise float biased = filterFlush(scaled + kFilterFireflyBias);
        limit = biased;
    }
    const float factor = l > limit ? filterDivide(limit, l) : 1.0f;
    vk::RawBufferStore<float>(params.scale + 4ull * i, factor);
}

void fireflyApply(uint i)
{
    const float s = vk::RawBufferLoad<float>(params.scale + 4ull * i);
    const float4 d = loadPixel(params.direct, i);
    precise float3 scaled = d.xyz * s;
    storePixel(params.direct, i, float4(filterFlush(scaled.x), filterFlush(scaled.y), filterFlush(scaled.z), d.w));
    if ((params.flags & kFilterSplit) != 0u) {
        const float4 r = loadPixel(params.indirect, i);
        precise float3 rest = r.xyz * s;
        storePixel(params.indirect, i, float4(filterFlush(rest.x), filterFlush(rest.y), filterFlush(rest.z), r.w));
    }
}

void variance(uint i)
{
    const int w = int(params.width), h = int(params.height);
    const int x = int(i % params.width), y = int(i / params.width);
    precise double sum = 0.0, squares = 0.0;
    int n = 0;
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
            const int sx = x + dx, sy = y + dy;
            if (sx < 0 || sy < 0 || sx >= w || sy >= h) continue;
            const double l = (double)filterLuminance(loadPixel(params.source, uint(sy * w + sx)).xyz);
            precise double s = sum + l;
            precise double l2 = l * l;
            precise double q = squares + l2;
            sum = s;
            squares = q;
            ++n;
        }
    precise double mean = sum / (double)n;
    precise double meanSquare = squares / (double)n;
    precise double square = mean * mean;
    precise double v = meanSquare - square;
    const float4 c = loadPixel(params.source, i);
    storePixel(params.target, i, float4(c.xyz, filterFlush((float)filterMaxDouble(0.0, v))));
}

void atrousPass(uint i)
{
    const int w = int(params.width), h = int(params.height);
    const int x = int(i % params.width), y = int(i / params.width);
    const int step = params.step;
    const bool stops = (params.flags & kFilterStops) != 0u;
    const float stepScale = filterDivide(1.0f, kFilterStepScale * float(step));
    const float4 cp = loadPixel(params.source, i);
    const FilterGuide gp = loadGuide(i);
    const float lp = filterLuminance(cp.xyz);
    float stop = 0.0f;
    if (stops) {
        precise float sigma = filterFlush(4.0f * filterSqrt(cp.w));
        precise float biased = filterFlush(sigma + kFilterStopBias);
        stop = filterDivide(1.0f, biased);
    }
    precise float3 sum = (float3)0.0f;
    precise float varianceSum = 0.0f;
    precise float total = 0.0f;
    for (int j = -2; j <= 2; ++j) {
        const int sy = y + j * step;
        if (sy < 0 || sy >= h) continue;
        for (int k = -2; k <= 2; ++k) {
            const int sx = x + k * step;
            if (sx < 0 || sx >= w) continue;
            const uint q = uint(sy * w + sx);
            const float4 cq = loadPixel(params.source, q);
            float exponent = 0.0f;
            const float g = filterGuideTerm(gp, stepScale, loadGuide(q), exponent, params.flags);
            if (g <= 0.0f) continue;
            if (stops) {
                precise float e = filterFlush(exponent + filterFlush(abs(filterFlush(lp - filterLuminance(cq.xyz))) * stop));
                exponent = e;
            }
            precise float kernel = filterFlush(filterKernel(k + 2) * filterKernel(j + 2));
            precise float guided = filterFlush(kernel * g);
            precise float weight = filterFlush(guided * (exponent > 0.0f ? filterNegativeExp(exponent) : 1.0f));
            [unroll] for (uint c = 0u; c < 3u; ++c) {
                precise float product = filterFlush(weight * cq[c]);
                precise float s = filterFlush(sum[c] + product);
                sum[c] = s;
            }
            precise float squared = filterFlush(weight * weight);
            precise float vs = filterFlush(varianceSum + filterFlush(squared * cq.w));
            varianceSum = vs;
            precise float t = filterFlush(total + weight);
            total = t;
        }
    }
    if (!(total > 0.0f)) {
        storePixel(params.target, i, cp);
        return;
    }
    precise float totalSquare = filterFlush(total * total);
    storePixel(params.target, i,
               float4(filterDivide(sum.x, total), filterDivide(sum.y, total), filterDivide(sum.z, total),
                      filterDivide(varianceSum, totalSquare)));
}

void combine(uint i)
{
    const bool split = (params.flags & kFilterSplit) != 0u;
    const float4 d = loadPixel(params.direct, i);
    const float4 r = split ? loadPixel(params.indirect, i) : (float4)0.0f;
    const float4 colour = loadPixel(params.colour, i);
    precise float3 c = d.xyz + (split ? r.xyz : (float3)0.0f);
    storePixel(params.output, i, float4(filterFlush(c.x), filterFlush(c.y), filterFlush(c.z), colour.w));
}

// Signed zeros, infinities and NaNs are kept as on the host (SPIR-V
// SignedZeroInfNanPreserve).
[[vk::ext_capability(4466)]]
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    vk::ext_execution_mode(4461, 32);
    vk::ext_execution_mode(4461, 64);
    const uint i = id.x + id.y * params.rowThreads;
    if (i >= params.width * params.height) return;
    switch (params.mode) {
    case 0u: prepare(i); break;
    case 1u: fireflyScale(i); break;
    case 2u: fireflyApply(i); break;
    case 3u: variance(i); break;
    case 4u: atrousPass(i); break;
    default: combine(i); break;
    }
}
