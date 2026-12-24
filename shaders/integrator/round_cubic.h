// A round cubic curve segment, intersected with roving capsules (shared by C++
// and HLSL): spheres of varying radius swept along a cubic Bezier curve.
// Alexander Reshetov and David Hart, "Modeling Hair Strands with Roving
// Capsules", SIGGRAPH 2024, https://doi.org/10.1145/3641519.3657450; ported from
// https://github.com/areshetov/shadertoy_demo_of_rocaps (CC0 1.0). Changed: a
// capsule only finds where the swept spheres are solved for; ray intervals,
// exits, rays from inside, joints and unnormalised directions.

#pragma once

#ifndef PRISM_LOOP
#define PRISM_LOOP [loop]
#endif

// Control points with radii.
struct RoundCubic {
    float4 c0;
    float4 c1;
    float4 c2;
    float4 c3;
};

struct RoundCubicHit {
    float t;    // negative: no hit
    float u;    // along the segment, 0 to 1
    float3 ng;  // outward geometric normal (not normalised)
};

// roundCubicIntersect's `ends`: another segment joins at u = 0, at u = 1.
static const uint kRoundCubicBefore = 1u;
static const uint kRoundCubicAfter = 2u;
// The most steps from the capsule to the curve's own spheres; two or three are usual.
static const uint kRoundCubicSolves = 12u;

// The segment in the ray's frame, z along the ray, as a polynomial of u.
struct RoundCubicPolynomial {
    float4 a0;
    float4 a1;
    float4 a2;
    float4 a3;
};

float3 roundCubicXyz(float4 v) { return float3(v.x, v.y, v.z); }
float4 roundCubicScale(float s, float4 v) { return float4(s * v.x, s * v.y, s * v.z, s * v.w); }

float4 roundCubicPosition(RoundCubicPolynomial p, float u)
{
    return p.a0 + roundCubicScale(u, p.a1 + roundCubicScale(u, p.a2 + roundCubicScale(u, p.a3)));
}
float4 roundCubicVelocity(RoundCubicPolynomial p, float u)
{
    return p.a1 + roundCubicScale(u, roundCubicScale(2.0f, p.a2) + roundCubicScale(3.0f * u, p.a3));
}
float4 roundCubicAcceleration(RoundCubicPolynomial p, float u)
{
    return roundCubicScale(2.0f, p.a2) + roundCubicScale(6.0f * u, p.a3);
}

RoundCubicPolynomial roundCubicPolynomial(float4 first, float4 d0, float4 d1, float4 d2)
{
    RoundCubicPolynomial p;
    p.a0 = first;
    p.a1 = roundCubicScale(3.0f, d0);
    p.a2 = roundCubicScale(3.0f, d1 - d0);
    p.a3 = (d2 - d1) - (d1 - d0);
    return p;
}

// The axis and radius at u, and their derivative.
float4 roundCubicPoint(RoundCubic c, float u)
{
    return roundCubicPosition(roundCubicPolynomial(c.c0, c.c1 - c.c0, c.c2 - c.c1, c.c3 - c.c2), u);
}
float4 roundCubicDerivative(RoundCubic c, float u)
{
    return roundCubicVelocity(roundCubicPolynomial(c.c0, c.c1 - c.c0, c.c2 - c.c1, c.c3 - c.c2), u);
}

float4 roundCubicToFrame(float4 v, float3 x, float3 y, float3 z)
{
    const float3 p = roundCubicXyz(v);
    return float4(dot(p, x), dot(p, y), dot(p, z), v.w);
}

// Where the ray enters (side -1) or leaves (side 1) the capsule a, b, as the
// fraction between its ends; a near miss gives the closest approach.
float roundCubicCapsule(float4 a, float4 b, float side)
{
    const float ax = b.x - a.x, ay = b.y - a.y, az = b.z - a.z, dr = b.w - a.w;
    const float aa = ax * ax + ay * ay;
    const float au = dr * dr - aa;
    const float e = aa + az * az - dr * dr;
    // One end's disc holds the other's: the ray meets that end's sphere first.
    if (!(au < 0.0f) || !(e > 0.0f)) return e > 0.0f ? (side * az < 0.0f ? 0.0f : 1.0f) : (dr > 0.0f ? 1.0f : 0.0f);
    const float aq = ax * a.x + ay * a.y;
    const float across = ax * a.y - ay * a.x;
    const float qq = a.x * a.x + a.y * a.y;
    const float disc = (a.w * a.w * aa + dr * (dr * qq - 2.0f * a.w * aq) - across * across) / e;
    return clamp((aq - a.w * dr - side * az * sqrt(max(disc, 0.0f))) / au, 0.0f, 1.0f);
}

