// The approximate preview's filter (FilterApproximatePreview,
// src/session/preview.cpp) on a GPU: the same values bit for bit. Every
// result is `precise` (no contraction into fused multiply-adds), in the
// order the C++ evaluates it; divisions and square roots, which a device may
// round otherwise, are corrected to the correctly rounded result, as the
// host's are (filterDivide, filterSqrt). No 64-bit floats: some devices lack
// them. Subnormal floats are flushed to zero by their bits (filterFlush), the
// inputs and every result, as the host does: a device's own handling of them
// (flushed or kept, as its driver chooses) then changes nothing.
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

// A pixel's guide as the filter reads it (ApproximateFilterGuide).
struct FilterGuide {
    float3 normal;
    float distance;
    uint none;
};

// std::max(a, b) as the C++ library defines it (the first argument when
// neither is larger), which keeps the sign of a zero.
// A subnormal float as a zero of its sign (Flush in src/session/preview.cpp).
float filterFlush(float x)
{
    const uint bits = asuint(x);
    return (bits & 0x7F800000u) != 0u ? x : asfloat(bits & 0x80000000u);
}

float filterMax(float a, float b) { return a < b ? b : a; }

// The 24-bit significand and the exponent's bits of a normal float.
uint filterSignificand(float x) { return (asuint(x) & 0x007FFFFFu) | 0x00800000u; }
int filterExponent(float x) { return int((asuint(x) >> 23) & 0xFFu); }

// The correctly rounded a / b (a >= 0, b > 0): the device's quotient, up to
// 2.5 units in the last place off in Vulkan, moved by the remainder a - q b.
// That is small, so its low 32 bits are all of it.
float filterDivide(float a, float b)
{
    precise float quotient = a / b;
    float q = filterFlush(quotient);
    if (!(q > 0.0f) || isinf(q)) return q;
    const uint divisor = filterSignificand(b);
    [unroll] for (int k = 0; k < 3; ++k) {
        const uint s = filterSignificand(q);
        const int shift = filterExponent(a) - filterExponent(b) - filterExponent(q) + 150;
        const int remainder = int((filterSignificand(a) << uint(shift)) - s * divisor);
        // Below a power of two the next float is half as far.
        if (2 * remainder > int(divisor)) q = asfloat(asuint(q) + 1u);
        else if ((s == 0x00800000u ? 4 : 2) * remainder < -int(divisor)) q = asfloat(asuint(q) - 1u);
    }
    return filterFlush(q);
}

// The correctly rounded square root, from the device's (up to 4.5 units off
// in Vulkan) and the remainder x - s s as above. x never lies on the midpoint
// of two floats: its square needs more bits.
float filterSqrt(float x)
{
    precise float root = sqrt(x);
    float s = root;
    if (!(s > 0.0f) || isinf(s)) return s;
    [unroll] for (int k = 0; k < 5; ++k) {
        const uint m = filterSignificand(s);
        const int shift = filterExponent(x) - 2 * filterExponent(s) + 150;
        const int remainder = int((filterSignificand(x) << uint(shift)) - m * m);
        if (remainder > int(m)) s = asfloat(asuint(s) + 1u);
        else if ((m == 0x00800000u ? 2 : 1) * remainder <= -int(m)) s = asfloat(asuint(s) - 1u);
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

// GuideTerm: the guides' factor of a tap's weight; adds to `exponent`.
float filterGuideTerm(FilterGuide gp, float step, FilterGuide gq, inout float exponent)
{
    if ((gp.none | gq.none) != 0u) return (gp.none & gq.none) != 0u ? 1.0f : 0.0f;
    precise float weight = filterCos8(gp.normal, gq.normal);
    precise float difference = abs(filterFlush(gp.distance - gq.distance));
    precise float denominator = filterFlush(filterDivide(filterMax(gp.distance, kFilterTiny), step) + kFilterTiny);
    precise float e = filterFlush(exponent + filterDivide(difference, denominator));
    exponent = e;
    return weight;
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
