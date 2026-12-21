// Ray intersection with one piece of a round linear curve, as Embree's
// RTC_GEOMETRY_TYPE_ROUND_LINEAR_CURVE traces it on the CPU, so the GPU
// devices hit the same tubes (shared by C++ and HLSL).
//
// A piece from v0 to v1 (xyz: centre, w: radius) is the cone tangent to the
// spheres at both ends, between its tangent caps, with the sphere at its end,
// and the sphere at its start where no piece precedes it. Cone hits inside a
// neighbouring piece (vL before, vR after) and end-sphere hits past the next
// piece's start cap are inside the curve and dropped. The first root in
// [tnear, tfar] wins: the entry, else the exit (a ray starting inside a tube).

#pragma once

struct RoundConeHit {
    float t;   // negative: no hit
    float u;   // along the piece, 0 to 1
    float3 ng; // outward geometric normal (not normalised)
};

struct RoundCone {
    float3 p0;
    float3 dP;
    float r0;
    float dr;
    float dPdP;
    float g; // |dP|^2 - dr^2: <= 0 when one end sphere holds the other
};

float3 roundConeXyz(float4 v) { return float3(v.x, v.y, v.z); }

RoundCone makeRoundCone(float4 a, float4 b)
{
    RoundCone c;
    c.p0 = roundConeXyz(a);
    c.dP = roundConeXyz(b) - c.p0;
    c.r0 = a.w;
    c.dr = b.w - a.w;
    c.dPdP = dot(c.dP, c.dP);
    c.g = c.dPdP - c.dr * c.dr;
    return c;
}

// Whether p lies strictly inside the capped tangent cone (the neighbours'
// interiors).
bool roundConeInside(RoundCone c, float3 p)
{
    const float3 o = p - c.p0;
    const float y = dot(o, c.dP) + c.r0 * c.dr;
    const float slack = 1.0e-6f * c.g;
    if (!(c.g > 0.0f) || !(y > slack) || !(y < c.g - slack)) return false;
    const float3 x = cross(o, c.dP);
    // g (|o|^2 - r0^2) < y^2, without the cancellation of |o|^2 g - (o.dP)^2.
    const float f = dot(x, x) - c.dr * c.dr * dot(o, o) - c.r0 * c.r0 * c.dPdP - 2.0f * c.r0 * c.dr * dot(o, c.dP);
    return f < 0.0f;
}

// The roots of |o + t d - center|^2 = r^2 (lower, upper); a miss is
// (infinity, -infinity).
float2 roundConeSphere(float3 o, float3 d, float dd, float3 center, float r)
{
    const float infinity = asfloat(0x7f800000u);
    const float3 c0 = center - o;
    const float projection = dot(c0, d) / dd;
    const float3 perpendicular = c0 - projection * d;
    const float l2 = dot(perpendicular, perpendicular);
    const float r2 = r * r;
    if (!(l2 <= r2)) return float2(infinity, -infinity);
    const float chord = sqrt((r2 - l2) / dd);
    return float2(projection - chord, projection + chord);
}

// One candidate root of the union: its distance, piece parameter and normal.
struct RoundConeRoot {
    float t;
    float u;
    float3 ng;
};

