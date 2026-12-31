#pragma once

// The caustic pass: light tracing to the camera, weighed against the path
// tracer with multiple importance sampling. Same C++/HLSL subset as types.h;
// included by path_tracer.h with PRISM_FEATURE_CAUSTIC_PASS.
//
// The pass owns the paths L S+ z E (C2): from a light through one or more
// smooth events (mirror reflections, refractions of one interior IOR, that of
// the path's wavelength in a dispersive material) to a rough reflection z
// that the camera sees. Two strategies sample them: the
// path tracer's BSDF sample that reaches the light (its density P_E, from
// the camera's pixel density at z and z's BSDF density) and a light path
// connected to the camera at z (P_L, from the light's emission density).
// Both weigh a path by the power heuristic of N_L P_L against P_E, with N_L
// the light paths of the round (one camera sample per pixel). P_E is that of
// the box with every pixel filter (pixel_filter.h): the weights then depend on
// the path alone and add up to 1 in each pixel it counts for. The densities
// of the smooth vertices and the generalised geometry term between z and the
// light are common to both and cancel. Next-event estimation at the last
// smooth vertex gets no weight on these paths. Paths that manifold
// next-event estimation owns (PathTracer::mneeOwnsChain) stay with it and
// the path tracer, everything else with the path tracer alone.
//
// Through a dispersive material both strategies draw one wavelength per path
// from the same density, whatever the path's shape, and carry its channel
// weights (dispersion.h) from the path's first dispersive vertex on. That
// density is a common factor too, and neither P_E nor P_L depends on the
// wavelength, so the weights are those of one IOR. A path has a dispersive
// vertex from one end exactly if it has one from the other, so both ends
// carry the channel weights on the same paths; z is never dispersive.
//
// Both ends classify a path with the functions below, called with the same
// arguments: a, the direction towards the camera's side of a vertex, and b,
// towards the light's.

#include "types.h"
#include "lights.h"
#include "camera.h"

// How far (1 - cosine) a smooth event may leave the mirror or Snell
// direction: Material::smoothLobes' probe (kSmoothGlassSharp).
static const float kCausticSmooth = 2e-6f;
// Decorrelates the light paths' seeds and white noise from the pixels'.
static const uint kCausticSalt = 0x5bd1e995u;

// Light path t of a round of seed `seed`: its sampler's scramble, a hash of
// both words (one word of t ^ seed would give seeds whose sets of paths are
// the same), and the white noise of sample index `sample`.
inline uint causticPathSeed(uint t, uint seed) { return tea64(t, seed ^ kCausticSalt); }
inline uint causticPathRng(uint pathSeed, uint sample) { return tea64(pathSeed, sample); }
// SampleSettings::causticDebug: strategy isolation (diagnostics).
static const uint kCausticDebugPathTracer = 1u; // the path tracer's hits alone (light tracing weight 0)
static const uint kCausticDebugLightTracer = 2u; // light tracing alone (the hits weight 0)

// A smooth event at a surface with interpolated shading normal n (either
// side): b is the mirror image of a, or with ior > 0 (the interior's IOR,
// Material::smoothRefractionIor) the Snell refraction of a into the other
// side; aFront: a is on the front side of the surface (outside the
// interior). Unit a and b.
inline bool causticSmooth(bool smoothLobes, float ior, float3 n, float3 a, float3 b, bool aFront)
{
    if (!smoothLobes) return false;
    n = normalize(n);
    float cosA = dot(n, a);
    if (cosA < 0.0f) {
        n = -n;
        cosA = -cosA;
    }
    const float3 mirror = n * (2.0f * cosA) - a;
    if (1.0f - dot(b, mirror) <= kCausticSmooth) return true;
    if (!(ior > 0.0f) || !(dot(n, b) < 0.0f)) return false;
    // eta_a / eta_b: outside (front) 1, inside ior.
    const float eta = aFront ? 1.0f / ior : ior;
    const float k = 1.0f - eta * eta * (1.0f - cosA * cosA);
    if (!(k > 0.0f)) return false; // total internal reflection: no transmission
    const float3 t = n * (eta * cosA - sqrt(k)) - a * eta;
    return 1.0f - dot(b, t) <= kCausticSmooth;
}

// The interiors a path is in, walked from one of its ends: 0 or 1, the
// object entered (mediumObjectId); -1: the path left them (an exit through
// another object than the one entered, a second interior, or leaving one it
// never entered). Both ends start outside.
struct CausticInterior {
    int count;
    uint object;
};

inline CausticInterior causticOutside()
{
    const CausticInterior s = {0, 0u};
    return s;
}

// A transmission through `object`; entering: the walk goes into it.
inline CausticInterior causticInteriorStep(CausticInterior s, bool entering, uint object)
{
    CausticInterior r = s;
    if (s.count < 0) return r;
    if (entering) {
        if (s.count != 0) r.count = -1;
        else {
            r.count = 1;
            r.object = object;
        }
    } else {
        if (s.count != 1 || s.object != object) r.count = -1;
        else r.count = 0;
    }
    return r;
}

// A light the pass traces from: sphere, rect, disk, cylinder and point
// lights, distant lights with the scene's box in their record, emissive
// triangles of constant emission; not the dome, the light table's emissive
// spheres or varying emission, and not linked.
inline bool causticLightEligible(LightRecord light)
{
    const uint type = light.info.x;
    if (type != kLightSphere && type != kLightRect && type != kLightDisk && type != kLightCylinder &&
        type != kLightPoint && type != kLightTriangle
#if PRISM_FEATURE_CAUSTIC_SUN
        && !(type == kLightDistant && light.p0.w > 0.0f)
#endif
    )
        return false;
    if ((light.info.y & (kLightGeometric | kLightVaryingEmission)) != 0u) return false;
    if (light.info.w != 0u && light.info.w != ~0u) return false;
    if (light.radiance.w >= 1.0f) return false; // shadow-linked
    return light.n.w > 0.0f;
}

