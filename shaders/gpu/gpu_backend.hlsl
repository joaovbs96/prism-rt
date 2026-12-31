// The GPU backend of the shared path tracer (shaders/integrator/path_tracer.h),
// for the Metal and Vulkan devices. It mirrors the CPU classes:
// SceneManager::prepareHit / prepareFootprint, the built-in Material classes,
// MDLMaterial and the Environment classes.
//
// Requires the resource accessors (resources.hlsl), gpu_trace (geometry.hlsl)
// and the MDL dispatch functions (prism_mdl_*) of the generated code.
//
// With PRISM_CALL_MATERIALS (the Vulkan ray tracing pipeline's raygen
// shader) there is no generated code: MDL programs are separate shaders,
// called through prism_call_material with a MaterialCall payload.

#pragma once

#include "gpu/material/material_call.hlsl"

float3 gpu_xyz(float4 v) { return float3(v.x, v.y, v.z); }

// Row-vector 3x3 transform stored as columns.
float3 gpu_transform(float3 v, float4 c0, float4 c1, float4 c2)
{
    return float3(dot(v, gpu_xyz(c0)), dot(v, gpu_xyz(c1)), dot(v, gpu_xyz(c2)));
}

bool gpu_filtered() { return (gpu_frame().settings.z & kFrameFiltered) != 0u; }

#include "gpu/gpu_hit.hlsl"
#include "gpu/gpu_textures.hlsl"

// ---------------------------------------------------------------------------
/// Built-in materials (material/builtin_materials.h: Diffuse, Emissive; hydra/fallback_material.h)
// ---------------------------------------------------------------------------

float3 gpu_random_unit_vector(inout Rng rng)
{
    float a = rng.next() * (2.0f * kPi);
    float z = (2.0f * rng.next()) - 1.0f;
    float r = sqrt(1.0f - (z * z));
    return float3(r * cos(a), r * sin(a), z);
}

bool gpu_is_near_zero(float3 v)
{
    return abs(v.x) < 1e-8f && abs(v.y) < 1e-8f && abs(v.z) < 1e-8f;
}

BsdfSample gpu_bsdf_sample_empty()
{
    BsdfSample s;
    s.wi = (float3)0.0f;
    s.color = (float3)0.0f;
    s.emission = (float3)0.0f;
    s.scattered = false;
    s.pdf = 0.0f;
    s.delta = false;
    s.null_event = false;
    s.transmitted = false;
    return s;
}

BsdfSample gpu_null_sample(SurfaceHit hit)
{
    BsdfSample s = gpu_bsdf_sample_empty();
    s.wi = hit.d;
    s.color = (float3)1.0f;
    s.scattered = true;
    s.delta = true;
    s.null_event = true;
    return s;
}

BsdfSample gpu_invalid_sample()
{
    BsdfSample s = gpu_bsdf_sample_empty();
    s.emission = float3(1.0f, 0.0f, 1.0f);
    return s;
}

// Diffuse::sample (cosine-like lobe n + random unit vector).
BsdfSample gpu_diffuse_sample(SurfaceHit hit, uint colorTexture, bool footprintColor,
                                           bool withPdf, inout Rng rng)
{
    BsdfSample s = gpu_bsdf_sample_empty();
    float3 wi = hit.n + gpu_random_unit_vector(rng);
    if (gpu_is_near_zero(wi)) wi = hit.n;
    s.wi = wi;
    s.color = gpu_texture3(colorTexture, hit, footprintColor);
    s.scattered = !isZero(wi);
    if (withPdf) s.pdf = max(0.0f, dot(hit.n, normalize(wi))) / kPi;
    return s;
}

BsdfSample gpu_legacy_sample(SurfaceHit hit, GpuMaterial material, inout Rng rng)
{
    uint kind = material.info.x;
    if (kind == kMaterialDiffuse) return gpu_diffuse_sample(hit, material.textures.x, true, true, rng);
    if (kind == kMaterialFallback) {
        const float opacity = gpu_fallback_opacity(hit, material);
        if (opacity < 1.0f && (opacity <= 0.0f || rng.next() >= opacity)) return gpu_null_sample(hit);
        BsdfSample s = gpu_diffuse_sample(hit, material.textures.x, true, true, rng);
        s.color = gpu_fallback_color(hit, material, s.color);
        return s;
    }
    if (kind == kMaterialEmissive) {
        BsdfSample s = gpu_bsdf_sample_empty();
        s.emission = gpu_texture3(material.textures.x, hit, true) * material.params.x;
        return s;
    }
    return gpu_invalid_sample();
}

#include "gpu/gpu_mdl_shading.hlsl"
#include "gpu/gpu_environment.hlsl"

// ---------------------------------------------------------------------------
// The backend interface of PathTracer
// ---------------------------------------------------------------------------

struct GpuBackend {
    Rng rng;
#if PRISM_FEATURE_DISPERSION && defined(PRISM_CALL_MATERIALS)
    // The path's wavelength (setDispersionWavelength), which shade hands the
    // callables of dispersive programs; set before every dispersive hit.
    float dispersionWavelength;
#endif
#if PRISM_FEATURE_SHADOW_CATCHER
    // The objects shadow rays meet (kBlockers*).
    uint blockers;
#endif

