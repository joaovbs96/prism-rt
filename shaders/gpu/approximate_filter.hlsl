// The approximate preview's filter (FilterApproximatePreview,
// src/session/preview.cpp) on a GPU: the same values bit for bit. Every
// result is `precise` (no contraction into fused multiply-adds), in the
// order the C++ evaluates it; divisions go through double precision, whose
// rounding to float is the correctly rounded float result (24-bit operands,
// a 53-bit format: the double never lands on a float rounding boundary), as
// the host's are, and square roots are corrected to the correctly rounded one
// (filterSqrt). The neighbourhood means are summed in double as on the host.
// Subnormal floats are flushed to zero by their bits (filterFlush), the
// inputs and every result, as the host does: a device's own handling of them
// (flushed or kept, as its driver chooses) then changes nothing. The device
// needs 64-bit floats.
//
// Entry points live with each device's resource bindings
// (shaders/gpu/vulkan/preview_filter.hlsl).

// The C++ float constants, by their bits (a literal's decimal rounding is the
// compiler's).
#define kFilterRed asfloat(0x3E59B3D0u)       // 0.2126f
#define kFilterGreen asfloat(0x3F371759u)     // 0.7152f
#define kFilterBlue asfloat(0x3D93DD98u)      // 0.0722f
#define kFilterLog2E asfloat(0x3FB8AA3Bu)     // 1.44269504f
#define kFilterExp5 asfloat(0x3AF61905u)      // 1.8775767e-3f
#define kFilterExp4 asfloat(0x3C134806u)      // 8.9893397e-3f
#define kFilterExp3 asfloat(0x3D64AA23u)      // 5.5826318e-2f
#define kFilterExp2 asfloat(0x3E75EAD4u)      // 2.4015361e-1f
#define kFilterExp1 asfloat(0x3F31727Bu)      // 6.9315308e-1f
#define kFilterExp0 asfloat(0x3F7FFFFFu)      // 9.9999994e-1f
#define kFilterTiny asfloat(0x358637BDu)      // 1e-6f
#define kFilterStopBias asfloat(0x38D1B717u)  // 1e-4f
#define kFilterFireflyBias asfloat(0x3A83126Fu) // 1e-3f
#define kFilterStepScale asfloat(0x3CA3D70Au) // 0.02f

// The filter's switches (ApproximateFilterOptions).
static const uint kFilterSplit = 1u;         // direct and indirect apart
static const uint kFilterFirefly = 2u;       // the firefly clamp
static const uint kFilterVertexGuides = 4u;  // guide vertices past mirrors and glass
static const uint kFilterPlane = 8u;         // the tangent-plane distance
static const uint kFilterPlacement = 16u;    // placements never mix
static const uint kFilterStops = 32u;        // this component's luminance stops

// A pixel's guide as the filter reads it (ApproximateFilterGuide).
struct FilterGuide {
    float3 normal;
    float distance;
    float inverseDistance;
    uint instance;
    uint none;
    float3 position;
    float3 primaryNormal;
    float primaryInverseDistance;
    uint primaryInstance;
    uint primaryNone;
};

// std::max(a, b) and std::clamp as the C++ library defines them (the first
// argument when neither is larger), which keeps the sign of a zero.
// A subnormal float as a zero of its sign (Flush in src/session/preview.cpp).
float filterFlush(float x)
{
    const uint bits = asuint(x);
    return (bits & 0x7F800000u) != 0u ? x : asfloat(bits & 0x80000000u);
}

float filterMax(float a, float b) { return a < b ? b : a; }
double filterMaxDouble(double a, double b) { return a < b ? b : a; }
float filterClamp(float v, float lo, float hi) { return v < lo ? lo : (hi < v ? hi : v); }

float filterDivide(float a, float b)
{
    precise double q = (double)a / (double)b;
    return filterFlush((float)q);
}

// The correctly rounded square root (HLSL has no double one): the device's
// float result, moved to the neighbour whose rounding interval holds x. The
// interval's ends (midpoints of neighbouring floats, 25 bits) square exactly in
// double, and never equal x (a float of 24 bits).
float filterSqrt(float x)
{
    if (!(x > 0.0f) || isinf(x)) return sqrt(x);
    float s = sqrt(x);
    const double target = (double)x;
    [unroll] for (int k = 0; k < 2; ++k) {
        const float up = asfloat(asuint(s) + 1u);
        precise double sum = (double)s + (double)up;
        precise double middle = sum * 0.5;
        precise double square = middle * middle;
        if (square < target) s = up;
    }
    [unroll] for (int j = 0; j < 2; ++j) {
        const float down = asfloat(asuint(s) - 1u);
        precise double sum = (double)s + (double)down;
        precise double middle = sum * 0.5;
        precise double square = middle * middle;
        if (square > target) s = down;
    }
    return s;
}