// The emitting area of a light (spheres and cylinders: their surface).
inline float causticLightArea(LightRecord light)
{
    if (light.info.x == kLightSphere) return 4.0f * kPi * light.p0.w * light.p0.w;
    if (light.info.x == kLightCylinder) return 4.0f * kPi * length(xyz(light.v)) * length(xyz(light.u));
    return light.v.w;
}

// Emitted directions are cosine-distributed about the emitting normal (one
// side, or one of both chosen with probability 1/2): the density per
// projected solid angle.
inline float causticProjectedDensity(LightRecord light)
{
    const bool twoSided = light.info.x != kLightSphere && light.info.x != kLightCylinder &&
                          (light.info.y & kLightTwoSided) != 0u;
    return twoSided ? 0.5f / kPi : 1.0f / kPi;
}

// A light path's start: the point on the light, the side it emits to, the
// direction, and the emission's weight before the light's texture and
// shaping (radiance x cosine over the densities of the point and the
// direction, without the light's selection probability).
struct CausticEmission {
    float3 p;
    float3 n;          // the emitting side's normal (point lights: 0)
    float3 w;
    float3 weight;
    float2 texcoord;   // rect and disk lights (rectTexcoord)
    float extent;      // spheres: the radius (the point's rounding); distant lights: the
                       // object's disc's (0: the scene's)
    bool delta;        // point lights: a delta position; parallel lights: a delta direction
    bool valid;
#if PRISM_FEATURE_CAUSTIC_AIM
    float density;     // the direction's, per projected solid angle (sampleCausticAimed);
                       // distant lights: the line's (causticSunPathDensity)
#endif
};

// A cosine-distributed direction about n.
inline float3 causticCosineDirection(float3 n, float2 u)
{
    const float2 d = concentricDisk(u);
    const float z = sqrt(max(0.0f, 1.0f - d.x * d.x - d.y * d.y));
    const Frame f = frameAround(n);
    return normalize(f.t * d.x + f.b * d.y + n * z);
}

// up: the point, ud: the direction, side: the face of a two-sided light.
inline CausticEmission sampleCausticEmission(LightRecord light, float2 up, float2 ud, float side)
{
    CausticEmission e;
    e.p = (float3)0.0f;
    e.n = (float3)0.0f;
    e.w = (float3)0.0f;
    e.weight = (float3)0.0f;
    e.texcoord = float2(0.0f, 0.0f);
    e.extent = 0.0f;
    e.delta = false;
    e.valid = false;
#if PRISM_FEATURE_CAUSTIC_AIM
    e.density = 0.0f;
#endif
    const uint type = light.info.x;
    const float3 radiance = xyz(light.radiance);
    if (type == kLightPoint) {
        const float z = 1.0f - 2.0f * up.x;
        const float r = sqrt(max(0.0f, 1.0f - z * z));
        const float phi = 2.0f * kPi * up.y;
        e.p = xyz(light.p0);
        e.w = float3(r * cos(phi), r * sin(phi), z);
        // The intensity over the uniform density of the direction.
        e.weight = radiance * (4.0f * kPi);
        e.delta = true;
        e.valid = true;
        return e;
    }
    const float area = causticLightArea(light);
    if (!(area > 0.0f)) return e;
    if (type == kLightSphere) {
        const float z = 1.0f - 2.0f * up.x;
        const float r = sqrt(max(0.0f, 1.0f - z * z));
        const float phi = 2.0f * kPi * up.y;
        e.n = float3(r * cos(phi), r * sin(phi), z);
        e.p = xyz(light.p0) + e.n * light.p0.w;
        e.extent = light.p0.w;
    } else if (type == kLightRect) {
        const float a = 2.0f * up.x - 1.0f;
        const float b = 2.0f * up.y - 1.0f;
        e.p = xyz(light.p0) + xyz(light.u) * a + xyz(light.v) * b;
        e.n = normalize(xyz(light.n));
        e.texcoord = rectTexcoord(a, b);
    } else if (type == kLightDisk) {
        const float2 d = concentricDisk(up);
        e.p = xyz(light.p0) + xyz(light.u) * d.x + xyz(light.v) * d.y;
        e.n = normalize(xyz(light.n));
        e.texcoord = rectTexcoord(d.x, d.y);
    } else if (type == kLightCylinder) {
        const float3 axisVector = xyz(light.u);
        const float halfLength = length(axisVector);
        const float radius = length(xyz(light.v));
        const float3 axis = axisVector / halfLength;
        const float3 e1 = xyz(light.v) / radius;
        const float3 e2 = cross(axis, e1);
        const float phi = 2.0f * kPi * up.y;
        e.n = e1 * cos(phi) + e2 * sin(phi);
        e.p = xyz(light.p0) + axis * ((2.0f * up.x - 1.0f) * halfLength) + e.n * radius;
        e.extent = radius;
    } else if (type == kLightTriangle) {
        const float su = sqrt(up.x);
        const float b0 = 1.0f - su;
        const float b1 = up.y * su;
        e.p = xyz(light.p0) * b0 + xyz(light.u) * b1 + xyz(light.v) * (1.0f - b0 - b1);
        e.n = normalize(xyz(light.n));
    } else {
        return e;
    }
    float sides = 1.0f;
    if (causticProjectedDensity(light) < 1.0f / kPi) {
        sides = 2.0f;
        if (side >= 0.5f) e.n = -e.n;
    }
    e.w = causticCosineDirection(e.n, ud);
    // L cos / (1/area cos/pi) per side chosen with probability 1/2.
    e.weight = radiance * (kPi * area * sides);
    e.valid = isfinite(maxComponent(e.weight));
    return e;
}