// `left`, `right`: the neighbouring pieces exist (Embree's neighbour flags);
// `exits`: report exit roots (a ray from inside a tube hits its wall);
// without, roots whose normal faces along the ray are skipped.
RoundConeHit roundConeIntersect(float3 originIn, float3 direction, float4 v0, float4 v1, float4 vL, float4 vR,
                                bool left, bool right, float tnear, float tfar, bool exits)
{
    RoundConeHit hit;
    hit.t = -1.0f;
    hit.u = 0.0f;
    hit.ng = float3(0.0f, 0.0f, 0.0f);
    const float dd = dot(direction, direction);
    if (!(dd > 0.0f)) return hit;
    // Solved from the ray's point nearest the piece's centre, for precision.
    const float3 centre = 0.5f * (roundConeXyz(v0) + roundConeXyz(v1));
    const float shift = dot(centre - originIn, direction) / dd;
    const float3 origin = originIn + shift * direction;
    const RoundCone cone = makeRoundCone(v0, v1);
    const float3 p1 = roundConeXyz(v1);
    const float infinity = asfloat(0x7f800000u);

    RoundConeRoot lower;
    lower.t = infinity;
    lower.u = 0.0f;
    lower.ng = float3(0.0f, 0.0f, 0.0f);
    RoundConeRoot upper;
    upper.t = -infinity;
    upper.u = 0.0f;
    upper.ng = float3(0.0f, 0.0f, 0.0f);

    // The tangent cone: g (|O + t D|^2 - r0^2) = (dot(O + t D, dP) + r0 dr)^2,
    // in cross-product form (no cancellation for thin pieces).
    if (cone.g > 0.0f) {
        const float3 o = origin - cone.p0;
        const float3 oxp = cross(o, cone.dP);
        const float3 dxp = cross(direction, cone.dP);
        const float odp = dot(o, cone.dP);
        const float ddp = dot(direction, cone.dP);
        const float drdr = cone.dr * cone.dr;
        const float a = dot(dxp, dxp) - drdr * dd;
        const float b = dot(oxp, dxp) - drdr * dot(o, direction) - cone.r0 * cone.dr * ddp;
        const float c = dot(oxp, oxp) - drdr * dot(o, o) - cone.r0 * cone.r0 * cone.dPdP - 2.0f * cone.r0 * cone.dr * odp;
        const float disc = b * b - a * c;
        // Outside the infinite cone: outside the piece, spheres included.
        if (!(disc >= 0.0f)) return hit;
        const float s = sqrt(disc);
        // Embree's slots: (-b - s) / a is the lower root, (-b + s) / a the upper.
        float tl, tu;
        if (b >= 0.0f) {
            const float q = -(b + s);
            tl = q / a;
            tu = c / q;
        } else {
            const float q = s - b;
            tu = q / a;
            tl = c / q;
        }
        const RoundCone coneL = makeRoundCone(vL, v0);
        const RoundCone coneR = makeRoundCone(v1, vR);
        for (int k = 0; k < 2; ++k) {
            const float t = k == 0 ? tl : tu;
            if (!isfinite(t)) continue;
            const float3 p = o + t * direction;
            const float y = dot(p, cone.dP) + cone.r0 * cone.dr;
            if (!(y >= 0.0f) || !(y <= cone.g)) continue;
            const float3 world = origin + t * direction;
            if ((left && roundConeInside(coneL, world)) || (right && roundConeInside(coneR, world))) continue;
            const float u = clamp(y / cone.g, 0.0f, 1.0f);
            const float3 ng = cone.g * p - y * cone.dP;
            if (k == 0) {
                lower.t = t;
                lower.u = u;
                lower.ng = ng;
            } else {
                upper.t = t;
                upper.u = u;
                upper.ng = ng;
            }
        }
    }
    // The end sphere, past the cone's end cap and before the next piece's
    // start cap.
    {
        const float2 roots = roundConeSphere(origin, direction, dd, p1, v1.w);
        if (isfinite(roots.x)) {
            const RoundCone next = makeRoundCone(v1, vR);
            for (int k = 0; k < 2; ++k) {
                const float t = k == 0 ? roots.x : roots.y;
                const float3 world = origin + t * direction;
                const float y = dot(world - cone.p0, cone.dP) + cone.r0 * cone.dr;
                if (!(y > cone.g)) continue;
                if (right && dot(world - p1, next.dP) + next.r0 * next.dr >= 0.0f) continue;
                const float3 ng = world - p1;
                if (t < lower.t) {
                    lower.t = t;
                    lower.u = 1.0f;
                    lower.ng = ng;
                }
                if (t > upper.t) {
                    upper.t = t;
                    upper.u = 1.0f;
                    upper.ng = ng;
                }
            }
        }
    }
    // The start sphere, before the cone's start cap, where no piece precedes.
    if (!left) {
        const float2 roots = roundConeSphere(origin, direction, dd, cone.p0, v0.w);
        if (isfinite(roots.x)) {
            for (int k = 0; k < 2; ++k) {
                const float t = k == 0 ? roots.x : roots.y;
                const float3 world = origin + t * direction;
                const float y = dot(world - cone.p0, cone.dP) + cone.r0 * cone.dr;
                if (!(y < 0.0f)) continue;
                const float3 ng = world - cone.p0;
                if (t < lower.t) {
                    lower.t = t;
                    lower.u = 0.0f;
                    lower.ng = ng;
                }
                if (t > upper.t) {
                    upper.t = t;
                    upper.u = 0.0f;
                    upper.ng = ng;
                }
            }
        }
    }
    // The entry, else the exit, within the ray's interval.
    const float entry = lower.t + shift;
    if (isfinite(lower.t) && entry >= tnear && entry <= tfar && (exits || !(dot(direction, lower.ng) > 0.0f))) {
        hit.t = entry;
        hit.u = lower.u;
        hit.ng = lower.ng;
        return hit;
    }
    const float leave = upper.t + shift;
    if (isfinite(upper.t) && leave >= tnear && leave <= tfar && (exits || !(dot(direction, upper.ng) > 0.0f))) {
        hit.t = leave;
        hit.u = upper.u;
        hit.ng = upper.ng;
    }
    return hit;
}
