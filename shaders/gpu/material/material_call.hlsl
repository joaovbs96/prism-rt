// The payload of a material program called as a separate shader (Vulkan:
// callable shaders of the ray tracing pipeline, see
// src/device/vulkan/vulkan_material_calls.h). The caller packs the prepared
// shading point and the material query; the program answers with
// backend.shade's MaterialResult, the cutout opacity of a hit, or the
// emission of a light sample's point (kMaterialCallEmitted). A program split
// into sample and evaluate parts answers the MaterialResult in two calls
// (material_callable.hlsl).
//
// Only what the MDL state and the BSDF read travels: 49 words in and one for
// the path's wavelength and with PRISM_FUSED_LIGHTS three for the second light sample (212 bytes; 200 without). The answer overwrites the shading
// point's fields, which the callee has read by then and the caller does not
// read back: the payload's size, not the words a call touches, sets the cost
// of each call on NVIDIA (every added word costs time even when neither side
// reads it), so outputs get no words of their own.

#pragma once

static const uint kMaterialCallShade = 0u;   // MaterialResult for the query
static const uint kMaterialCallCutout = 1u;  // the hit's cutout opacity

// flags: inputs
static const uint kMaterialCallModeMask = 1u;
static const uint kMaterialCallFrontFace = 2u;
static const uint kMaterialCallFiltered = 4u;
static const uint kMaterialCallEvaluateLight = 8u;
static const uint kMaterialCallLightPdf = 1u << 29u; // MaterialQuery::lightPdf
// The second light sample (MaterialQuery::evaluateSecond, secondPdf).
static const uint kMaterialCallEvaluateSecond = 1u << 21u;
static const uint kMaterialCallSecondPdf = 1u << 23u;
// The query flags a split program's evaluate part needs besides the first light's.
#ifdef PRISM_FUSED_LIGHTS
static const uint kMaterialCallSecondFlags = kMaterialCallEvaluateSecond | kMaterialCallSecondPdf;
#else
static const uint kMaterialCallSecondFlags = 0u;
#endif
static const uint kMaterialCallLobes = 2048u;   // MaterialQuery::lobes
// Instead of shading: the emission toward the caller (`emission`), for light
// samples on triangles of varying emission (GpuBackend::emitterRadiance).
static const uint kMaterialCallEmitted = 1u << 24u;
// Output of a whole program's callable: the evaluations are done (no call of
// the evaluate part follows).
static const uint kMaterialCallEvaluated = 1u << 26u;
// MaterialQuery::evaluateOnly: the BSDF towards lightWi only (next-event
// estimation's further lights). Split programs run only their evaluate part.
static const uint kMaterialCallEvaluateOnly = 1u << 28u;
// In: the call carries the path's wavelength (setMaterialCallWavelength).
static const uint kMaterialCallDispersion = 1u << 22u;
// In: the shading point is on a curve (SurfaceHit::curve).
static const uint kMaterialCallCurve = 1u << 31u;
// The caller's texture feedback: on, and its path weight (9 bits from bit 12).
static const uint kMaterialCallFeedback = 1024u;
static const uint kMaterialCallFeedbackWeightShift = 12u;
static const uint kMaterialCallFeedbackWeightMask = 511u;
// flags: outputs
static const uint kMaterialCallScattered = 16u;
static const uint kMaterialCallDelta = 32u;
static const uint kMaterialCallNullEvent = 64u;
static const uint kMaterialCallTransmitted = 128u;
static const uint kMaterialCallLightValid = 256u;
static const uint kMaterialCallSecondValid = 1u << 25u;
static const uint kMaterialCallMediumValid = 512u;
static const uint kMaterialCallInterior = 1u << 27u;  // MaterialResult::interior
// The medium has two phase lobes: lobe 1's in bitangentSign, vertex0, vertex1.
static const uint kMaterialCallPhaseLobes = 1u << 30u;

struct MaterialCall {
    // In: the shading point (SurfaceHit fields the MDL state and BSDF read).
    // Out: the answer in the same words (the accessors below name them).
    float3 p;
    float3 o;
    float3 d;
    float3 n;
    float3 ng;
    float3 tangent;
    float3 dpdx;
    float3 dpdy;
    float4 uvFootprint;   // dudx, dvdx, dudy, dvdy
    float2 uv;
    float2 bary;
    float bitangentSign;
    uint vertex0;
    uint vertex1;
    uint vertex2;
    uint prototype;
    uint instanceRecord;  // per-instance primvars
    uint material;
    uint flags;
    uint rng;             // in and out: backend.rng
    // In: the query.
    float4 xi;
    float3 lightWi;
    float outsideIor;     // MaterialQuery::outsideIor
    // In: the path's wavelength (kMaterialCallDispersion).
    float wavelength;
#ifdef PRISM_FUSED_LIGHTS
    float3 secondWi;      // MaterialQuery::secondWi
#endif
};