// The light tracer's density of a point on light `light` and its direction
// (per unit area and projected solid angle) over its selection among the
// eligible lights (n.w over their total, eligibleMass); infinite for point
// lights, whose positions the path tracer never samples.
inline float causticLightDensity(LightRecord light, float eligibleMass)
{
    if (light.info.x == kLightPoint) return infinity();
    return light.n.w / eligibleMass / causticLightArea(light) * causticProjectedDensity(light);
}

#if PRISM_FEATURE_CAUSTIC_AIM
// ---------------------------------------------------------------------------
// Aimed light paths. The scene's smooth surfaces are covered by a short list
// of spheres, the targets. A light path picks its light and the point y on it
// as above; its direction is unaimed with probability alpha,
// else uniformly from the cone around one target, picked by the light it
// receives. The density of a direction w at y sums every way to draw it, so it
// depends on y, w and the list alone: the path tracer's end computes the same
// number (causticAimDensity) for a hit on the light without knowing which
// surfaces the path met. alpha never falls to 0 where the light shines, so
// what the list leaves out costs noise and no light.
//
// The backend gives the list: causticAimTargets(), their number (0: every
// direction is unaimed), and causticAimEntry(i), one buffer:
//   0                     uint bits: x the targets N, y the pairs P,
//                         z 1 if a target too wide for every light was left out
//                         w the entry of the distant lights' discs (below; 0: none)
//   1 .. N                centre, radius
//   N + 1 .. 2N           if P > 0, uint bits: each target's pairs, x the first's
//                         entry, y their number
//   2N + 1 .. 2N + P      uint bits: x light record, y target, z first cell,
//                         w coordinate axis that fixes the cells' frame
//   z .. z + 1023         that pair's cells, an alias table: x the probability
//                         of keeping the column, y its alias (uint bits), z
//                         the cell's probability
// A pair's cells divide the cone into parts of equal solid angle, with more
// probability where light reaches smooth surfaces.
// ---------------------------------------------------------------------------

// The least share of unaimed emission, and of aimed emission where a target is
// fully lit.
static const float kCausticAimBase = 0.125f;
static const float kCausticAimLeastShare = 0.03125f;
// The part of a light's emission that a surface too wide to aim at is taken to receive.
static const float kCausticAimWideFlux = 0.5f;
// The least weight of a lit target in a list of N, times N: this part of all
// the targets' light.
static const float kCausticAimFloor = 0.0625f;
// What an aimed light path costs, in unaimed ones (causticAimPaths), as
// measured on the CPU device; the GPU devices use the same.
static const float kCausticAimCost = 4.0f;
// The squared sine of a cone's half angle from which its target counts less,
// and from which it is not aimed at (45 degrees; and from inside).
static const float kCausticAimNarrow = 0.25f;
static const float kCausticAimWide = 0.5f;
// Narrower cones are widened to this squared sine: rounded directions still
// tell inside from outside.
static const float kCausticAimLeast = 1e-6f;
static const uint kCausticAimSide = 32u;      // cells per side of a pair's square
static const uint kCausticAimCells = 1024u;
static const uint kCausticAimNoLight = 0xffffffffu;

// How a light emits (its directions about the emitting normal).
static const uint kCausticEmitsAround = 0u;   // point lights
static const uint kCausticEmitsFront = 1u;
static const uint kCausticEmitsBoth = 2u;

inline uint causticEmits(LightRecord light)
{
    if (light.info.x == kLightPoint) return kCausticEmitsAround;
    return causticProjectedDensity(light) < 1.0f / kPi ? kCausticEmitsBoth : kCausticEmitsFront;
}

// Unaimed emission: the density per projected solid angle (point lights: per
// solid angle).
inline float causticEmitDensity(uint emits)
{
    if (emits == kCausticEmitsAround) return 0.25f / kPi;
    return emits == kCausticEmitsBoth ? 0.5f / kPi : 1.0f / kPi;
}

// The light a pair's cells are looked up with. A camera path that hits an
// emissive triangle does not know its record, so triangles have none.
inline uint causticAimLight(LightRecord light, uint index)
{
    return light.info.x == kLightTriangle ? kCausticAimNoLight : index;
}

// The unit normal of a light's emitting surface at its point y (two-sided
// lights: either one; point lights: 0).
inline float3 causticEmitNormal(LightRecord light, float3 y)
{
    if (light.info.x == kLightPoint) return (float3)0.0f;
    const float3 offset = y - xyz(light.p0);
    if (light.info.x == kLightSphere) return normalize(offset);
    if (light.info.x == kLightCylinder) {
        const float3 axis = normalize(xyz(light.u));
        return normalize(offset - axis * dot(offset, axis));
    }
    return normalize(xyz(light.n));
}

// The point where a ray met a round light, moved along the ray (w: against its
// direction) onto the surface: the rounding of the ray's distance would turn
// the normal there, and with it the cosine that divides the cones' density.
inline float3 causticOnLight(LightRecord light, float3 y, float3 w)
{
    float radius = light.p0.w;
    float3 offset = y - xyz(light.p0);
    if (light.info.x == kLightCylinder) {
        const float3 axis = normalize(xyz(light.u));
        offset -= axis * dot(offset, axis);
        radius = length(xyz(light.v));
    } else if (light.info.x != kLightSphere) {
        return y;
    }
    const float distance = length(offset);
    const float cosine = dot(offset, w) / distance;
    return cosine > 1e-3f ? y + w * ((radius - distance) / cosine) : y;
}