float filterLuminance(float3 c)
{
    precise float a = filterFlush(kFilterRed * c.x);
    precise float b = filterFlush(kFilterGreen * c.y);
    precise float d = filterFlush(kFilterBlue * c.z);
    precise float ab = filterFlush(a + b);
    precise float l = filterFlush(ab + d);
    return l;
}

// NegativeExp: exp(-x) for x >= 0 from 2^f and the exponent's bits.
float filterNegativeExp(float x)
{
    if (!(x < 80.0f)) return 0.0f;
    precise float y = filterFlush(-x * kFilterLog2E);
    int whole = (int)y;
    if ((float)whole > y) --whole;
    precise float f = filterFlush(y - (float)whole);
    precise float p = kFilterExp5;
    p = filterFlush(p * f);
    p = filterFlush(p + kFilterExp4);
    p = filterFlush(p * f);
    p = filterFlush(p + kFilterExp3);
    p = filterFlush(p * f);
    p = filterFlush(p + kFilterExp2);
    p = filterFlush(p * f);
    p = filterFlush(p + kFilterExp1);
    p = filterFlush(p * f);
    p = filterFlush(p + kFilterExp0);
    precise float r = filterFlush(p * asfloat(uint(whole + 127) << 23));
    return r;
}

float filterDot(float3 a, float3 b)
{
    precise float x = filterFlush(a.x * b.x);
    precise float y = filterFlush(a.y * b.y);
    precise float z = filterFlush(a.z * b.z);
    precise float xy = filterFlush(x + y);
    precise float d = filterFlush(xy + z);
    return d;
}

float filterCos8(float3 a, float3 b)
{
    const float c = filterMax(0.0f, filterDot(a, b));
    precise float c2 = filterFlush(c * c);
    precise float c4 = filterFlush(c2 * c2);
    precise float c8 = filterFlush(c4 * c4);
    return c8;
}

// PlaneDistance: |n . (q - p)|.
float filterPlaneDistance(float3 n, float3 p, float3 q)
{
    precise float3 d = q - p;
    return abs(filterDot(n, float3(filterFlush(d.x), filterFlush(d.y), filterFlush(d.z))));
}

// GuideTerm: the guides' factor of a tap's weight; adds to `exponent`.
float filterGuideTerm(FilterGuide gp, float step, FilterGuide gq, inout float exponent, uint flags)
{
    const bool vertexGuides = (flags & kFilterVertexGuides) != 0u;
    if (((flags & kFilterPlacement) != 0u || vertexGuides) && gp.instance != gq.instance) return 0.0f;
    if ((gp.none | gq.none) != 0u) return (gp.none & gq.none) != 0u ? 1.0f : 0.0f;
    precise float weight = filterCos8(gp.normal, gq.normal);
    if (!vertexGuides) {
        if ((flags & kFilterPlane) != 0u) {
            precise float a = filterFlush(filterPlaneDistance(gp.normal, gp.position, gq.position) * gp.inverseDistance);
            precise float b = filterFlush(a * step);
            precise float e = filterFlush(exponent + b);
            exponent = e;
        } else {
            precise float difference = abs(filterFlush(gp.distance - gq.distance));
            precise float denominator = filterFlush(filterDivide(filterMax(gp.distance, kFilterTiny), step) + kFilterTiny);
            precise float e = filterFlush(exponent + filterDivide(difference, denominator));
            exponent = e;
        }
        return weight;
    }
    {
        precise float a = filterFlush(abs(filterFlush(gp.distance - gq.distance)) * gp.inverseDistance);
        precise float b = filterFlush(a * step);
        precise float e = filterFlush(exponent + b);
        exponent = e;
    }
    if (gp.primaryInstance != gq.primaryInstance) return 0.0f;
    if ((gp.primaryNone | gq.primaryNone) != 0u) return (gp.primaryNone & gq.primaryNone) != 0u ? weight : 0.0f;
    {
        precise float a =
            filterFlush(filterPlaneDistance(gp.primaryNormal, gp.position, gq.position) * gp.primaryInverseDistance);
        precise float b = filterFlush(a * step);
        precise float e = filterFlush(exponent + b);
        exponent = e;
    }
    precise float w = filterFlush(weight * filterCos8(gp.primaryNormal, gq.primaryNormal));
    return w;
}

// A unit normal (PrepareFilterGuides): 1 when there is none.
uint filterUnit(float3 from, out float3 unit)
{
    const float3 n = float3(filterFlush(from.x), filterFlush(from.y), filterFlush(from.z));
    precise float length = filterDot(n, n);
    const bool none = !(length >= kFilterTiny);
    const float inverse = none ? 0.0f : filterDivide(1.0f, filterSqrt(length));
    precise float3 u = n * inverse;
    unit = float3(filterFlush(u.x), filterFlush(u.y), filterFlush(u.z));
    return none ? 1u : 0u;
}

// The B3 kernel's weights (kKernel).
float filterKernel(int i)
{
    return i == 0 || i == 4 ? 1.0f / 16.0f : (i == 2 ? 3.0f / 8.0f : 1.0f / 4.0f);
}