// The answer (MaterialResult, or the opacity in `pdf` for kMaterialCallCutout,
// the emission for kMaterialCallEmitted) in the shading point's words. Light
// lobes (kMaterialCallLobes): the diffuse fractions of the light evaluation
// (diffuseFraction) and of the sample (sampleDiffuse), as six 16-bit unorms.
// Words: wi in p, color in o, emission in d, the light evaluation's value in
// n, sigmaA in ng, sigmaS in tangent, pdf, the light evaluation's pdf and g
// in dpdx, the IOR and two lobe words in dpdy, the third in uvFootprint.x; the
// second light's value in uvFootprint.yzw, its pdf in uv.x and its diffuse
// fraction in uv.y and bary.x.
float materialCallPdf(MaterialCall call) { return call.dpdx.x; }
float3 materialCallEmission(MaterialCall call) { return call.d; }
void setMaterialCallLobes(inout MaterialCall call, uint lobes0, uint lobes1, uint lobes2)
{
    call.dpdy.y = asfloat(lobes0);
    call.dpdy.z = asfloat(lobes1);
    call.uvFootprint.x = asfloat(lobes2);
}
uint3 materialCallLobes(MaterialCall call)
{
    return uint3(asuint(call.dpdy.y), asuint(call.dpdy.z), asuint(call.uvFootprint.x));
}
// A split program's evaluate part reads the sampled direction here: its
// caller packs the shading point again, and the BSDF sample point is no input
// of an evaluation.
float3 materialCallSampledWi(MaterialCall call) { return call.xi.xyz; }

uint packUnorm16x2(float a, float b)
{
    return uint(saturate(a) * 65535.0f + 0.5f) | (uint(saturate(b) * 65535.0f + 0.5f) << 16u);
}

float unpackUnorm16(uint word, uint shift) { return float((word >> shift) & 0xffffu) / 65535.0f; }

MaterialCall materialCall(SurfaceHit hit, uint material, uint mode)
{
    MaterialCall call;
    call.p = hit.p;
    call.o = hit.o;
    call.d = hit.d;
    call.n = hit.n;
    call.ng = hit.n_g;
    call.tangent = hit.tangent;
    call.dpdx = hit.dpdx;
    call.dpdy = hit.dpdy;
    call.uvFootprint = float4(hit.texture_footprint.dudx, hit.texture_footprint.dvdx, hit.texture_footprint.dudy,
                              hit.texture_footprint.dvdy);
    call.uv = float2(hit.u, hit.v);
    call.bary = float2(hit.bary_u, hit.bary_v);
    call.bitangentSign = hit.bitangent_sign;
    call.vertex0 = hit.vertex0;
    call.vertex1 = hit.vertex1;
    call.vertex2 = hit.vertex2;
    call.prototype = hit.prototype;
    call.instanceRecord = hit.instanceRecord;
    call.material = material;
    call.flags = mode | (hit.front_face ? kMaterialCallFrontFace : 0u) |
                 (hit.texture_footprint.filtered ? kMaterialCallFiltered : 0u);
#if PRISM_FEATURE_CURVES
    if (hit.curve) call.flags |= kMaterialCallCurve;
#endif
#if defined(PRISM_TEXTURE_STREAMING) && PRISM_FEATURE_TEXTURE_FEEDBACK
    if (g_prism_feedback != 0u)
        call.flags |= kMaterialCallFeedback | (g_prism_feedback_weight << kMaterialCallFeedbackWeightShift);
#endif
    call.rng = 0u;
    call.xi = (float4)0.0f;
    call.lightWi = (float3)0.0f;
    call.outsideIor = 1.0f;
    call.wavelength = 0.0f;
#ifdef PRISM_FUSED_LIGHTS
    call.secondWi = (float3)0.0f;
#endif
    return call;
}