    // The weight of the path's texture lookups from here on (texture
    // streaming feedback); a no-op without streaming (Metal).
    void pathWeight(float3 throughput)
    {
#if defined(PRISM_TEXTURE_STREAMING) && PRISM_FEATURE_TEXTURE_FEEDBACK
        const float w = saturate(max(throughput.x, max(throughput.y, throughput.z)));
        g_prism_feedback_weight = uint(w * 256.0f + 0.5f);
#endif
    }

    GpuHit intersect(PathRay ray) { return gpu_intersect(ray, kMaskAll); }
#if PRISM_FEATURE_SHADOW_CATCHER
    // `mask` (kMaskOpaque or kMaskNonOpaque) of the instances `blockers` picks.
    uint blockerMask(uint mask)
    {
        return (blockers == kBlockersCatchers ? 0u : mask) | (blockers == kBlockersObjects ? 0u : mask * kMaskCatchers);
    }
    GpuHit intersectNonOpaque(PathRay ray) { return gpu_intersect(ray, blockerMask(kMaskNonOpaque)); }
    bool occludedByOpaque(PathRay ray) { return gpu_occluded_by_opaque(ray.ray, blockerMask(kMaskOpaque)); }
    bool shadowCatcher(GpuHit hit)
    {
        return (gpu_instance(hit.instanceIndex).info.y & kInstanceShadowCatcher) != 0u;
    }
#else
    GpuHit intersectNonOpaque(PathRay ray) { return gpu_intersect(ray, kMaskNonOpaque); }
    bool occludedByOpaque(PathRay ray) { return gpu_occluded_by_opaque(ray.ray); }
#endif
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
    bool onCurve(GpuHit hit)
    {
#if PRISM_FEATURE_CURVES
        return hit.curve;
#else
        return false;
#endif
    }
#endif
#if PRISM_FEATURE_CUTOUTS
    bool mayHaveCutouts() { return (gpu_frame().settings.z & kFrameCutouts) != 0u; }
#else
    bool mayHaveCutouts() { return false; }
#endif

    // Material::prepare
    GpuShading prepare(GpuHit hit)
    {
        PRISM_COST_START(costPrepare);
        const GpuMaterial material = gpu_material(hit.material);
        GpuShading shading;
        shading.surface = hit.surface;
        shading.material = hit.material;
#ifndef PRISM_CALL_MATERIALS
        if (material.info.x == kMaterialMdl) gpu_mdl_init_shading(shading, material);
#endif
        PRISM_COST_ADD(kCostPrepare, costPrepare);
        return shading;
    }

    BsdfSample sample(GpuShading shading, float4 xi, float outsideIor)
    {
        const GpuMaterial material = gpu_material(shading.material);
#ifndef PRISM_CALL_MATERIALS
        if (material.info.x == kMaterialMdl)
            return gpu_mdl_sample(shading.surface, material, shading.state, rng, xi, outsideIor);
#endif
        return gpu_legacy_sample(shading.surface, material, rng);
    }

    BsdfEvaluation evaluate(GpuShading shading, float3 wi, float outsideIor, bool misDensity)
    {
        const GpuMaterial material = gpu_material(shading.material);
#ifndef PRISM_CALL_MATERIALS
        if (material.info.x == kMaterialMdl)
            return gpu_mdl_evaluate(shading.surface, material, shading.state, wi, outsideIor, misDensity);
#endif
        BsdfEvaluation e = {(float3)0.0f, 0.0f, false, (float3)0.0f};
        if (material.info.x == kMaterialDiffuse || material.info.x == kMaterialFallback) {
            // Diffuse::evaluate
            const float cosine = max(0.0f, dot(shading.surface.n, normalize(wi)));
            float3 color = gpu_texture3(material.textures.x, shading.surface, true);
            if (material.info.x == kMaterialFallback) color = gpu_fallback_color(shading.surface, material, color);
            e.value = color * (cosine / kPi);
            e.diffuse = e.value;
            e.pdf = cosine / kPi;
            e.valid = cosine > 0.0f;
        }
        return e;
    }

    MediumCoefficients medium(GpuShading shading)
    {
#ifndef PRISM_CALL_MATERIALS
        const GpuMaterial material = gpu_material(shading.material);
        if (material.info.x == kMaterialMdl) return gpu_mdl_medium(material, shading.state);
#endif
        return noMedium();
    }

    // Whether the front face bounds an interior, and its IOR (MaterialResult).
    bool interior(GpuShading shading, out float ior)
    {
        ior = 1.0f;
#ifndef PRISM_CALL_MATERIALS
        const GpuMaterial material = gpu_material(shading.material);
        if (material.info.x == kMaterialMdl) return gpu_mdl_interior(material, shading.state, ior);
#endif
        return false;
    }

