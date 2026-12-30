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
// lights, emissive triangles of constant emission; not the dome, distant
// lights, the light table's emissive spheres or varying emission, and not
// linked.
inline bool causticLightEligible(LightRecord light)
{
    const uint type = light.info.x;
    if (type != kLightSphere && type != kLightRect && type != kLightDisk && type != kLightCylinder &&
        type != kLightPoint && type != kLightTriangle)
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
    float extent;      // spheres: the radius (the point's rounding)
    bool delta;        // point lights: a delta position
    bool valid;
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