// The shading point as the callee sees it; fields the payload does not
// carry are neutral (no MDL code or BSDF reads them).
SurfaceHit materialCallSurface(MaterialCall call)
{
    SurfaceHit hit;
    hit.valid = true;
    hit.p = call.p;
    hit.o = call.o;
    hit.d = call.d;
    hit.n = call.n;
    hit.n_g = call.ng;
    hit.tangent = call.tangent;
    hit.bitangent_sign = call.bitangentSign;
    hit.u = call.uv.x;
    hit.v = call.uv.y;
    hit.front_face = (call.flags & kMaterialCallFrontFace) != 0u;
    hit.t = 0.0f;
    hit.instance = 0u;
    hit.primitive = 0u;
    hit.offsetError = 0.0f;
    hit.ray_footprint = emptyFootprint();
    hit.texture_footprint.dudx = call.uvFootprint.x;
    hit.texture_footprint.dvdx = call.uvFootprint.y;
    hit.texture_footprint.dudy = call.uvFootprint.z;
    hit.texture_footprint.dvdy = call.uvFootprint.w;
    hit.texture_footprint.valid = true;
    hit.texture_footprint.fallback = false;
    hit.texture_footprint.filtered = (call.flags & kMaterialCallFiltered) != 0u;
    hit.dpdx = call.dpdx;
    hit.dpdy = call.dpdy;
    hit.bary_u = call.bary.x;
    hit.bary_v = call.bary.y;
    hit.vertex0 = call.vertex0;
    hit.vertex1 = call.vertex1;
    hit.vertex2 = call.vertex2;
    hit.prototype = call.prototype;
    hit.instanceRecord = call.instanceRecord;
#if PRISM_FEATURE_CURVES
    hit.curve = (call.flags & kMaterialCallCurve) != 0u;
#endif
    return hit;
}

// The path's wavelength (micrometres, dispersion.h) into a dispersive
// program's call, for each part.
void setMaterialCallWavelength(inout MaterialCall call, float micrometres)
{
    call.wavelength = micrometres;
    call.flags |= kMaterialCallDispersion;
}
// The wavelength a call carries; 0: none (the IOR's default).
float materialCallWavelength(MaterialCall call)
{
    return (call.flags & kMaterialCallDispersion) != 0u ? call.wavelength : 0.0f;
}

// The light lobes' words of an answer (kMaterialCallLobes).
void storeMaterialCallLobes(inout MaterialCall call, BsdfEvaluation light, float3 sampleDiffuse)
{
    if ((call.flags & kMaterialCallLobes) == 0u) return;
    const float3 fraction = diffuseFraction(light);
    setMaterialCallLobes(call, packUnorm16x2(fraction.x, fraction.y), packUnorm16x2(fraction.z, sampleDiffuse.x),
                         packUnorm16x2(sampleDiffuse.y, sampleDiffuse.z));
}

// The second light's evaluation in the answer.
void storeMaterialSecond(inout MaterialCall call, BsdfEvaluation second)
{
    call.uvFootprint.yzw = second.value;
    call.uv.x = second.pdf;
    if ((call.flags & kMaterialCallLobes) != 0u) {
        const float3 fraction = diffuseFraction(second);
        call.uv.y = asfloat(packUnorm16x2(fraction.x, fraction.y));
        call.bary.x = asfloat(packUnorm16x2(fraction.z, 0.0f));
    }
    call.flags = (call.flags & ~kMaterialCallSecondValid) | (second.valid ? kMaterialCallSecondValid : 0u);
}
BsdfEvaluation loadMaterialSecond(MaterialCall call)
{
    BsdfEvaluation second;
    second.value = call.uvFootprint.yzw;
    second.pdf = call.uv.x;
    second.valid = (call.flags & kMaterialCallSecondValid) != 0u;
    second.diffuse = (float3)0.0f;
    if ((call.flags & kMaterialCallLobes) != 0u) {
        const uint xy = asuint(call.uv.y);
        second.diffuse = second.value *
            float3(unpackUnorm16(xy, 0u), unpackUnorm16(xy, 16u), unpackUnorm16(asuint(call.bary.x), 0u));
    }
    return second;
}

// The answer of a whole program or a sample part, over the shading point:
// the callee has read it (materialCallSurface) before it answers.
void storeMaterialResult(inout MaterialCall call, MaterialResult result)
{
    call.p = result.sample.wi;
    call.o = result.sample.color;
    call.d = result.sample.emission;
    call.n = result.light.value;
    call.ng = result.medium.sigmaA;
    call.tangent = result.medium.sigmaS;
    call.dpdx = float3(result.sample.pdf, result.light.pdf, result.medium.g);
    call.dpdy.x = result.ior;
    storeMaterialCallLobes(call, result.light, result.sampleDiffuse);
    // The query's flags stay: a split program's caller passes them on to the
    // evaluate part with the shading point packed again.
    uint flags = call.flags & (kMaterialCallModeMask | kMaterialCallFrontFace | kMaterialCallFiltered |
                               kMaterialCallEvaluateLight | kMaterialCallLightPdf | kMaterialCallLobes |
                               kMaterialCallSecondFlags | kMaterialCallFeedback |
                               (kMaterialCallFeedbackWeightMask << kMaterialCallFeedbackWeightShift));
    if (result.sample.scattered) flags |= kMaterialCallScattered;
    if (result.sample.delta) flags |= kMaterialCallDelta;
    if (result.sample.null_event) flags |= kMaterialCallNullEvent;
    if (result.sample.transmitted) flags |= kMaterialCallTransmitted;
    if (result.light.valid) flags |= kMaterialCallLightValid;
    if (result.medium.valid) flags |= kMaterialCallMediumValid;
    if (result.interior) flags |= kMaterialCallInterior;
#if defined(PRISM_PHASE_LOBE_PROGRAMS) && PRISM_FEATURE_PHASE_LOBES
    if (result.medium.valid && result.medium.weight1 > 0.0f) {
        flags |= kMaterialCallPhaseLobes;
        call.bitangentSign = result.medium.g1;
        call.vertex0 = asuint(result.medium.alpha1);
        call.vertex1 = asuint(result.medium.weight1);
    }
#endif
    call.flags = flags;
#ifdef PRISM_FUSED_LIGHTS
    storeMaterialSecond(call, result.second);
#endif
}

