// One MDL material program as a Metal visible function on the SPIRV-Cross
// path (PRISM_METAL_SHADER_PATH=spirv-cross): DXC (SPIR-V) and SPIRV-Cross
// translate it alone, the host wraps prism_material_entry in a [[visible]]
// function (metal_spirv_cross.cpp MaterialFunctionMsl), compiles it to a
// binary function and links it into the compute kernel's pipeline (kernel.hlsl
// with PRISM_CALL_MATERIALS and PRISM_MATERIAL_FUNCTIONS), which calls it
// through its visible function table. The body is gpu/metal/material_callable.hlsl's;
// keep the two in step. The compute entry below only gives SPIR-V an entry
// point: its call buffer (the table's entry) is never bound.

// The program's own shader: no dispatch of the thin walls' programs
// (GpuBackend::thinSample is its caller's).
#define PRISM_MATERIAL_CALLABLE 1
// Manifold next-event estimation and the caustic light paths run in the
// integrator's shader, not in a called program: left out, the program's code
// is the same as without them.
#ifdef PRISM_FEATURE_MNEE
#undef PRISM_FEATURE_MNEE
#endif
#define PRISM_FEATURE_MNEE 0
#ifdef PRISM_FEATURE_CAUSTIC_PASS
#undef PRISM_FEATURE_CAUSTIC_PASS
#endif
#define PRISM_FEATURE_CAUSTIC_PASS 0
#include "shared/prism_gpu_types.h"
#include "integrator/path_tracer.h"
#include "resources.hlsl"
#include "gpu/accessors.hlsl"
#include "gpu/geometry.hlsl"
#include "gpu/material/mdl_types.hlsl"
#include "gpu/material/mdl_runtime.hlsl"
//@PRISM_MDL_CODE@
#include "gpu/gpu_backend.hlsl"

[noinline] void prism_material_entry(inout MaterialCall call)
{
#ifdef PRISM_SHADER_SALT
    if (call.material == PRISM_SHADER_SALT) return; // never: makes the code unique (cold-compile measurements)
#endif
    const GpuMaterial material = gpu_material(call.material);
#ifdef PRISM_DISPERSIVE_PROGRAMS
    // Before the MDL init: the path's wavelength, which the program's IOR reads.
    g_prism_dispersion_wavelength = materialCallWavelength(call);
#endif
#ifdef PRISM_MATERIAL_CALL_EVALUATE
    GpuShading shading;
    shading.surface = materialCallSurface(call);
    shading.material = call.material;
    gpu_mdl_init_shading(shading, material);
    GpuBackend backend;
    backend.rng.state = call.rng; // evaluations draw no random numbers
    // shade's evaluation loop: one call site (DXC inlines each call). The
    // sample part's answer in the payload says what to evaluate.
    bool light, second, lobes;
    materialCallEvaluations(call.flags, light, second, lobes);
    BsdfEvaluation lightEvaluation = invalidBsdfEvaluation();
    BsdfEvaluation secondEvaluation = invalidBsdfEvaluation();
    float3 sampleDiffuse = (float3)0.0f;
#ifdef PRISM_FUSED_LIGHTS
    [loop] for (uint pass = 0u; pass < 3u; ++pass) {
        if (!(pass == 0u ? light : pass == 1u ? second : lobes)) continue;
        const float3 wi = pass == 0u ? call.lightWi : pass == 1u ? call.secondWi : materialCallSampledWi(call);
        const uint pdfFlag = pass == 0u ? kMaterialCallLightPdf : pass == 1u ? kMaterialCallSecondPdf : 0u;
        const bool density = (call.flags & pdfFlag) != 0u;
#else
    [loop] for (uint pass = light ? 0u : 1u; pass < (lobes ? 2u : 1u); ++pass) {
        const float3 wi = pass == 0u ? call.lightWi : materialCallSampledWi(call);
        const bool density = pass == 0u && (call.flags & kMaterialCallLightPdf) != 0u;
#endif
        const BsdfEvaluation e = backend.evaluate(shading, wi, call.outsideIor, density);
        if (pass == 0u) lightEvaluation = e;
#ifdef PRISM_FUSED_LIGHTS
        else if (pass == 1u) secondEvaluation = e;
#endif
        else sampleDiffuse = diffuseFraction(e);
    }
    storeMaterialEvaluation(call, lightEvaluation, secondEvaluation, sampleDiffuse);
#else
    if ((call.flags & kMaterialCallModeMask) == kMaterialCallCutout) {
        call.dpdx.x = gpu_mdl_cutout_opacity(materialCallSurface(call), material); // materialCallPdf
        return;
    }
    GpuShading shading;
    shading.surface = materialCallSurface(call);
    shading.material = call.material;
    gpu_mdl_init_shading(shading, material);
    if ((call.flags & kMaterialCallEmitted) != 0u) {
        call.d = gpu_mdl_emitter_emission(shading.surface, material, shading.state); // materialCallEmission
        return;
    }
    GpuBackend backend;
    backend.rng.state = call.rng;
#ifdef PRISM_MATERIAL_CALL_WHOLE
    MaterialQuery query;
    query.xi = call.xi;
    query.lightWi = call.lightWi;
    query.evaluateLight = (call.flags & kMaterialCallEvaluateLight) != 0u;
    query.lightPdf = (call.flags & kMaterialCallLightPdf) != 0u;
#ifdef PRISM_FUSED_LIGHTS
    query.secondWi = call.secondWi;
    query.evaluateSecond = (call.flags & kMaterialCallEvaluateSecond) != 0u;
    query.secondPdf = (call.flags & kMaterialCallSecondPdf) != 0u;
#endif
    query.evaluateOnly = (call.flags & kMaterialCallEvaluateOnly) != 0u;
    query.lobes = (call.flags & kMaterialCallLobes) != 0u;
    query.outsideIor = call.outsideIor;
    const MaterialResult result = backend.shade(shading, query);
    storeMaterialResult(call, result);
    call.flags |= kMaterialCallEvaluated;
#else
    // shade's sample and medium; the evaluations are the evaluate part's.
    MaterialResult result;
    result.sample = backend.sample(shading, call.xi, call.outsideIor);
    result.light = invalidBsdfEvaluation();
#ifdef PRISM_FUSED_LIGHTS
    result.second = invalidBsdfEvaluation();
#endif
    result.medium = noMedium();
    result.interior = false;
    result.ior = 1.0f;
    if (entersMedium(result.sample, shading.surface.front_face)) {
        result.medium = backend.medium(shading);
        result.interior = backend.interior(shading, result.ior);
    }
    result.sampleDiffuse = (float3)0.0f;
    storeMaterialResult(call, result);
#endif
    call.rng = backend.rng.state;
#endif
}

[[vk::binding(kSlotTextureFeedback, 0)]] RWStructuredBuffer<MaterialCall> g_prism_call;

[numthreads(1, 1, 1)]
void main()
{
    MaterialCall call = g_prism_call[0];
    prism_material_entry(call);
    g_prism_call[0] = call;
}