// From the sphere q of the curve (derivatives v, w), the step to the sphere the
// ray enters (side -1) or leaves (side 1) first: exact for a straight cone,
// scaled by the curvature; without a hit, to the closest approach.
float roundCubicStep(float4 q, float4 v, float4 w, float side)
{
    const float aa = v.x * v.x + v.y * v.y;
    const float dr = v.w;
    const float au = dr * dr - aa;
    const float e = aa + v.z * v.z - dr * dr;
    const float aq = v.x * q.x + v.y * q.y;
    const float f = aq - q.w * dr;
    const float bend = q.x * w.x + q.y * w.y - q.w * w.w;
    // One sphere holds the next: towards the larger.
    if (!(e > 0.0f)) return dr > 0.0f ? 1.0f : -1.0f;
    // Within the cone's angle the ray meets the side once, or only an end.
    if (!(au < 0.0f) && !(side * v.z * dr < 0.0f)) return side * v.z > 0.0f ? 1.0f : -1.0f;
    const float across = v.x * q.y - v.y * q.x;
    const float disc = q.w * q.w * aa + dr * (dr * (q.x * q.x + q.y * q.y) - 2.0f * q.w * aq) - across * across;
    if (!(disc > 0.0f) && au < 0.0f) return f / min(au - bend, 0.1f * au);
    const float inside = q.w * q.w - q.x * q.x - q.y * q.y;
    const float root = -side * sqrt(max(inside, 0.0f));
    const float g = side * v.z * sqrt(max(disc, 0.0f) / e);
    // The root in the form without cancellation.
    float s = 0.0f;
    if (f * g < 0.0f) s = (f - g) / au;
    else if (f + g != 0.0f) s = -(f * f - v.z * v.z * inside) / (e * (f + g));
    return s * (e / max(e + bend + root * w.z, 0.1f * e));
}

// Whether the ray comes within the larger radius of the chord a, b. The part of
// a segment between two of CubicCurves::guards lies in that capsule.
bool roundCubicNear(float3 origin, float3 direction, float4 a, float4 b, float tnear, float tfar)
{
    const float dd = dot(direction, direction);
    if (!(dd > 0.0f)) return false;
    // The chord seen along the ray: its start, its direction, and both along the ray.
    const float3 start = roundCubicXyz(a) - origin;
    const float3 chord = roundCubicXyz(b - a);
    const float t0 = dot(start, direction) / dd, t1 = dot(chord, direction) / dd;
    const float3 p = start - t0 * direction;
    const float3 q = chord - t1 * direction;
    const float qq = dot(q, q);
    const float s = qq > 0.0f ? clamp(-dot(p, q) / qq, 0.0f, 1.0f) : 0.0f;
    const float3 m = p + s * q;
    // With the rounding of an origin far away.
    const float l = sqrt(dd);
    const float reach = max(a.w, b.w) + 1.0e-6f * l * abs(t0);
    return dot(m, m) < reach * reach && (max(t0, t0 + t1) - tnear) * l > -reach &&
        (min(t0, t0 + t1) - tfar) * l < reach;
}

// Whether the segment's whole tube lies on one side of the ray.
bool roundCubicSeparated(float4 q0, float4 q1, float4 q2, float4 q3)
{
    float nx = q3.y - q0.y, ny = q0.x - q3.x;
    const float l = sqrt(nx * nx + ny * ny);
    if (!(l > 0.0f)) return false;
    const float s = nx * (q0.x + q1.x + q2.x + q3.x) + ny * (q0.y + q1.y + q2.y + q3.y) < 0.0f ? -1.0f / l : 1.0f / l;
    nx *= s;
    ny *= s;
    return nx * q0.x + ny * q0.y > q0.w && nx * q1.x + ny * q1.y > q1.w && nx * q2.x + ny * q2.y > q2.w &&
        nx * q3.x + ny * q3.y > q3.w;
}