// What a split program's evaluate part computes after its sample part
// answered `flags` (GpuBackend::shade's conditions): the BSDF towards the light
// sample, and (light lobes) towards the sampled direction. False: nothing.
bool materialCallEvaluations(uint flags, out bool light, out bool second, out bool lobes)
{
    const bool nullEvent = (flags & kMaterialCallNullEvent) != 0u;
    light = (flags & kMaterialCallEvaluateLight) != 0u && !nullEvent;
#ifdef PRISM_FUSED_LIGHTS
    second = (flags & kMaterialCallEvaluateSecond) != 0u && !nullEvent;
#else
    second = false;
#endif
    lobes = (flags & kMaterialCallLobes) != 0u && (flags & kMaterialCallScattered) != 0u &&
            (flags & kMaterialCallDelta) == 0u && !nullEvent;
    return light || second || lobes;
}

// The evaluate part (PRISM_MATERIAL_CALL_EVALUATE): the BSDF towards
// `lightWi` and the diffuse fraction towards the sampled direction, in the
// words loadMaterialResult reads for them. The caller keeps the sample part's
// answer and merges the two (loadMaterialEvaluation).
void storeMaterialEvaluation(inout MaterialCall call, BsdfEvaluation light, BsdfEvaluation second,
                             float3 sampleDiffuse)
{
    call.n = light.value;
    call.dpdx.y = light.pdf;
    storeMaterialCallLobes(call, light, sampleDiffuse);
    call.flags = (call.flags & ~kMaterialCallLightValid) | (light.valid ? kMaterialCallLightValid : 0u);
#ifdef PRISM_FUSED_LIGHTS
    storeMaterialSecond(call, second);
#endif
}

// The light evaluation and the lobes of an answer.
void loadMaterialEvaluation(MaterialCall call, inout MaterialResult result)
{
    result.light.value = call.n;
    result.light.pdf = call.dpdx.y;
    result.light.valid = (call.flags & kMaterialCallLightValid) != 0u;
#ifdef PRISM_FUSED_LIGHTS
    result.second = loadMaterialSecond(call);
#endif
    result.light.diffuse = (float3)0.0f;
    result.sampleDiffuse = (float3)0.0f;
    if ((call.flags & kMaterialCallLobes) != 0u) {
        const uint3 lobes = materialCallLobes(call);
        result.light.diffuse = result.light.value * float3(unpackUnorm16(lobes.x, 0u),
            unpackUnorm16(lobes.x, 16u), unpackUnorm16(lobes.y, 0u));
        result.sampleDiffuse = float3(unpackUnorm16(lobes.y, 16u), unpackUnorm16(lobes.z, 0u),
                                      unpackUnorm16(lobes.z, 16u));
    }
}

MaterialResult loadMaterialResult(MaterialCall call)
{
    MaterialResult result;
    result.sample.wi = call.p;
    result.sample.color = call.o;
    result.sample.emission = call.d;
    result.sample.pdf = call.dpdx.x;
    result.sample.scattered = (call.flags & kMaterialCallScattered) != 0u;
    result.sample.delta = (call.flags & kMaterialCallDelta) != 0u;
    result.sample.null_event = (call.flags & kMaterialCallNullEvent) != 0u;
    result.sample.transmitted = (call.flags & kMaterialCallTransmitted) != 0u;
    result.medium.sigmaA = call.ng;
    result.medium.sigmaS = call.tangent;
    result.medium.g = call.dpdx.z;
    result.medium.valid = (call.flags & kMaterialCallMediumValid) != 0u;
#if PRISM_FEATURE_PHASE_LOBES
    const bool lobes = (call.flags & kMaterialCallPhaseLobes) != 0u;
    result.medium.g1 = lobes ? call.bitangentSign : 0.0f;
    result.medium.alpha1 = lobes ? asfloat(call.vertex0) : 0.0f;
    result.medium.weight1 = lobes ? asfloat(call.vertex1) : 0.0f;
#endif
    result.interior = (call.flags & kMaterialCallInterior) != 0u;
    result.ior = call.dpdy.x;
    loadMaterialEvaluation(call, result);
    return result;
}
