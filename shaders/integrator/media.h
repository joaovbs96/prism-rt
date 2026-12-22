#pragma once

// Media of the shared path tracer: the phase function, the random walks'
// limits, the boundary probes' parameters and the nested-dielectric stack.
// Included by path_tracer.h.

#include "types.h"
#include "lights.h"
#include "phase.h"

inline float component(float3 v, uint i) { return i == 0u ? v.x : (i == 1u ? v.y : v.z); }

// Random walks end after this many scattering events; past kLongWalkEvents
// roulette thins them out, so that few get there (walkSurvival).
static const int kMaxVolumeEvents = 16384;
static const int kLongWalkEvents = 1024;

// The channels' shares, relative to the largest, in the choice of the one that
// samples a free flight: the path's weight, so that its sum never grows inside.
inline float3 channelShares(float3 weight)
{
    const float3 w = float3(abs(weight.x), abs(weight.y), abs(weight.z));
    const float peak = maxComponent(w);
    return peak > 0.0f ? w / peak : (float3)1.0f;
}

// The channel at u of [0, 1), never one of share 0.
inline uint pickChannel(float3 shares, float u)
{
    const float x = u * (shares.x + shares.y + shares.z);
    if (x < shares.x) return 0u;
    if (x < shares.x + shares.y || !(shares.z > 0.0f)) return shares.y > 0.0f ? 1u : 0u;
    return 2u;
}

// The mean of v over that choice; 0 where only a vanishing share is left and
// a quotient by it could overflow.
inline float channelMean(float3 v, float3 shares)
{
    const float mean = dot(v, shares) / (shares.x + shares.y + shares.z);
    return mean > 1e-30f ? mean : 0.0f;
}

// Russian roulette's survival probability at a walk's scattering event `events`:
// no bound below 1, which would raise long walks' weights without limit.
inline float walkSurvival(float3 weight, int events)
{
    const float survival = clamp(maxComponent(weight), 0.05f, 1.0f);
    return events > kLongWalkEvents ? survival * (1.0f - 1.0f / float(events)) : survival;
}

// Next-event estimation of delta lights through an index-matched boundary
// (PathTracer::matchedBoundaryLights) connects every such light up to this
// many analytic lights, one picked uniformly above.
static const uint kMaxMatchedBoundaryLights = 8u;
// A transmission at least this sharp (BSDF density per steradian; or delta)
// can be index-matched: MaterialX reports a smooth lobe as a very narrow one.
static const float kMatchedBoundarySharpPdf = 1e4f;
// The IORs of an index-matched boundary differ by at most this. A relative
// IOR of 1 + e bends a ray that grazes the shading normal by up to
// sqrt(2 e), so 1 - cos of the deflection is at most e (twice that here, for
// the lobe's width): MaterialX's matched interfaces bend such rays by up to
// 0.7 degrees, where an interpolated normal is perpendicular to the ray.
static const float kMatchedBoundaryIor = 1e-4f;
static const float kMatchedBoundaryDeflection = 2e-4f;

// A medium's extinction coefficient, and whether it scatters. Kernels for
// scenes whose scattering coefficients are all the constant zero
// (PRISM_FEATURE_MEDIUM_SCATTERING 0) read the absorption alone, the same
// values, so the scattering coefficient need not stay live.
inline float3 mediumExtinction(MediumCoefficients m)
{
#if PRISM_FEATURE_MEDIUM_SCATTERING
    return m.sigmaA + m.sigmaS;
#else
    return m.sigmaA;
#endif
}

inline bool mediumScatters(MediumCoefficients m)
{
#if PRISM_FEATURE_MEDIUM_SCATTERING
    return maxComponent(m.sigmaS) > 0.0f;
#else
    return false;
#endif
}

#if PRISM_FEATURE_MEDIUM_GUIDING
// Boundary probes (PathTracer::prepareProbes; prism:paths:mediumGuiding in
// docs/hydra.md). Inside a medium entered through a sharp interface, light from
// outside reaches a scattering event only through the narrow lobe that
// refracts it: next-event estimation at the exit finds almost nothing, and a
// walk reaches a small light only when its last direction happens to refract
// into it. At its first kGuideMaxEvents scattering events the walk forks a
// probe towards each analytic light (one picked by importance among more than
// kMaxProbeLights): a direction from the cone that refracts into the light
// through the boundary point found towards it (a planar interface there),
// traced to the boundary without scattering (weighted by the transmittance),
// through the exit vertex as any surface vertex but without next-event
// estimation, and the segment after it, where it gathers the analytic
// lights it crosses; then the walk goes on. The probes and the walk weight
// that light by the balance heuristic over their densities of the walk's
// direction (the walk's: the phase function times its probability of
// reaching the boundary), so the cones' approximations only change the
// noise. Next-event estimation at the walk's exit vertex, the environment
// and emissive surfaces after it stay the walk's alone.
//   kGuideSharpPdf     an entering transmission with at least this BSDF
//                      density (per steradian; or delta) marks the interface
//                      sharp (a rough one leaves next-event estimation at
//                      the exit enough)
//   kProbeScale        a probe is drawn with probability reach x this (at
//                      most 1), reach the walk's probability of reaching the
//                      boundary along the cone's axis: deep events seldom do
//   kGuideMinAngle     the cone's half angle is at least this (radians), and
//   kGuideAngleScale   the refracted half angle of the light's bounding
//                      sphere times this (the exit point and the boundary's
//                      curvature move it), at most kGuideMaxAngle
//   kProbeDimensions   probes draw from the sampler this many groups further
//                      per probe (white noise, apart from the walk's own)
static const float kGuideSharpPdf = 100.0f;
static const int kGuideMaxEvents = 8;
static const uint kMaxProbeLights = 3u;
static const float kProbeScale = 0.5f;
static const float kGuideMinAngle = 0.02f;
static const float kGuideAngleScale = 1.25f;
static const float kGuideMaxAngle = 1.0f;
static const uint kProbeDimensions = 1024u;

// A cone of walk directions towards a light through the boundary.
struct MediumGuide {
    float3 axis;
    float oneMinusCos; // of the half angle
    float reach;       // the walk's probability of reaching the boundary along axis
    bool valid;
};
#endif

// Nested dielectrics: the interiors
// a path is in, innermost last, each with the IOR its material had where
// the path entered. Priority-free: the most recently entered object owns a
// region where objects overlap, so an interface sits at the first surface
// the path meets; the back face of an enclosing object met inside a more
// recent one is a false interface, crossed unchanged. Fixed size and
// explicit fields (no dynamic indexing on the GPU); a full stack forgets its
// outermost entry. The path keeps the media of the innermost interior and of
// the one around it only (registers: a third level of nesting is rare and
// mostly clear glass); a deeper one is clear when the path gets back to it.
static const uint kMediumStackSize = 3u;

// PRISM_NESTED_DIELECTRICS 0 compiles a single medium instead:
// the GPU kernels of scenes without a material that can enter an interior
// (MDLMaterial::mayEnterInterior), whose callable material programs paid
// for the stack's registers. Same images there, since without nesting
// the stack makes the single medium's decisions.
#ifndef PRISM_NESTED_DIELECTRICS
#define PRISM_NESTED_DIELECTRICS 1
#endif

// The identity of the object a hit belongs to: its placement, and for
// analytic spheres batched in one geometry the sphere (bit 31 set).
inline uint mediumObjectId(uint instance, uint primitive, bool perPrimitive)
{
    return perPrimitive ? (0x80000000u | (hashCombine(instance, hashUint(primitive)) & 0x7fffffffu)) : instance;
}
