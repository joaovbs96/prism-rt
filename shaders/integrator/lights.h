#pragma once

// Lights of the shared path tracer: the analytic UsdLux shapes and emissive
// triangles, in one record type shared by the CPU backend and the GPU kernels
// (built by src/device/light_table.h). Same C++/HLSL subset as types.h.
//
// Next-event estimation picks one entry of the scene's light table with a
// power-proportional alias table; the dome (all dome lights together) is one
// more entry after the records. Analytic shapes are not in the acceleration
// structure: camera and BSDF rays pass through them and collect their
// emission (intersectLight), and shadow rays ignore them. Emissive triangles
// are ordinary geometry; the selection density per unit area of those of
// constant emission is a per-material constant, so a BSDF hit needs no light
// index for MIS. Triangles of varying emission (kLightVaryingEmission) have
// their own densities (backend.emitterPdfArea), and the light sample asks the
// backend for the emission at the sampled point (backend.emitterRadiance).

#include "types.h"

static const uint kLightSphere = 1u;
static const uint kLightRect = 2u;
static const uint kLightDisk = 3u;
static const uint kLightCylinder = 4u;
static const uint kLightDistant = 5u;
static const uint kLightPoint = 6u;
static const uint kLightTriangle = 7u;

// LightRecord.info.y
static const uint kLightCameraVisible = 1u;
static const uint kLightTextured = 2u;
static const uint kLightTwoSided = 4u;
// Triangles: the emission varies over the surface. radiance is unused: the
// backend evaluates the material at the sample (info.z: the primitive; p0.w:
// the placement (CPU) or instance (GPU) as float bits).
static const uint kLightVaryingEmission = 8u;
// Triangles: u and v hold the primitive's third and second vertex (placements
// that flip orientation).
static const uint kLightSwappedVertices = 16u;
// Analytic lights with UsdLuxShapingAPI shaping: lobes.z holds the index of
// their shaping block (as float bits; LightShaping).
static const uint kLightShaped = 32u;
// Spheres: an emissive analytic sphere of the scene's geometry
// (prism:paths:emissiveSphereNee). Next-event estimation samples it as a
// sphere light; camera and BSDF rays hit the geometry itself, so the record is
// never intersected as a light (crossedLights skips it) and BSDF hits weigh
// its emission against it through backend.emitterSphere.
static const uint kLightGeometric = 64u;
// Triangles of varying emission whose material's EDF is diffuse
// (Material::diffuseEmission): manifold next-event estimation evaluates
// their emission at its point along its own path. Kernels without
// PRISM_FEATURE_MNEE leave the constant out (unused constants change their
// -O0 SPIR-V).
#if !defined(__HLSL_VERSION) || !defined(PRISM_FEATURE_MNEE) || PRISM_FEATURE_MNEE
static const uint kLightDiffuseEmission = 128u;
#endif
// A light of the approximate preview (PreviewLights, light_table.h) whose
// connections trace no shadow ray: the dome's directions but the brightest.
static const uint kLightPreviewUnshadowed = 256u;
// backend.emitterSphere: the hit is not an emissive sphere of the light table.
static const uint kNoEmitterSphere = 0xffffffffu;

static const uint kLightTextureNone = 0xffffffffu;

// World-space light. Field use by type:
//   sphere    p0 center, w radius
//   rect      p0 center; u, v half extents (local X, Y); n emitting normal (-Z)
//   disk      p0 center; u, v radius vectors (local X, Y); n emitting normal (-Z)
//   cylinder  p0 center; u half length along the axis (local X); v radius vector (local Y)
//   distant   n direction the light travels (-Z); u.x 1 - cos of the half angle (0: parallel,
//             a delta light), u.w cos of the half angle
//   point     p0 position; radiance is the intensity
//   triangle  p0, u, v vertices; n front normal
// v.w is the area of area lights, n.w the selection probability, radiance
// the emitted radiance (irradiance for a parallel distant light); radiance.w
// is 1 + the index of the shadow-link category bit (0: every surface casts
// shadows). lobes holds the UsdLux diffuse (x) and specular (y) multipliers:
// the light as diffuse and as glossy BSDF lobes see it (1 for triangles);
// lobes.z the shaping block of kLightShaped lights.
struct LightRecord {
    uint4 info;      // x: type, y: flags, z: texture (rect), w: light-link category bit (0: all)
    float4 p0;
    float4 u;
    float4 v;
    float4 n;
    float4 radiance;
    float4 lobes;
};

struct LightSample {
    float3 wi;
    float3 radiance;
    float pdf;       // solid angle, without the selection probability; 1 for delta lights
    float distance;  // to the sampled point; infinity for distant lights
    bool delta;
    bool valid;
};

// A BSDF or camera ray crossing an analytic light.
struct LightHit {
    bool hit;
    float t;
    float3 radiance;
    float pdf;       // solid angle density of sampling this point (see intersectLight)
};

inline float3 xyz(float4 v) { return float3(v.x, v.y, v.z); }

inline uint shadowLinkBit(LightRecord light)
{
    return light.radiance.w >= 1.0f ? (1u << (uint(light.radiance.w) - 1u)) : 0u;
}

inline LightSample invalidLightSample()
{
    const LightSample s = {(float3)0.0f, (float3)0.0f, 0.0f, 0.0f, false, false};
    return s;
}

inline LightHit noLightHit()
{
    const LightHit h = {false, 0.0f, (float3)0.0f, 0.0f};
    return h;
}

inline bool isDeltaLight(LightRecord light)
{
    return light.info.x == kLightPoint || (light.info.x == kLightDistant && !(light.u.x > 0.0f));
}

#include "light_sampling.h"

// Alias table over the light table's entries: x the probability of keeping
// the column, y its alias (as float bits), z the entry's selection
// probability. Picks an entry with one uniform number.
struct LightPick {
    uint index;
    float pmf;
};

#include "light_shaping.h"
