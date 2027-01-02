#pragma once

// The shading normal a material sets (a normal map, bump), adapted to the
// view: the renderer's side of MDL's adapt_normal hook (backend option
// use_renderer_adapt_normal), which the material's init function calls before
// it sets the normal. Called by the CPU device's texture runtime
// (src/material/mdl/texture_runtime_vtable.cpp) and the GPU programs
// (shaders/gpu/material/mdl_runtime.hlsl). Compiled as C++ (after
// shaders/integrator/cpp/hlsl_math.h) and as HLSL: types.h's common subset.
//
// A mapped normal may face away from the viewer near silhouettes, or mirror
// the view below the geometric surface; the BSDFs then reflect nothing and
// the point shades black. Such a normal is bent towards the geometric one,
// just enough that the view's mirror direction lies above the surface (the
// approach of Keller et al. 2017, "The Iray Light Transport Simulation and
// Rendering System", section on shading normals): the new normal is the half
// vector of the view and that mirror direction lifted to a small elevation.
// A normal that needs no change is returned unchanged.
//
// n: the material's normal; ng: the geometric normal; wo: the unit direction
// towards the viewer (the ray's origin). All in the same space.
//
// The BSDFs orient both normals to the viewer's side of the geometric normal
// (libbsdf's get_oriented_normals); a state whose geometric normal faces away
// (a mesh whose winding disagrees with its authored normals) is adapted in
// that oriented frame and returned in its own.
inline float3 adaptShadingNormal(float3 n, float3 ng, float3 wo)
{
    float cosView = dot(wo, ng);
    const float side = cosView < 0.0f ? -1.0f : 1.0f;
    ng = (float3)side * ng;
    cosView = side * cosView;
    const float lengthSquared = dot(n, n);
    if (!(cosView > 0.0f) || !(lengthSquared > 0.0f)) return n;
    const float3 unit = n / (float3)(side * sqrt(lengthSquared));
    // The least elevation of the mirror direction: below the view's own, so
    // the bend never tilts past the geometric normal.
    const float lift = min(0.9f * cosView, 0.01f);
    const float cosMapped = dot(wo, unit);
    const float3 mirror = (float3)(2.0f * cosMapped) * unit - wo;
    const float cosMirror = dot(mirror, ng);
    if (cosMapped > 0.0f && cosMirror >= lift) return n;
    // The mirror direction's azimuth around ng (else the view's opposite),
    // at elevation `lift`.
    float3 along = mirror - (float3)cosMirror * ng;
    float alongSquared = dot(along, along);
    if (!(alongSquared > 1e-12f)) {
        along = (float3)cosView * ng - wo;
        alongSquared = dot(along, along);
    }
    if (!(alongSquared > 1e-12f)) return (float3)side * ng;
    const float3 lifted = (float3)(sqrt(max(1.0f - lift * lift, 0.0f)) / sqrt(alongSquared)) * along +
        (float3)lift * ng;
    return (float3)side * normalize(wo + lifted);
}

// A mapped normal adapted against the interpolated normal (`shading`) or the
// triangle's (`ng`), whichever changes it less: a flat map keeps the smooth
// surface's look, one that restores the faces of a smoothed mesh keeps theirs.
// A loop, so that a GPU kernel, which inlines this at every lobe, holds one
// copy of adaptShadingNormal per lobe.
#ifndef PRISM_LOOP
#define PRISM_LOOP [loop]
#endif
inline float3 adaptMappedNormal(float3 n, float3 shading, float3 ng, float3 wo)
{
    float3 result = n;
    float least = 0.0f;
    PRISM_LOOP for (int surface = 0; surface < 2; ++surface) {
        const float3 adapted = adaptShadingNormal(n, surface == 0 ? shading : ng, wo);
        const float3 difference = adapted - n;
        const float change = dot(difference, difference);
        if (surface == 0 || change < least) {
            result = adapted;
            least = change;
        }
        if (!(least > 0.0f)) break;
    }
    return result;
}

// Whether a BSDF may pass light between k1 (the viewer) and k2: across its surface
// (normal n) only where they also lie on two sides of the triangle (ng). Else a lamp
// between the two surfaces shone, unshadowed, through the entry of subsurface media.
inline bool transmissionCrossesTriangle(float3 n, float3 ng, float3 k1, float3 k2)
{
    return dot(n, k1) * dot(n, k2) >= 0.0f || dot(ng, k1) * dot(ng, k2) < 0.0f;
}