    uint mediumObject(GpuHit hit) { return mediumObjectId(hit.surface.instance, hit.surface.primitive, hit.sphere); }

#if PRISM_FEATURE_DISPERSION
    // MDL programs whose IOR reads the path's wavelength (kMaterialDispersive).
    bool dispersive(GpuHit hit)
    {
        const GpuMaterial material = gpu_material(hit.material);
        return material.info.x == kMaterialMdl && (material.info.w & kMaterialDispersive) != 0u;
    }
    // The megakernel's materials read it from the generated code's global
    // (GenerateSceneData), the callables from their payload (shade).
    void setDispersionWavelength(float micrometres)
    {
#ifdef PRISM_CALL_MATERIALS
        dispersionWavelength = micrometres;
#elif defined(PRISM_DISPERSIVE_PROGRAMS)
        g_prism_dispersion_wavelength = micrometres;
#endif
    }
#endif

    // The one call site of sample, evaluate and medium: each material's code
    // is inlined once. With PRISM_CALL_MATERIALS an MDL program runs the
    // same steps in its own two shaders, sample and medium in one, the
    // evaluations in the other (material_callable.hlsl).
    MaterialResult shade(GpuShading shading, MaterialQuery query)
    {
        MaterialResult result = shadeMaterial(shading, query);
#if PRISM_FEATURE_CURVES && !defined(PRISM_MATERIAL_CALLABLE)
        // Curves are thin: a ray never enters a medium through one (CpuBackend::shade).
        if (gpu_on_curve(shading.surface) && entersMedium(result.sample, shading.surface.front_face)) {
            result.medium = noMedium();
            result.interior = false;
            result.ior = 1.0f;
        }
#endif
        return result;
    }