// One target seen from y (normal n).
struct CausticAimTerm {
    float3 v;     // to its centre
    float d2;     // |v|^2
    float r2;     // its squared radius (at least kCausticAimLeast d2)
    float h;      // 1 - cos of the cone's half angle
    float lit;    // how much the light shines there; 0 where the cone is too wide
    float wide;   // the part of that the width takes away
};

inline CausticAimTerm causticAimTerm(float4 target, float3 y, float3 n, uint emits)
{
    CausticAimTerm t;
    t.v = xyz(target) - y;
    t.d2 = dot(t.v, t.v);
    t.r2 = max(target.w * target.w, kCausticAimLeast * t.d2);
    const float s2 = t.d2 > t.r2 ? t.r2 / t.d2 : 1.0f;
    t.h = s2 / (1.0f + sqrt(max(0.0f, 1.0f - s2)));
    float shine = 1.0f;
    if (emits != kCausticEmitsAround && t.d2 > t.r2) {
        const float cosine = dot(t.v, n) / sqrt(t.d2);
        shine = clamp((emits == kCausticEmitsBoth ? abs(cosine) : cosine) + sqrt(s2), 0.0f, 1.0f);
    }
    // Smooth in y: where a cone gets too wide, the two ends' points, equal but
    // for their rounding, still give the same density.
    const float x = clamp((kCausticAimWide - s2) / (kCausticAimWide - kCausticAimNarrow), 0.0f, 1.0f);
    const float fade = x * x * (3.0f - 2.0f * x);
    t.lit = shine * fade;
    t.wide = shine * (1.0f - fade);
    return t;
}

// The sums over the targets seen from one point.
struct CausticAimSums {
    float cones;  // of lit h
    float lits;   // of lit
    float lit;    // the largest
    float wide;   // the largest
};

inline CausticAimSums causticAimStart(uint leftOut)
{
    const CausticAimSums s = {0.0f, 0.0f, 0.0f, leftOut != 0u ? 1.0f : 0.0f};
    return s;
}

inline CausticAimSums causticAimAdd(CausticAimSums s, CausticAimTerm t)
{
    CausticAimSums r;
    r.cones = s.cones + t.lit * t.h;
    r.lits = s.lits + t.lit;
    r.lit = max(s.lit, t.lit);
    r.wide = max(s.wide, t.wide);
    return r;
}

// alpha: by the light the targets and the surfaces too wide to aim at receive
// from unaimed emission, at least the cones' solid angle over that of unaimed
// emission and the base share, and up to 1 as the targets fade out or the
// light hardly shines there.
inline float causticAimAlpha(CausticAimSums s, uint emits)
{
    if (!(s.cones > 0.0f)) return 1.0f;
    const float share = 2.0f * kPi * s.cones * causticEmitDensity(emits);
    const float wide = kCausticAimWideFlux * s.wide;
    const float alpha = min(max(max(share, kCausticAimBase), wide / (wide + share)), 1.0f - kCausticAimLeastShare);
    return 1.0f - (1.0f - alpha) * s.lit;
}

// The light paths per camera sample where `aimed` of them are aimed: as many
// as cost what one unaimed path does.
inline float causticAimPaths(float aimed) { return 1.0f / (1.0f + (kCausticAimCost - 1.0f) * aimed); }

inline bool causticAimInside(CausticAimTerm t, float3 w)
{
    const float3 across = cross(w, t.v);
    return dot(w, t.v) > 0.0f && dot(across, across) <= t.r2;
}

// Added to every target's h where one is picked.
inline float causticAimLeastWeight(CausticAimSums s, uint targets)
{
    return kCausticAimFloor * s.cones / float(targets);
}

// The frame of a pair's cells about the cone's axis: fixed by a coordinate
// axis far from it, so that it turns smoothly with the point on the light.
inline Frame causticAimFrame(float3 axis, uint fixedAxis)
{
    const float3 e = float3(fixedAxis == 0u ? 1.0f : 0.0f, fixedAxis == 1u ? 1.0f : 0.0f, fixedAxis == 2u ? 1.0f : 0.0f);
    const float3 t = cross(e, axis);
    const float l = length(t);
    if (!(l > 1e-6f)) return frameAround(axis);
    Frame f;
    f.t = t / l;
    f.b = cross(axis, f.t);
    return f;
}

// The cell of a direction in the cone of 1 - cos `h` about the axis: the
// cone on the unit disk, areas in proportion, and the disk on the square
// (the inverse of concentricDisk).
inline uint causticAimCell(Frame f, float3 axis, float h, float3 w)
{
    const float x = dot(w, f.t);
    const float y = dot(w, f.b);
    const float3 off = w - axis;
    const float radius = sqrt(min(1.0f, 0.5f * dot(off, off) / h));
    float a = 0.0f;
    float b = 0.0f;
    if (abs(x) > abs(y)) {
        a = x > 0.0f ? radius : -radius;
        b = a * atan(y / x) * (4.0f / kPi);
    } else if (y != 0.0f) {
        b = y > 0.0f ? radius : -radius;
        a = b * atan(x / y) * (4.0f / kPi);
    }
    const float side = float(kCausticAimSide);
    const uint column = min(uint(max(0.0f, (a + 1.0f) * 0.5f * side)), kCausticAimSide - 1u);
    const uint row = min(uint(max(0.0f, (b + 1.0f) * 0.5f * side)), kCausticAimSide - 1u);
    return row * kCausticAimSide + column;
}