// The part [begin, end] of a segment against a ray: the hit on the capsule
// between its ends moves to the curve's own spheres.
// `before`, `after`: the joining segments' directions at the joints, null
// where the curve is smooth. `exits`: report where the ray leaves the tube;
// without, a ray from inside leaves it without a hit.
RoundCubicHit roundCubicIntersect(float3 origin, float3 direction, RoundCubic curve, float begin, float end,
                                  uint ends, float3 before, float3 after, float tnear, float tfar, bool exits)
{
    RoundCubicHit hit;
    hit.t = -1.0f;
    hit.u = 0.0f;
    hit.ng = float3(0.0f, 0.0f, 0.0f);
    const float dd = dot(direction, direction);
    if (!(dd > 0.0f)) return hit;
    const float scale = 1.0f / sqrt(dd);
    // The ray's frame (Duff et al. 2017), its origin moved near the segment.
    const float3 z = scale * direction;
    const float zs = z.z >= 0.0f ? 1.0f : -1.0f;
    const float za = -1.0f / (zs + z.z);
    const float zb = z.x * z.y * za;
    const float3 x = float3(1.0f + zs * z.x * z.x * za, zs * zb, -zs * z.x);
    const float3 y = float3(zb, zs + z.y * z.y * za, -z.y);
    const float3 middle = 0.5f * (roundCubicXyz(curve.c0) + roundCubicXyz(curve.c3));
    const float shift = dot(middle - origin, z);
    const float3 base = origin + shift * z;
    const float4 q0 = roundCubicToFrame(curve.c0 - float4(base, 0.0f), x, y, z);
    const float4 d0 = roundCubicToFrame(curve.c1 - curve.c0, x, y, z);
    const float4 d1 = roundCubicToFrame(curve.c2 - curve.c1, x, y, z);
    const float4 d2 = roundCubicToFrame(curve.c3 - curve.c2, x, y, z);
    if (roundCubicSeparated(q0, q0 + d0, q0 + d0 + d1, q0 + d0 + d1 + d2)) return hit;
    const RoundCubicPolynomial p = roundCubicPolynomial(q0, d0, d1, d2);

    const float h = end - begin;
    // The axis stays this near the capsule's, radii included.
    const float4 w0 = roundCubicAcceleration(p, begin), w1 = roundCubicAcceleration(p, end);
    const float bend = 0.125f * h * h *
        (sqrt(max(w0.x * w0.x + w0.y * w0.y, w1.x * w1.x + w1.y * w1.y)) + max(abs(w0.w), abs(w1.w)));
    const float4 a = roundCubicPosition(p, begin), b = roundCubicPosition(p, end);
    const float ax = b.x - a.x, ay = b.y - a.y;
    const float aa = ax * ax + ay * ay;
    const float s = aa > 0.0f ? clamp(-(a.x * ax + a.y * ay) / aa, 0.0f, 1.0f) : 0.0f;
    const float mx = a.x + s * ax, my = a.y + s * ay;
    const float reach = max(a.w, b.w) + bend;
    if (!(mx * mx + my * my < reach * reach)) return hit;
    float last = tfar;
    // The swept spheres' first entry has d/du (distance to the sphere at u) = 0;
    // the last exit likewise.
    for (int side = -1; side <= (exits ? 1 : -1); side += 2) {
        const float sign = float(side);
        const float lo = max(begin - h, 0.0f), hi = min(end + h, 1.0f);
        float u = begin + h * roundCubicCapsule(a, b, sign);
        float4 q = roundCubicPosition(p, u);
        float next = u;
        // Spheres that pointed on and back: the step stays between them, also where
        // the curve nearly stops and the steps swing.
        float below = lo - 1.0f, above = hi + 1.0f;
        PRISM_LOOP for (uint n = 0u; n < kRoundCubicSolves; ++n) {
            const float du = roundCubicStep(q, roundCubicVelocity(p, u), roundCubicAcceleration(p, u), sign);
            if (du > 0.0f) below = u;
            else above = u;
            next = u + du;
            if (!(next >= below && next <= above)) next = 0.5f * (below + above);
            const float to = clamp(next, lo, hi);
            const float moved = abs(to - u);
            u = to;
            q = roundCubicPosition(p, u);
            if (moved < 1.0e-5f) break;
        }
        if (next != u) {
            // Just past a joint or this part a hit still counts, so that no gap opens. It is
            // where the tube goes on there: the ball at u lies deeper, and a ray that starts
            // inside the tube would hit it.
            const float3 v = roundCubicXyz(roundCubicVelocity(p, u));
            const float past = abs(next - u);
            const bool on = next < u ? u > 0.0f || (ends & kRoundCubicBefore) != 0u
                                     : u < 1.0f || (ends & kRoundCubicAfter) != 0u;
            if (on && past <= 1.0e-3f && past * past * dot(v, v) <= 0.0025f * q.w * q.w) {
                u = next;
                q = roundCubicPosition(p, u);
            }
        }
        const float inside = q.w * q.w - q.x * q.x - q.y * q.y;
        if (!(inside > 0.0f) || !(q.w > 0.0f)) continue;
        const float root = sign * sqrt(inside);
        // Tested as it is returned: a ray query takes no hit outside the interval.
        const float t = (q.z + root + shift) * scale;
        if (!(t >= tnear) || !(t <= last)) continue;
        // Past a joint the next segment has the hit, except in the outer wedge of
        // a corner; past this part another one has it.
        const float3 ng = float3(-q.x, -q.y, root);
        if (next < u) {
            if (u > 0.0f) continue;
            if ((ends & kRoundCubicBefore) != 0u &&
                !(dot(ng.x * x + ng.y * y + ng.z * z, before) > 0.0f)) continue;
        } else if (next > u) {
            if (u < 1.0f) continue;
            if ((ends & kRoundCubicAfter) != 0u &&
                !(dot(ng.x * x + ng.y * y + ng.z * z, after) < 0.0f)) continue;
        }
        last = t;
        hit.t = t;
        hit.u = clamp(u, 0.0f, 1.0f);
        hit.ng = ng.x * x + ng.y * y + ng.z * z;
    }
    return hit;
}