    MaterialResult shadeMaterial(GpuShading shading, MaterialQuery query)
    {
#ifdef PRISM_CALL_MATERIALS
        const GpuMaterial callee = gpu_material(shading.material);
        if (callee.info.x == kMaterialMdl) {
            // The program's whole callable answers the query; a program split
            // in two answers the sample, then (when the answer needs it) its
            // evaluate part adds the evaluations to the payload: the same
            // arithmetic as below. Nothing else stays live across the calls.
            MaterialCall call = materialCall(shading.surface, shading.material, kMaterialCallShade);
            call.xi = query.xi;
            call.lightWi = query.lightWi;
            if (query.evaluateLight) call.flags |= kMaterialCallEvaluateLight;
            if (query.lightPdf) call.flags |= kMaterialCallLightPdf;
#ifdef PRISM_FUSED_LIGHTS
            call.secondWi = query.secondWi;
            if (query.evaluateSecond) call.flags |= kMaterialCallEvaluateSecond;
            if (query.secondPdf) call.flags |= kMaterialCallSecondPdf;
#endif
            if (query.evaluateOnly) call.flags |= kMaterialCallEvaluateOnly;
            if (query.lobes) call.flags |= kMaterialCallLobes;
            call.outsideIor = query.outsideIor;
            call.rng = rng.state;
            // Evaluate-only calls (further lights) follow the vertex's first
            // call without reordering again: with the compacting hint inside
            // scatterAtSurface's loop the NVIDIA driver crashed creating the
            // pipeline (motion_quad_static.usda).
            PRISM_COST_START(costReorder);
#if defined(PRISM_REORDER_MATERIALS) && defined(PRISM_REORDER_COMPACT)
            // One hint for every thread: no grouping by program; the
            // reorder refills warps whose paths have ended.
            if (!query.evaluateOnly) prism_reorder_thread(0u, 1u);
#elif defined(PRISM_REORDER_MATERIALS)
            // Threads that run the same program continue together.
            if (!query.evaluateOnly) prism_reorder_thread(callee.info.y, PRISM_REORDER_HINT_BITS);
#endif
            PRISM_COST_ADD(kCostReorder, costReorder);
#if PRISM_FEATURE_DISPERSION
            // A dispersive program refracts with the path's wavelength, which
            // each part's call carries.
            const bool dispersive = (callee.info.w & kMaterialDispersive) != 0u;
#endif
            // One call site for both parts (each CallShader site costs the
            // raygen shader stack): slot 2 x program, then 2 x program + 1.
            // An evaluate-only query runs the second slot only (a whole
            // program's callable fills both slots). The answer overwrites
            // the shading point in the payload, so before a split program's
            // evaluate part the sample part's answer is kept here and the
            // point packed again, with the sampled direction in xi.
#ifdef PRISM_FUSED_LIGHTS
            MaterialResult sampled = {noBsdfSample(), invalidBsdfEvaluation(), invalidBsdfEvaluation(), noMedium(),
                                      false, 1.0f, (float3)0.0f};
#else
            MaterialResult sampled = {noBsdfSample(), invalidBsdfEvaluation(), noMedium(), false, 1.0f,
                                      (float3)0.0f};
#endif
            bool evaluatePart = query.evaluateOnly;
            [loop] for (uint part = query.evaluateOnly ? 1u : 0u; part < 2u; ++part) {
                PRISM_COST_START(costCall);
#if PRISM_FEATURE_DISPERSION
                if (dispersive) setMaterialCallWavelength(call, dispersionWavelength);
#endif
                prism_call_material_slot(2u * callee.info.y + part, call);
                PRISM_COST_MATERIAL_PART(part, costCall);
                bool light, second, lobes;
                if (part == 1u || (call.flags & kMaterialCallEvaluated) != 0u ||
                    !materialCallEvaluations(call.flags, light, second, lobes))
                    break;
                // The sample part asks for its evaluate part.
                sampled = loadMaterialResult(call);
                evaluatePart = true;
                const uint answered = call.flags;
                const uint sampleRng = call.rng;
                call = materialCall(shading.surface, shading.material, kMaterialCallShade);
                call.flags = answered;
                call.rng = sampleRng;
                call.xi = float4(sampled.sample.wi, 0.0f);
                call.lightWi = query.lightWi;
#ifdef PRISM_FUSED_LIGHTS
                call.secondWi = query.secondWi;
#endif
                call.outsideIor = query.outsideIor;
            }
            rng.state = call.rng;
            if ((call.flags & kMaterialCallEvaluated) != 0u || !evaluatePart) return loadMaterialResult(call);
            // An evaluate part answered: the sample part's answer (none for an
            // evaluate-only query) with its evaluations.
            loadMaterialEvaluation(call, sampled);
            return sampled;
        }
#endif
        MaterialResult result;
        PRISM_COST_START(costSample);
        if (query.evaluateOnly) result.sample = noBsdfSample();
        else result.sample = sample(shading, query.xi, query.outsideIor);
        result.light = invalidBsdfEvaluation();
#ifdef PRISM_FUSED_LIGHTS
        result.second = invalidBsdfEvaluation();
#endif
        result.medium = noMedium();
        result.interior = false;
        result.ior = 1.0f;
        if (entersMedium(result.sample, shading.surface.front_face)) {
            result.medium = medium(shading);
            result.interior = interior(shading, result.ior);
        }
        result.sampleDiffuse = (float3)0.0f;
        PRISM_COST_ADD(kCostSample, costSample);
        // The BSDF towards the light sample, then (light lobes) the diffuse
        // part of the BSDF towards the sample. One call site in a loop: DXC
        // inlines every call, and a second one duplicated the code, and so the
        // SPIR-V, of large programs.
        // Each call works on its own copy of the shading point, so the order
        // does not matter.
        const bool light = evaluatesLight(query, result.sample);
        const bool lobes = query.lobes && result.sample.scattered && !result.sample.delta &&
                           !result.sample.null_event;
        PRISM_COST_START(costEvaluate);
#ifdef PRISM_FUSED_LIGHTS
        const bool second = evaluatesSecond(query, result.sample);
        [loop] for (uint pass = 0u; pass < 3u; ++pass) {
            if (!(pass == 0u ? light : pass == 1u ? second : lobes)) continue;
            const float3 wi = pass == 0u ? query.lightWi : pass == 1u ? query.secondWi : result.sample.wi;
            const bool density = pass == 0u ? query.lightPdf : pass == 1u && query.secondPdf;
#else
        [loop] for (uint pass = light ? 0u : 1u; pass < (lobes ? 2u : 1u); ++pass) {
            const float3 wi = pass == 0u ? query.lightWi : result.sample.wi;
            const bool density = pass == 0u && query.lightPdf;
#endif
            const BsdfEvaluation e = evaluate(shading, wi, query.outsideIor, density);
            if (pass == 0u) result.light = e;
#ifdef PRISM_FUSED_LIGHTS
            else if (pass == 1u) result.second = e;
#endif
            else result.sampleDiffuse = diffuseFraction(e);
        }
        PRISM_COST_ADD(kCostEvaluate, costEvaluate);
        return result;
    }

    bool supportsNee(GpuShading shading)
    {
        const uint kind = gpu_material(shading.material).info.x;
        return kind == kMaterialMdl || kind == kMaterialDiffuse || kind == kMaterialFallback;
    }

    // Material::reflectionOnly: the Lambertian built-ins, and MDL programs
    // whose BSDF only reflects (kMaterialReflectionOnly).
    bool reflectionOnly(GpuShading shading)
    {
        const GpuMaterial material = gpu_material(shading.material);
        if (material.info.x == kMaterialDiffuse || material.info.x == kMaterialFallback) return true;
        return material.info.x == kMaterialMdl && (material.info.w & kMaterialReflectionOnly) != 0u;
    }

    bool provenOpaque(GpuHit hit)
    {
        const GpuMaterial material = gpu_material(hit.material);
        if (material.info.x == kMaterialFallback)
            return material.params.x >= 1.0f && (material.info.w & kMaterialPrimvarOpacity) == 0u;
        if (material.info.x == kMaterialMdl)
            return (material.info.w & kMaterialConstantCutout) != 0u && material.params.w >= 1.0f &&
                   (material.info.w & kMaterialThinWall) == 0u;
        return false;
    }

#if PRISM_FEATURE_THIN_WALLS || PRISM_FEATURE_MNEE
    bool thinTransmissive(GpuHit hit)
    {
        const GpuMaterial material = gpu_material(hit.material);
        return material.info.x == kMaterialMdl && (material.info.w & kMaterialThinWall) != 0u;
    }

    // The wall's BSDF sampled towards -hit.surface.d at xi (thinTransmissive
    // materials only). Called programs answer it as a
    // shade query with nothing to evaluate (their sample part), so the
    // callables need no code of their own for it; the megakernel reaches the
    // thin walls' programs only (gpu_mdl_thin_sample).
    BsdfSample thinSample(GpuHit hit, float4 xi)
    {
        const GpuMaterial material = gpu_material(hit.material);
        SurfaceHit surface = hit.surface;
#ifdef PRISM_CALL_MATERIALS
        MaterialCall call = materialCall(surface, hit.material, kMaterialCallShade);
        call.xi = xi;
        call.rng = rng.state;
        prism_call_material(material.info.y, call);
        rng.state = call.rng;
        return loadMaterialResult(call).sample;
#elif !defined(PRISM_MATERIAL_CALLABLE)
        return gpu_mdl_thin_sample(surface, material, rng, xi);
#else
        return gpu_bsdf_sample_empty(); // a called program's own shader: shadow rays are its caller's
#endif
    }
#endif

#if PRISM_FEATURE_MNEE
    // Manifold next-event estimation (shaders/integrator/mnee.h): the frame's
    // switch (kFrameMnee), the material's smooth-glass IOR
    // (kMaterialSmoothGlass, GpuMaterial::textures2.x), and the hit's surface
    // to first order (CpuBackend::surfaceFrame: triangles only).
    bool mneeEnabled() { return (gpu_frame().settings.z & kFrameMnee) != 0u; }
    // Whether the segment of an MNEE seed (tnear to tfar) meets a box around
    // MNEE's glass (CpuBackend::mneeMayMeetGlass; GpuFrame::mnee), or the
    // boxes are unknown. A slab bound is taken only when it compares past the
    // current one, so a NaN bound (an origin on a face and a direction
    // component whose inverse overflows) leaves it, as std::max and std::min
    // do on the CPU; a ray with a NaN may meet glass.
    bool mneeMayMeetGlass(PathRay ray)
    {
        const uint4 boxes = gpu_frame().mnee;
        if (boxes.z == 0u) return true;
        const float3 o = ray.ray.origin;
        const float3 d = ray.ray.direction;
        if (any(isnan(o)) || any(isnan(d)) || isnan(ray.ray.tnear) || isnan(ray.ray.tfar)) return true;
        for (uint b = 0u; b < boxes.y; ++b) {
            const float3 lo = gpu_light_alias(boxes.x + 2u * b).xyz;
            const float3 hi = gpu_light_alias(boxes.x + 2u * b + 1u).xyz;
            float t0 = ray.ray.tnear;
            float t1 = ray.ray.tfar;
            [unroll] for (uint a = 0u; a < 3u; ++a) {
                if (d[a] == 0.0f) {
                    if (o[a] < lo[a] || o[a] > hi[a]) t1 = -infinity();
                    continue;
                }
                const float inv = 1.0f / d[a];
                float enter = (lo[a] - o[a]) * inv;
                float leave = (hi[a] - o[a]) * inv;
                if (enter > leave) {
                    const float swap = enter;
                    enter = leave;
                    leave = swap;
                }
                if (t0 < enter) t0 = enter;
                if (leave < t1) t1 = leave;
            }
            if (t0 <= t1) return true;
        }
        return false;
    }

    float smoothGlassIor(GpuHit hit)
    {
        const GpuMaterial material = gpu_material(hit.material);
        return material.info.x == kMaterialMdl && (material.info.w & kMaterialSmoothGlass) != 0u
                   ? asfloat(material.textures2.x)
                   : 0.0f;
    }

    bool emitterTwoSided(GpuHit hit) { return gpu_material(hit.material).emitter.y > 0.0f; }

    // A hit emissive triangle MNEE connects to: constant emission (the
    // material's density), or varying (the instance's per-primitive
    // densities) through a diffuse EDF.
    bool emitterMnee(GpuHit hit)
    {
        if (!hit.sphere) {
            const uint densities = gpu_instance(hit.instanceIndex).emitters.x;
            if (densities != kInstanceNoEmitters &&
                asfloat(gpu_primitive_material(densities + hit.surface.primitive)) != 0.0f)
                return (gpu_material(hit.material).info.w & kMaterialDiffuseEmission) != 0u;
        }
        return true;
    }

    MneeFrame surfaceFrame(GpuHit hit)
    {
        if (!hit.surface.valid || hit.sphere) return invalidMneeFrame();
#if PRISM_FEATURE_CURVES
        if (hit.curve) return invalidMneeFrame();
#endif
        const GpuInstance inst = gpu_instance(hit.instanceIndex);
        const uint i0 = hit.surface.vertex0;
        const uint i1 = hit.surface.vertex1;
        const uint i2 = hit.surface.vertex2;
        const float3 p0 = gpu_position(i0);
        const GpuPrototype proto = gpu_prototype(inst.info.x);
        const float3 n0 = gpu_vertex_normal(proto, i0);
        const float3 n1 = gpu_vertex_normal(proto, i1);
        const float3 n2 = gpu_vertex_normal(proto, i2);
        const float u = hit.surface.bary_u;
        const float v = hit.surface.bary_v;
        MneeFrame f;
        f.dpdu = gpu_position(i1) - p0;
        f.dpdv = gpu_position(i2) - p0;
        float3 normal = n0 * (1.0f - u - v) + n1 * u + n2 * v;
        float3 du = n1 - n0;
        float3 dv = n2 - n0;
        if ((inst.info.y & kInstancePlacement) != 0u) {
            f.dpdu = gpu_transform(f.dpdu, inst.tangentColumns[0], inst.tangentColumns[1], inst.tangentColumns[2]);
            f.dpdv = gpu_transform(f.dpdv, inst.tangentColumns[0], inst.tangentColumns[1], inst.tangentColumns[2]);
            normal = gpu_transform(normal, inst.normalColumns[0], inst.normalColumns[1], inst.normalColumns[2]);
            du = gpu_transform(du, inst.normalColumns[0], inst.normalColumns[1], inst.normalColumns[2]);
            dv = gpu_transform(dv, inst.normalColumns[0], inst.normalColumns[1], inst.normalColumns[2]);
        }
        const float len = length(normal);
        if (!(len > 0.0f) || !isfinite(len)) return invalidMneeFrame();
        f.n = normal / len;
        if (dot(f.n, hit.surface.n) < 0.0f) {
            f.n = -f.n;
            du = -du;
            dv = -dv;
        }
        f.dndu = (du - f.n * dot(f.n, du)) / len;
        f.dndv = (dv - f.n * dot(f.n, dv)) / len;
        f.valid = true;
        return f;
    }
#endif

    float cutoutOpacity(GpuHit hit)
    {
        const GpuMaterial material = gpu_material(hit.material);
        if (material.info.x == kMaterialFallback) return gpu_fallback_opacity(hit.surface, material);
        if (material.info.x != kMaterialMdl) return 1.0f;
        if ((material.info.w & kMaterialConstantCutout) != 0u) return material.params.w;
        // Only programs with a varying cutout get here.
#ifdef PRISM_CALL_MATERIALS
        MaterialCall call = materialCall(hit.surface, hit.material, kMaterialCallCutout);
        prism_call_material(material.info.y, call);
        return materialCallPdf(call);
#else
        return gpu_mdl_cutout_opacity(hit.surface, material);
#endif
    }

    // All domes together (CompositeEnvironment): radiance sums, sampling
    // picks one by its selection probability and returns the mixture density.
    float3 environmentRadiance(float3 direction, float angularRadius)
    {
#if PRISM_FEATURE_MULTIPLE_DOMES
        const uint count = gpu_environment_count();
#else
        const uint count = 1u; // one dome
#endif
        float3 sum = gpu_environment_radiance(gpu_environment(0u), direction, angularRadius);
        for (uint i = 1u; i < count; ++i)
            sum += gpu_environment_radiance(gpu_environment(i), direction, angularRadius);
        return sum;
    }

    EnvironmentLightSample sampleEnvironment(float4 u, float angularRadius)
    {
#if PRISM_FEATURE_MULTIPLE_DOMES
        const uint count = gpu_environment_count();
#else
        const uint count = 1u; // one dome
#endif
        if (count == 1u) return gpu_environment_sample(gpu_environment(0u), u, angularRadius);
        uint chosen = count - 1u;
        float start = 0.0f;
        for (uint i = 0u; i < count; ++i) {
            const float w = gpu_environment(i).selection.x;
            if (u.x < start + w || i + 1u == count) {
                chosen = i;
                break;
            }
            start += w;
        }
        const float w = gpu_environment(chosen).selection.x;
        float4 rescaled = u;
        if (w > 0.0f) rescaled.x = clamp((u.x - start) / w, 0.0f, 0.99999994f);
        EnvironmentLightSample s = gpu_environment_sample(gpu_environment(chosen), rescaled, angularRadius);
        s.radiance = environmentRadiance(s.wi, angularRadius);
        s.pdf = environmentPdf(s.wi);
        return s;
    }

    float environmentPdf(float3 direction)
    {
#if PRISM_FEATURE_MULTIPLE_DOMES
        const uint count = gpu_environment_count();
#else
        const uint count = 1u; // one dome
#endif
        if (count == 1u) return gpu_environment_pdf(gpu_environment(0u), direction);
        float pdf = 0.0f;
        for (uint i = 0u; i < count; ++i) {
            const GpuEnvironment env = gpu_environment(i);
            if (env.selection.x > 0.0f) pdf += env.selection.x * gpu_environment_pdf(env, direction);
        }
        return pdf;
    }

    uint lightCount() { return gpu_frame().lights.x; }
#if PRISM_FEATURE_ANALYTIC_LIGHTS
    uint analyticLightCount() { return gpu_frame().lights.y; }
#else
    uint analyticLightCount() { return 0u; }
#endif
    LightRecord light(uint i) { return gpu_light(i); }
    float4 lightAlias(uint i) { return gpu_light_alias(i); }
    float3 lightTexture(uint image, float2 st)
    {
        if (image == kImageNone) return (float3)1.0f;
        return gpu_xyz(gpu_image_sample(image, st, float2(0.0f, 0.0f), float2(0.0f, 0.0f), 0u, 0u));
    }
#if PRISM_FEATURE_NEUTRAL_BACKDROP
    bool neutralBackdrop(GpuHit hit)
    {
        return (gpu_instance(hit.instanceIndex).info.y & kInstanceNeutralBackdrop) != 0u;
    }
#endif
#if PRISM_FEATURE_LIGHT_LINKING
    uint lightLinkMask(GpuHit hit)
    {
        if ((gpu_frame().settings.z & kFrameLightLinking) == 0u) return ~0u;
        return gpu_instance(hit.instanceIndex).links.x;
    }
    uint shadowLinkMask(GpuHit hit)
    {
        if ((gpu_frame().settings.z & kFrameLightLinking) == 0u) return ~0u;
        return gpu_instance(hit.instanceIndex).links.y;
    }
#else
    uint lightLinkMask(GpuHit hit) { return ~0u; }
    uint shadowLinkMask(GpuHit hit) { return ~0u; }
#endif

    float emitterPdfArea(GpuHit hit)
    {
        if (!hit.sphere) {
            const uint densities = gpu_instance(hit.instanceIndex).emitters.x;
            if (densities != kInstanceNoEmitters) {
                const float density = asfloat(gpu_primitive_material(densities + hit.surface.primitive));
                if (density != 0.0f) return density < 0.0f && !hit.surface.front_face ? 0.0f : abs(density);
            }
        }
        const GpuMaterial material = gpu_material(hit.material);
        if (!(material.emitter.x > 0.0f)) return 0.0f;
        if (material.emitter.y == 0.0f && !hit.surface.front_face) return 0.0f;
#if PRISM_FEATURE_CURVES
        // Curves are not in the light table.
        if (hit.curve) return 0.0f;
#endif
        return hit.sphere ? 0.0f : material.emitter.x;
    }
    // Emissive spheres of the light table: sphere instances find the record
    // of each primitive after the primitive material tables (ApplyLightTable).
    uint emitterSphere(GpuHit hit)
    {
        if (!hit.sphere) return kNoEmitterSphere;
        const uint records = gpu_instance(hit.instanceIndex).emitters.x;
        if (records == kInstanceNoEmitters) return kNoEmitterSphere;
        return gpu_primitive_material(records + hit.surface.primitive);
    }
    // Kernels of material sets with varying emission (some MDL program's
    // emission is evaluated by light samples) are compiled with
    // PRISM_VARYING_EMITTERS (the generated MDL code or the raygen shader
    // defines it); the others leave that code out entirely.
    bool varyingEmitters()
    {
#ifdef PRISM_VARYING_EMITTERS
        return true;
#else
        return false;
#endif
    }

    // The emission of a varying-emission triangle at a light sample: the
    // material at the hit `ray` makes there (CpuBackend).
    float3 emitterRadiance(LightRecord light, float2 barycentrics, PathRay ray, float distance)
    {
        GpuRawHit raw;
#if PRISM_FEATURE_CURVES
        raw.curveU = 0.0f;
        raw.curveNormal = (float3)0.0f;
#endif
        raw.hit = true;
        raw.instance = asuint(light.p0.w);
        raw.primitive = light.info.z;
        raw.t = distance;
        raw.barycentrics = barycentrics;
        raw.objectOrigin = (float3)0.0f;
        raw.objectDirection = (float3)0.0f;
        GpuHit hit = gpu_hit_from_raw(raw, ray);
        const GpuMaterial material = gpu_material(hit.material);
        float3 radiance = (float3)0.0f;
        if (material.info.x == kMaterialEmissive) {
            radiance = gpu_texture3(material.textures.x, hit.surface, true) * material.params.x;
        } else if (material.info.x == kMaterialMdl) {
#ifdef PRISM_CALL_MATERIALS
            MaterialCall call = materialCall(hit.surface, hit.material, kMaterialCallShade);
            call.flags |= kMaterialCallEmitted;
            prism_call_material(material.info.y, call);
            radiance = materialCallEmission(call);
#else
            radiance = gpu_mdl_emitter_radiance(hit.surface, material);
#endif
        }
        return float3(isfinite(radiance.x) ? max(0.0f, radiance.x) : 0.0f,
                      isfinite(radiance.y) ? max(0.0f, radiance.y) : 0.0f,
                      isfinite(radiance.z) ? max(0.0f, radiance.z) : 0.0f);
    }

#if PRISM_FEATURE_CAUSTIC_PASS
    // The caustic pass (shaders/integrator/caustic.h): the material's smooth
    // lobes (kMaterialSmoothLobes, GpuMaterial::textures2.y, z), its cutout
    // (Material::noCutout), the light table's caustic alias table
    // (GpuFrame::motion.y, z) and the film (motion.w). Light paths splat
    // into any pixel: the host resolves only the pixels of the round.
    bool causticSmoothLobes(GpuHit hit)
    {
        const GpuMaterial material = gpu_material(hit.material);
        return material.info.x == kMaterialMdl && (material.info.w & kMaterialSmoothLobes) != 0u;
    }
    float causticIor(GpuHit hit)
    {
        const GpuMaterial material = gpu_material(hit.material);
        return material.info.x == kMaterialMdl && (material.info.w & kMaterialSmoothLobes) != 0u
                   ? asfloat(material.textures2.y)
                   : 0.0f;
    }
#if PRISM_FEATURE_DISPERSION
    // The same at the path's wavelength (micrometres; 0: none), for
    // dispersive materials (GpuMaterial::textures2.z).
    float causticIorAt(GpuHit hit, float wavelength)
    {
        const GpuMaterial material = gpu_material(hit.material);
        return material.info.x == kMaterialMdl && (material.info.w & kMaterialSmoothLobes) != 0u
                   ? dispersedIor(asfloat(material.textures2.y), asfloat(material.textures2.z), wavelength)
                   : 0.0f;
    }
#endif
    bool causticNoCutout(GpuHit hit)
    {
        const GpuMaterial material = gpu_material(hit.material);
        if (material.info.x == kMaterialFallback)
            return material.params.x >= 1.0f && (material.info.w & kMaterialPrimvarOpacity) == 0u;
        if (material.info.x == kMaterialMdl)
            return (material.info.w & kMaterialConstantCutout) != 0u && material.params.w >= 1.0f;
        return true;
    }
    // An emissive triangle of constant emission (no per-primitive densities).
    bool emitterCaustic(GpuHit hit)
    {
        if (hit.sphere) return false;
        const uint densities = gpu_instance(hit.instanceIndex).emitters.x;
        return densities == kInstanceNoEmitters ||
               asfloat(gpu_primitive_material(densities + hit.surface.primitive)) == 0.0f;
    }
    uint causticLightCount() { return asuint(gpu_frame().motion.z); }
    float4 causticAlias(uint i) { return gpu_light_alias(asuint(gpu_frame().motion.y) + i); }
#if PRISM_FEATURE_CAUSTIC_AIM
    // Where its light paths are aimed at (GpuFrame::mnee.w).
    float4 causticAimEntry(uint i) { return gpu_light_alias(gpu_frame().mnee.w + i); }
    uint causticAimTargets() { return gpu_frame().mnee.w != 0u ? asuint(causticAimEntry(0u).x) : 0u; }
#endif
#if PRISM_FEATURE_CAUSTIC_SUN
    uint causticSunList() { return gpu_frame().mnee.w != 0u ? asuint(causticAimEntry(0u).w) : 0u; }
#endif
    bool causticTraced(uint pixel) { return true; }
    void causticSplat(uint pixel, float3 value) { gpu_caustic_splat(asuint(gpu_frame().motion.w), pixel, value, rng.next()); }
#if !PRISM_FEATURE_MNEE
    bool emitterTwoSided(GpuHit hit) { return gpu_material(hit.material).emitter.y > 0.0f; }
#endif
#if !PRISM_FEATURE_DISPERSION
    bool dispersive(GpuHit hit) { return false; }
#endif
#endif

    int maxDepth() { return int(gpu_frame().settings.x); }
    int rouletteDepth() { return int(gpu_frame().settings.y); }
    bool environmentMis() { return (gpu_frame().settings.z & kFrameEnvironmentMis) != 0u; }
#if PRISM_FEATURE_LIGHT_LOBES
    bool lightLobes() { return (gpu_frame().settings.z & kFrameLightLobes) != 0u; }
#else
    bool lightLobes() { return false; }
#endif

    // The domes' radiance as diffuse and as glossy lobes see it.
    EnvironmentLobes environmentLobes(float3 direction, float angularRadius)
    {
        EnvironmentLobes result;
        result.diffuse = (float3)0.0f;
        result.specular = (float3)0.0f;
#if PRISM_FEATURE_MULTIPLE_DOMES
        const uint count = gpu_environment_count();
#else
        const uint count = 1u; // one dome
#endif
        for (uint i = 0u; i < count; ++i) {
            const GpuEnvironment env = gpu_environment(i);
            const float3 radiance = gpu_environment_radiance(env, direction, angularRadius);
            result.diffuse += radiance * env.selection.y;
            result.specular += radiance * env.selection.z;
        }
        return result;
    }

#if PRISM_FEATURE_VOLUMES
    uint volumeCount() { return gpu_volume_word(kVolumeWordCount); }
    VolumeRecord volume(uint i) { return gpu_volume_record(i); }
    float volumeDensity(uint i, float3 index) { return gpu_volume_density(i, index); }
    float volumeMajorant(uint i, uint cell) { return gpu_volume_majorant(i, cell); }
    float3 volumeTable(uint i, uint node, uint column) { return gpu_volume_table(i, node, column); }
#if PRISM_FEATURE_VOLUME_MATERIALS
    uint volumeEmissionCount() { return gpu_volume_word(kVolumeWordEmissionCount); }
#else
    uint volumeEmissionCount() { return 0u; }
#endif
    bool volumeStepsLeft(uint steps) { return gpu_volume_steps_left(); }
    void volumeStepCap() { gpu_volume_count(kVolumeWordStepCaps); }
    void volumeMajorantMiss() { gpu_volume_count(kVolumeWordMajorantMisses); }
    void volumeEventCap() { gpu_volume_count(kVolumeWordEventCaps); }
    int maxVolumeDepth() { return int(gpu_volume_word(kVolumeWordMaxDepth)); }
#endif
};