// The direction of a point (disk coordinates) of the cone of 1 - cos `h`.
inline float3 causticAimDirection(Frame f, float3 axis, float h, float2 disk)
{
    const float r2 = min(1.0f, disk.x * disk.x + disk.y * disk.y);
    const float down = r2 * h;                              // 1 - cos
    // The sine over the disk's radius.
    const float scale = sqrt(h * max(0.0f, 2.0f - down));
    return normalize(f.t * (disk.x * scale) + f.b * (disk.y * scale) + axis * (1.0f - down));
}

// The pair of a light and a target: z its first cell (0: it has none), w its
// fixed axis.
template <typename Backend>
inline uint4 causticAimPair(PRISM_IN(Backend) backend, uint light, uint target)
{
    const uint4 none = {0u, 0u, 0u, 0u};
    if (light == kCausticAimNoLight) return none;
    const float4 header = backend.causticAimEntry(0u);
    if (asuint(header.y) == 0u) return none;
    const float4 range = backend.causticAimEntry(1u + asuint(header.x) + target);
    const uint first = asuint(range.x);
    const uint pairs = asuint(range.y);
    for (uint i = 0u; i < pairs; ++i) {
        const float4 entry = backend.causticAimEntry(first + i);
        if (asuint(entry.x) != light) continue;
        const uint4 pair = {light, target, asuint(entry.z), asuint(entry.w)};
        return pair;
    }
    return none;
}

// The density of the light paths' directions w (unit, away from the light)
// at the point y with the emitting normal n: per projected solid angle (point
// lights: per solid angle). Both ends of a path call it.
template <typename Backend>
inline float causticAimDensity(PRISM_IN(Backend) backend, uint emits, uint light, float3 y, float3 n, float3 w)
{
    const float emitted = causticEmitDensity(emits);
    const uint targets = backend.causticAimTargets();
    if (targets == 0u) return emitted;
    CausticAimSums sums = causticAimStart(asuint(backend.causticAimEntry(0u).z));
    float within = 0.0f;  // of the targets picked by their light
    float floors = 0.0f;  // of those picked evenly
    for (uint i = 0u; i < targets; ++i) {
        const CausticAimTerm t = causticAimTerm(backend.causticAimEntry(1u + i), y, n, emits);
        sums = causticAimAdd(sums, t);
        if (!(t.lit > 0.0f) || !causticAimInside(t, w)) continue;
        float share = t.lit;
        const uint4 pair = causticAimPair(backend, light, i);
        if (pair.z != 0u) {
            const float3 axis = t.v / sqrt(t.d2);
            const uint cell = causticAimCell(causticAimFrame(axis, pair.w), axis, t.h, w);
            share *= float(kCausticAimCells) * backend.causticAimEntry(pair.z + cell).z;
        }
        within += share;
        floors += share / t.h;
    }
    const float alpha = causticAimAlpha(sums, emits);
    const float cosine = emits == kCausticEmitsAround ? 1.0f : abs(dot(w, n));
    if (!(alpha < 1.0f) || !(cosine > 0.0f)) return emitted;
    const float least = causticAimLeastWeight(sums, targets);
    return alpha * emitted +
           (1.0f - alpha) * (within + least * floors) / (2.0f * kPi * (sums.cones + least * sums.lits) * cosine);
}

// causticLightDensity of a light path whose direction has the density
// `direction` (causticAimDensity; distant lights: causticSunPathDensity).
inline float causticAimLightDensity(LightRecord light, float eligibleMass, float direction)
{
    if (light.info.x == kLightPoint) return infinity();
#if PRISM_FEATURE_CAUSTIC_SUN
    if (light.info.x == kLightDistant) return light.n.w / eligibleMass * direction;
#endif
    return light.n.w / eligibleMass / causticLightArea(light) * direction;
}

#if PRISM_FEATURE_CAUSTIC_SUN
// ---------------------------------------------------------------------------
// Distant lights. A light path of a distant light is a line: a direction w in
// the light's cone and a point on a disc across w, that of a sphere around a
// smooth object or, with the base share, that of the sphere around the scene's
// box. The disc is across the path's own direction and not the light's axis,
// so no cosine enters and a cone of any width works.
//
// The density of a line, per area across w, sums the discs it meets. It
// depends on the line and the list alone: both ends of a path know the line,
// from any point of it, and compute the same number (causticSunDensity).
// Glass that no disc covers is reached through the scene's: noise, no loss.
//
// The record holds the scene's box, padded: p0.xyz its centre, v.xyz its half
// extents, p0.w its half diagonal (0: no box, the light is not traced from).
// The backend gives the objects' discs behind the list of targets:
// causticSunList(), the entry they start at (0: none), and there
//   0                     x their number M (uint bits), y causticSunShare
//   1 + 2k                centre, radius of disc k
//   2 + 2k                x its share of the light paths, y share / (pi radius^2),
//                         z the sum of the shares up to its own, the scene's
//                         (kCausticAimBase) first
// ---------------------------------------------------------------------------

template <typename Backend>
inline uint causticSunDiscs(PRISM_IN(Backend) backend)
{
    const uint first = backend.causticSunList();
    return first != 0u ? asuint(backend.causticAimEntry(first).x) : 0u;
}

// The factor of the distant lights' selection probability n.w among the light
// paths (causticMass counts them with it): n.w holds the power through the whole
// scene's disc, and a wide ground would take the lamps' light paths for it.
template <typename Backend>
inline float causticSunShare(PRISM_IN(Backend) backend)
{
    const uint first = backend.causticSunList();
    return first != 0u ? backend.causticAimEntry(first).y : 1.0f;
}

