// One piece of a round linear curve, intersected as Embree's ROUND_LINEAR_CURVE
// does on the CPU (shared by C++ and HLSL): a capped cone, its end sphere, and
// its start sphere without a previous piece; hits inside neighbours are dropped.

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

// Whether a ray that hits a piece at `t`, entering it, starts on the piece's surface: no
// higher above the hit's tangent plane than the hits' rounding error, which grows with the
// square of a piece's length. Such a ray goes into the tube it starts on. Up to 30 radii
// the ray's offset covers the error: a piece hit there is another one, near or crossing.
bool roundConeStartsOn(float t, float3 direction, float3 ng, float4 v0, float4 v1, float u)
{
    const float3 dP = roundConeXyz(v1) - roundConeXyz(v0);
    const float radius = v0.w + u * (v1.w - v0.w);
    if (dot(dP, dP) <= 900.0f * radius * radius) return false;
    const float error = min(3.0e-8f * dot(dP, dP), 0.25f * radius * radius);
    return -t * dot(direction, ng) * radius <= error * sqrt(dot(ng, ng));
}

// Whether a ray that only enters pieces has no hit at a root: it leaves the piece there, or
// starts on it. Rounding can put both roots of a grazing ray at the middle of its way
// through the piece, so this holds for either.
bool roundConePasses(float t, float3 direction, float3 ng, float4 v0, float4 v1, float u)
{
    return dot(direction, ng) > 0.0f || roundConeStartsOn(t, direction, ng, v0, v1, u);
}

// `left`, `right`: the neighbouring pieces exist (Embree's neighbour flags);
// `exits`: report exit roots (a ray from inside a tube hits its wall);
// without, roots whose normal faces along the ray are skipped, and so is a
// piece the ray starts on and goes into.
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
    if (isfinite(lower.t) && entry >= tnear && entry <= tfar &&
        (exits || !roundConePasses(entry, direction, lower.ng, v0, v1, lower.u))) {
        hit.t = entry;
        hit.u = lower.u;
        hit.ng = lower.ng;
        return hit;
    }
    const float leave = upper.t + shift;
    if (isfinite(upper.t) && leave >= tnear && leave <= tfar &&
        (exits || !roundConePasses(leave, direction, upper.ng, v0, v1, upper.u))) {
        hit.t = leave;
        hit.u = upper.u;
        hit.ng = upper.ng;
    }
    return hit;
}