// Whether the line through x along the unit w meets the disc across w around
// `centre`. Any point of the line gives the same answer up to rounding, which
// grows with the point's distance.
inline bool causticSunMeets(float3 centre, float radius, float3 x, float3 w)
{
    const float3 across = cross(w, centre - x);
    return dot(across, across) <= radius * radius;
}

// The density, per area across w, of the light paths on the line through x
// along w.
template <typename Backend>
inline float causticSunDensity(PRISM_IN(Backend) backend, LightRecord light, float3 x, float3 w)
{
    const uint discs = causticSunDiscs(backend);
    float density = 0.0f;
    if (causticSunMeets(xyz(light.p0), light.p0.w, x, w))
        density = (discs > 0u ? kCausticAimBase : 1.0f) / (kPi * light.p0.w * light.p0.w);
    const uint first = backend.causticSunList() + 1u;
    for (uint i = 0u; i < discs; ++i) {
        const float4 disc = backend.causticAimEntry(first + 2u * i);
        if (causticSunMeets(xyz(disc), disc.w, x, w)) density += backend.causticAimEntry(first + 2u * i + 1u).y;
    }
    return density;
}

// The density of a line and its direction together, per area across it and
// solid angle: the line's (causticSunDensity) over the cone's solid angle,
// times the light's share of its n.w (causticSunShare), which both ends must
// count. Infinite for a parallel light, whose direction no camera path finds.
template <typename Backend>
inline float causticSunPathDensity(PRISM_IN(Backend) backend, LightRecord light, float across)
{
    return light.u.x > 0.0f ? causticSunShare(backend) * (across / (2.0f * kPi * light.u.x)) : infinity();
}

// Finite stand-ins, for shader compilers that take floats for finite: a place
// beyond every scene, and the density from which a cone counts as parallel. No
// camera path's density shows beside one so high, so its end needs no such test.
static const float kCausticSunNowhere = 1e30f;
static const float kCausticSunParallel = 1e30f;

// One axis of a slab test (causticSunStart): o the point from the box's
// centre, h the half extent, w the direction.
struct CausticSlab {
    float enter;
    float leave;
    bool misses;
};

// Nothing is divided by a component near 0, and no minimum or maximum sees a
// NaN, whose order the shader compilers do not agree on: a light along an axis
// is the common case.
inline CausticSlab causticSlab(CausticSlab s, float o, float h, float w)
{
    CausticSlab r = s;
    if (!(abs(w) >= 1e-6f)) {
        // The line drifts by less than the box's padding on its way through.
        r.misses = s.misses || !(abs(o) <= h);
        return r;
    }
    const float side = w > 0.0f ? h : -h;
    const float enter = (-side - o) / w;
    const float leave = (side - o) / w;
    if (enter > s.enter) r.enter = enter;
    if (leave < s.leave) r.leave = leave;
    return r;
}

// Where the line through p along w enters the scene's box: a light path that
// started further in would pass what stands before its glass, and one that
// started at the rim of the scene's sphere would lose its precision on the
// way to the glass.
struct CausticSunStart {
    float3 origin;
    float along;    // from p to the origin along w (negative: before p)
    bool valid;     // false: the line misses the box
};

inline CausticSunStart causticSunStart(LightRecord light, float3 p, float3 w)
{
    const float3 o = p - xyz(light.p0);
    CausticSlab s = {-kCausticSunNowhere, kCausticSunNowhere, false};
    s = causticSlab(s, o.x, light.v.x, w.x);
    s = causticSlab(s, o.y, light.v.y, w.y);
    s = causticSlab(s, o.z, light.v.z, w.z);
    CausticSunStart start;
    start.along = s.enter;
    start.origin = p + w * s.enter;
    start.valid = !s.misses && s.enter < s.leave && isfinite(start.origin.x) && isfinite(start.origin.y) &&
                  isfinite(start.origin.z);
    return start;
}

// A hit so many radii of the object's disc away is looked for again, from
// this part of the way before it: a hit's rounding grows with the way to it,
// and would send the next ray off beside glass that is small against that way.
static const float kCausticSunFar = 1000.0f;
static const float kCausticSunAgain = 1.0f / 1024.0f;

// Where that ray starts, for a hit at `t` along the ray that entered the box:
// counted from p, which is near the object, and not from the far entrance.
inline float3 causticSunAgain(CausticSunStart start, float3 p, float3 w, float t)
{
    return p + w * (start.along + t * (1.0f - kCausticSunAgain));
}

// A distant light's path: up the point on the disc, ud the direction, `choice`
// the disc. The emission's p is the point on the disc, near the object, and not
// the path's start (causticSunStart); its density that of
// causticSunPathDensity.
template <typename Backend>
inline CausticEmission sampleCausticSun(PRISM_IN(Backend) backend, LightRecord light, float2 up, float2 ud, float choice)
{
    CausticEmission e;
    e.n = (float3)0.0f;
    e.texcoord = float2(0.0f, 0.0f);
    e.extent = 0.0f;
    e.w = normalize(xyz(light.n));
    if (light.u.x > 0.0f) e.w = sampleConeOneMinusCos(e.w, light.u.x, ud);
    float4 disc = light.p0;
    const uint discs = causticSunDiscs(backend);
    float own = (discs > 0u ? kCausticAimBase : 1.0f) / (kPi * disc.w * disc.w);
    if (discs > 0u && !(choice < kCausticAimBase)) {
        const uint first = backend.causticSunList() + 1u;
        for (uint i = 0u; i < discs; ++i) {
            disc = backend.causticAimEntry(first + 2u * i);
            const float4 share = backend.causticAimEntry(first + 2u * i + 1u);
            own = share.y;
            if (choice < share.z) break;
        }
        e.extent = disc.w;
    }
    const Frame f = frameAround(e.w);
    const float2 d = concentricDisk(up);
    e.p = xyz(disc) + (f.t * d.x + f.b * d.y) * disc.w;
    const float across = causticSunDensity(backend, light, e.p, e.w);
    e.density = causticSunPathDensity(backend, light, across);
    // A parallel light, or so narrow a cone that it is as good as one.
    e.delta = !(light.u.x > 0.0f) || !(e.density < kCausticSunParallel);
    // The radiance (parallel lights: the irradiance) over the density.
    e.weight = xyz(light.radiance) * ((light.u.x > 0.0f ? 2.0f * kPi * light.u.x : 1.0f) / across);
    // A point that rounding put outside its own disc has the density of the
    // other discs alone and would weigh far too much: it carries nothing. The
    // density says so too, whose own test a compiler may have rounded otherwise.
    e.valid = causticSunMeets(xyz(disc), disc.w, e.p, e.w) && across >= 0.5f * own &&
              isfinite(maxComponent(e.weight));
    return e;
}
#endif

// sampleCausticEmission with an aimed direction. `choice` picks between
// unaimed emission and the targets, and the side of the former.
template <typename Backend>
inline CausticEmission sampleCausticAimed(PRISM_IN(Backend) backend, LightRecord light, uint index, float2 up,
                                          float2 ud, float choice)
{
#if PRISM_FEATURE_CAUSTIC_SUN
    if (light.info.x == kLightDistant) return sampleCausticSun(backend, light, up, ud, choice);
#endif
    const uint emits = causticEmits(light);
    CausticEmission e = sampleCausticEmission(light, up, ud, choice);
    e.density = causticEmitDensity(emits);
    const uint targets = backend.causticAimTargets();
    if (!e.valid || targets == 0u) return e;
    CausticAimSums sums = causticAimStart(asuint(backend.causticAimEntry(0u).z));
    for (uint i = 0u; i < targets; ++i)
        sums = causticAimAdd(sums, causticAimTerm(backend.causticAimEntry(1u + i), e.p, e.n, emits));
    const float alpha = causticAimAlpha(sums, emits);
    if (!(alpha < 1.0f)) return e;
    const uint lamp = causticAimLight(light, index);
    if (choice < alpha) {
        e = sampleCausticEmission(light, up, ud, choice / alpha);
    } else {
        // The target, by the light it receives.
        const float least = causticAimLeastWeight(sums, targets);
        const float place = (choice - alpha) / (1.0f - alpha) * (sums.cones + least * sums.lits);
        float before = 0.0f;
        uint target = 0u;
        for (uint j = 0u; j < targets; ++j) {
            const CausticAimTerm t = causticAimTerm(backend.causticAimEntry(1u + j), e.p, e.n, emits);
            if (!(t.lit > 0.0f)) continue;
            target = j;
            before += t.lit * (t.h + least);
            if (place < before) break;
        }
        const CausticAimTerm t = causticAimTerm(backend.causticAimEntry(1u + target), e.p, e.n, emits);
        const float3 axis = t.v / sqrt(t.d2);
        const uint4 pair = causticAimPair(backend, lamp, target);
        bool drawn = true;
        if (pair.z != 0u) {
            const Frame f = causticAimFrame(axis, pair.w);
            const float scaled = ud.x * float(kCausticAimCells);
            const uint column = min(uint(scaled), kCausticAimCells - 1u);
            const float rest = scaled - float(column);
            const float4 entry = backend.causticAimEntry(pair.z + column);
            const bool kept = rest < entry.x;
            const uint cell = kept ? column : asuint(entry.y);
            const float inside = kept ? rest / entry.x : (rest - entry.x) / (1.0f - entry.x);
            const float side = float(kCausticAimSide);
            const float2 square = float2((float(cell % kCausticAimSide) + inside) / side,
                                         (float(cell / kCausticAimSide) + ud.y) / side);
            e.w = causticAimDirection(f, axis, t.h, concentricDisk(square));
            drawn = causticAimCell(f, axis, t.h, e.w) == cell;
        } else {
            e.w = causticAimDirection(frameAround(axis), axis, t.h, concentricDisk(ud));
        }
        // A direction that rounding put outside its own cone or cell has the
        // density of the rest alone, and would weigh up to millions of times
        // too much: such a path carries nothing.
        if (!drawn || !causticAimInside(t, e.w)) {
            e.valid = false;
            return e;
        }
        const float cosine = dot(e.w, e.n);
        if (emits == kCausticEmitsBoth && cosine < 0.0f) e.n = -e.n;
        if (emits == kCausticEmitsFront && !(cosine > 0.0f)) {
            e.valid = false; // behind the light
            return e;
        }
    }
    e.density = causticAimDensity(backend, emits, lamp, e.p, e.n, e.w);
    const float area = emits == kCausticEmitsAround ? 1.0f : causticLightArea(light);
    e.weight = xyz(light.radiance) * (area / e.density);
    e.valid = isfinite(maxComponent(e.weight));
    return e;
}
#endif

// The camera as the pass projects onto it (camera.h): the camera-to-world
// map and its inverse (any linear map: cameras under scaled or sheared
// parents too), the camera's position, the affine map from NDC to the plane
// z = -1 of the camera's space (cameraRay's directions), and the area of one
// pixel on that plane.
struct CausticView {
    float3 inverse0;   // camera-space x, y, z of a world vector: dot with these
    float3 inverse1;
    float3 inverse2;
    float3 toWorld0;   // the world vectors of camera-space x, y and z
    float3 toWorld1;
    float3 toWorld2;
    float determinant; // |det| of the camera-to-world map
    float3 origin;     // the camera's position (world)
    float2 base;       // the plane point of NDC (0, 0)
    float2 ex;         // per unit of NDC x
    float2 ey;         // per unit of NDC y
    float pixelArea;
    bool valid;
};

// The point of the plane z = -1 cameraRay's direction for NDC (nx, ny) goes
// through (perspective cameras).
inline float2 causticPlanePoint(CameraParams camera, float nx, float ny)
{
    float4 p = transformRows(float4(nx, ny, -1.0f, 1.0f), camera.inverseProjection[0], camera.inverseProjection[1],
                             camera.inverseProjection[2], camera.inverseProjection[3]);
    if (abs(p.w) > 1e-12f) p = p / p.w;
    const float depth = -p.z;
    return float2(p.x / depth, p.y / depth);
}

inline CausticView causticViewOf(CameraParams camera, uint width, uint height)
{
    CausticView v;
    const float3 r0 = xyz(camera.cameraToWorld[0]);
    const float3 r1 = xyz(camera.cameraToWorld[1]);
    const float3 r2 = xyz(camera.cameraToWorld[2]);
    const float det = dot(r0, cross(r1, r2));
    v.inverse0 = cross(r1, r2) / det;
    v.inverse1 = cross(r2, r0) / det;
    v.inverse2 = cross(r0, r1) / det;
    v.toWorld0 = r0;
    v.toWorld1 = r1;
    v.toWorld2 = r2;
    v.determinant = abs(det);
    v.origin = xyz(camera.cameraToWorld[3]);
    v.base = causticPlanePoint(camera, 0.0f, 0.0f);
    v.ex = causticPlanePoint(camera, 1.0f, 0.0f) - v.base;
    v.ey = causticPlanePoint(camera, 0.0f, 1.0f) - v.base;
    v.pixelArea = abs(v.ex.x * v.ey.y - v.ex.y * v.ey.x) * (4.0f / (float(width) * float(height)));
    v.valid = !camera.orthographic && isfinite(det) && det != 0.0f && v.pixelArea > 0.0f && isfinite(v.pixelArea);
    return v;
}

// A world vector in the camera's space.
inline float3 causticToCamera(CausticView v, float3 w)
{
    return float3(dot(w, v.inverse0), dot(w, v.inverse1), dot(w, v.inverse2));
}

// The density per unit area at z (geometric normal ng) of the pixel sample
// of a camera ray from eye point e (the pinhole or a lens point) that sees
// z: the pixel's density on the plane at distance 1, 1/pixelArea, per solid
// angle of camera space 1/(pixelArea cos^3), per world solid angle times
// |M c|^3 / |det M| (cameraRay maps the camera-space direction c through the
// camera-to-world map M and normalizes it; 1 for a rotation, uniformly
// scaled or not), per area at z |ng . wE| / d^2. A thin lens gives the same
// density with the angle of the ray from its lens point.
inline float causticEyeDensity(CausticView v, float3 e, float3 z, float3 ng)
{
    const float3 toZ = z - e;
    const float d2 = dot(toZ, toZ);
    const float d = sqrt(d2);
    const float3 c = normalize(causticToCamera(v, toZ));
    const float cosTheta = -c.z;
    if (!(cosTheta > 0.0f) || !(d2 > 0.0f)) return 0.0f;
    const float stretch = length(v.toWorld0 * c.x + v.toWorld1 * c.y + v.toWorld2 * c.z);
    const float cosZ = abs(dot(normalize(ng), toZ / d));
    return cosZ * (stretch * stretch * stretch / v.determinant) /
           (v.pixelArea * cosTheta * cosTheta * cosTheta * d2);
}

// Where the camera sees a point: the pixel position (sx, sy) of cameraRay
// whose ray from the camera-space lens point (lensX, lensY, 0) goes through
// it. valid false: behind the camera.
struct CausticPixel {
    float sx;
    float sy;
    bool valid;
};

inline CausticPixel causticProject(CausticView v, CameraParams camera, float3 lensPoint, float3 p, uint width,
                                   uint height)
{
    CausticPixel r;
    r.sx = 0.0f;
    r.sy = 0.0f;
    r.valid = false;
    const float3 local = causticToCamera(v, p - v.origin);
    float3 direction = local - lensPoint;
    if (!(direction.z < 0.0f)) return r;
    // A thin lens: the pinhole direction through the point on the focus plane.
    if (hasLens(camera)) direction = lensPoint + direction * (camera.focusDistance / -direction.z);
    const float2 q = float2(direction.x / -direction.z, direction.y / -direction.z) - v.base;
    const float det = v.ex.x * v.ey.y - v.ex.y * v.ey.x;
    const float nx = (q.x * v.ey.y - q.y * v.ey.x) / det;
    const float ny = (v.ex.x * q.y - v.ex.y * q.x) / det;
    r.sx = (nx + 1.0f) * 0.5f * float(width);
    r.sy = (1.0f - ny) * 0.5f * float(height);
    r.valid = isfinite(r.sx) && isfinite(r.sy);
    return r;
}

// The sample clamp (SampleSettings::sampleClamp, the path tracer's
// renderSample) on the light paths' estimate of a pixel for one sample index:
// their film value, which carries the exposure. 0: no clamp.
inline float3 causticClampSample(float3 film, float sampleClamp, float exposureScale)
{
    if (!(sampleClamp > 0.0f)) return film;
    const float limit = sampleClamp * exposureScale;
    const float peak = maxComponent(film);
    return peak > limit ? film * (limit / peak) : film;
}
