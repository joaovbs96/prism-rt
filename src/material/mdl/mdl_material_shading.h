#pragma once

// MDLMaterial's per-hit shading: the MDL shading state, BSDF sampling and
// evaluation, emission, cutout, media and displacement. Inline, as in the
// class body: devices and the material's own uniform evaluations call it.

#include "material/mdl/adapt_normal.h"
#include "material/mdl/mdl_material.h"

// The hit shaded next on this thread, as BSDF calls read it besides the state,
// into the thread's shading (`shading`): the ray's origin, the outgoing
// direction k1 (scene data prism::kOutgoingDirectionName) and the primvars.
inline void SetHit(mdl::NativeTextureRuntime::ThreadShading& shading, const RayHit& hit, const Float3& k1)
{
    shading.viewOrigin[0] = hit.o.x();
    shading.viewOrigin[1] = hit.o.y();
    shading.viewOrigin[2] = hit.o.z();
    float* out = shading.outgoingDirection;
    const bool finite = std::isfinite(k1.x()) && std::isfinite(k1.y()) && std::isfinite(k1.z());
    out[0] = finite ? k1.x() : 0.0f;
    out[1] = finite ? k1.y() : 0.0f;
    out[2] = finite ? k1.z() : 0.0f;
    const bool filtered = hit.texture_footprint.filtering ==
        prism::TextureFiltering::Filtered;
    auto& primvars = shading.primvarContext;
    primvars.mesh = hit.primvarMesh;
    primvars.primitive = unsigned(hit.primid);
    primvars.u = hit.bary_u;
    primvars.v = hit.bary_v;
    primvars.lookup = [](const void* mesh, const char* name, unsigned primitive, float u, float v, float* out,
                         int count) {
        return static_cast<Mesh const*>(mesh)->interpolatePrimvar(name, primitive, u, v, out, count);
    };
    for (int i = 0; i < 4; ++i) primvars.derivatives[i] = filtered ? hit.bary_derivatives[i] : 0.0f;
    primvars.lookupDerivatives = [](const void* mesh, const char* name, unsigned primitive, float u, float v,
                                    float const derivatives[4], float* out, float* dx, float* dy, int count) {
        return static_cast<Mesh const*>(mesh)->interpolatePrimvar(name, primitive, u, v, out, count,
                                                                  derivatives, dx, dy);
    };
    primvars.instance = hit.instancePrimvars;
    primvars.instanceLookup = [](const void* instance, const char* name, float* out, int count) {
        return static_cast<InstancePrimvars const*>(instance)->lookup(name, out, count);
    };
}
inline void SetHit(const RayHit& hit, const Float3& k1)
{
    SetHit(mdl::NativeTextureRuntime::Thread(), hit, k1);
}

inline bool MDLMaterial::prepare(const RayHit& hit, PreparedShadingContext& context) const
{
    static_assert(sizeof(ShadingStateData)<=sizeof(context.storage));
    static_assert(alignof(PreparedShadingContext)>=alignof(ShadingStateData));
    context.owner=this;
    context.valid=false;
    if (!m_valid || !m_target.program) return false;
    auto* ss=new(context.storage) ShadingStateData;
    build_shading_state(hit,*ss);
    context.valid=m_valid && m_target.program->target_code->execute_init(
        m_target.program->functions.init_function_index,ss->base(),m_target.texture_handler(),
        m_target.argument_data())==0;
    return context.valid;
}

inline BRDFSample MDLMaterial::samplePrepared(const RayHit& hit,unsigned int& seed,
                                              PreparedShadingContext& context)
{
    auto* ss=context.owner==this&&context.valid
        ? reinterpret_cast<ShadingStateData*>(context.storage):nullptr;
    return sampleWithState(hit,seed,ss,context.hasXi?context.xi:nullptr,context.outsideIor);
}

// libbsdf checks a direction against the state's geometric normal in its
// microfacet sampler only: a single-scattering sample reflected below the
// geometric surface is absorbed, and the multiple-scattering sampler (which
// accepts a single-scattering sample with the probability of its weight)
// then samples its diffuse part instead, about the lobe's normal and
// unchecked. Its evaluate and pdf functions weigh that part by the tabulated
// albedo and drop it below the geometric surface. Where a lobe's normal leans
// away from the geometric one (a normal map: MaterialX passes it to each
// BSDF through a layer's normal, which the adapt_normal hook sees; the
// state's own normal, the interpolated one, is also its geometric one, so a
// smooth mesh without a map loses no light), the sampled BSDF reflects more
// than the evaluated one, and BSDF samples and light samples, combined by
// multiple importance sampling, describe two different BSDFs.
//
// For a material whose lobes take one normal other than the state's, the
// BSDF functions run with that normal as the state's geometric one, found
// first by a pdf call that records the normals the hook returns. libbsdf then
// sees a flat surface, where its sample, evaluate and pdf functions agree;
// the real surface is enforced here, alike for all three: a direction counts
// only on the same side of the lobes' normal and of a surface that has the
// outgoing direction on that side too, the interpolated or the triangle's.
// Either will do: a flat map then loses no more light than no map, and a map
// that restores the faces of a smoothed mesh is not cut at the interpolated
// surface. Where the lobes take several normals, libbsdf checks them against
// the triangle's surface if one of them is nearer to it or the interpolated
// one faces away from the viewer, and they then all adapt to it: a smooth
// lobe that mirrors the view below it would sample a diffuse part of far too
// high a weight. Else they are checked against the interpolated one. The GPU
// programs do the same (gpu_mdl_shading_geometry in
// shaders/gpu/gpu_mdl_shading.hlsl).
class ShadingGeometry {
public:
    // `record`: a BSDF call (pdf) that runs the material's adapt_normal hook.
    template <class Record>
    // `geometric`: the triangle's normal.
    ShadingGeometry(bool setsNormals, mi::neuraylib::Shading_state_material& state, const mi::Float32_3& geometric,
                    const mi::Float32_3& k1, Record&& record)
        : m_state(state), m_shading(state.geom_normal), m_geometric(geometric), m_k1(k1)
    {
        if (!setsNormals) return;
        auto& thread = mdl::NativeTextureRuntime::Thread();
        // Another state built since prepare may have set another point's.
        thread.geometryNormal[0] = geometric.x;
        thread.geometryNormal[1] = geometric.y;
        thread.geometryNormal[2] = geometric.z;
        thread.captureNormals = true;
        thread.capturedNormals = 0;
        thread.capturedSeveral = thread.capturedTriangle = false;
        record();
        thread.captureNormals = false;
        if (thread.capturedNormals == 0) return;
        const float* c = thread.capturedNormal;
        const mi::Float32_3 n(c[0], c[1], c[2]);
        if (thread.capturedSeveral) {
            if (!thread.capturedTriangle && Dot(m_shading, k1) * Dot(m_geometric, k1) >= 0.0f) return;
            setGeometry(m_geometric);
            for (int i = 0; i < 3; ++i)
                thread.shadingNormal[i] = thread.capturedNormal[i] = thread.capturedInput[i] = geometric[i];
            return;
        }
        if (std::abs(n.x - m_shading.x) + std::abs(n.y - m_shading.y) + std::abs(n.z - m_shading.z) <= 1e-5f) return;
        m_onShading = Dot(m_shading, k1) * Dot(n, k1) > 0.0f;
        m_onGeometric = Dot(m_geometric, k1) * Dot(n, k1) > 0.0f;
        if (!m_onShading && !m_onGeometric) return;
        m_normal = n;
        setGeometry(n);
        m_flat = true;
    }
    ~ShadingGeometry()
    {
        if (!m_overrides) return;
        m_state.geom_normal = m_shading;
        mdl::NativeTextureRuntime::Thread().overridesGeometry = false;
    }
    ShadingGeometry(const ShadingGeometry&) = delete;
    ShadingGeometry& operator=(const ShadingGeometry&) = delete;
    // k2 on the same side of the lobes' surface and of the interpolated or the triangle's; across the
    // BSDFs' surface, with or without a mapped normal, only across the triangle too.
    bool allows(const mi::Float32_3& k2) const
    {
        if (!mdl::TransmissionCrossesTriangle(m_state.geom_normal, m_geometric, m_k1, k2)) return false;
        const float side = Dot(m_normal, k2);
        return !m_flat || (m_onShading && side * Dot(m_shading, k2) > 0.0f) ||
            (m_onGeometric && side * Dot(m_geometric, k2) > 0.0f);
    }
    // A sampled event: also on the side its kind needs.
    bool allows(const mi::Float32_3& k2, bool transmission) const
    {
        return allows(k2) && (!m_flat || (Dot(m_normal, m_k1) * Dot(m_normal, k2) < 0.0f) == transmission);
    }
    // k2 across the BSDFs' surface.
    bool crosses(const mi::Float32_3& k2) const
    {
        return Dot(m_state.geom_normal, m_k1) * Dot(m_state.geom_normal, k2) < 0.0f;
    }

private:
    // The hook keeps adapting against the real surfaces, or the triangle's alone.
    void setGeometry(const mi::Float32_3& normal)
    {
        auto& thread = mdl::NativeTextureRuntime::Thread();
        thread.overridesGeometry = true;
        thread.shadingNormal[0] = m_shading.x;
        thread.shadingNormal[1] = m_shading.y;
        thread.shadingNormal[2] = m_shading.z;
        m_state.geom_normal = normal;
        m_overrides = true;
    }
    static float Dot(const mi::Float32_3& a, const mi::Float32_3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    mi::neuraylib::Shading_state_material& m_state;
    mi::Float32_3 m_shading;
    mi::Float32_3 m_geometric;
    mi::Float32_3 m_k1;
    mi::Float32_3 m_normal{0.0f, 0.0f, 0.0f};
    bool m_onShading = false;
    bool m_onGeometric = false;
    bool m_flat = false;
    bool m_overrides = false;
};

// The triangle's normal; the interpolated one for hand-built hits that never set it.
inline mi::Float32_3 GeometricNormal(const RayHit& hit)
{
    const Float3& n = hit.n_g.is_zero() ? hit.n : hit.n_g;
    return mi::Float32_3(n.x(), n.y(), n.z());
}

// The square of the far side's IOR, which libbsdf (MDL SDK 2026.0.2) leaves out of rough refraction's value
// and density (Walter et al. 2007, equations 17 and 21), but not of its samples. `ior2`: as the BSDF call left
// it. prism_rough_refraction_test fails once the SDK has the factor: remove this then.
inline float RefractionScale(const mi::Float32_3& ior2)
{
    const float ior = (ior2.x + ior2.y + ior2.z) / 3.0f;
    return ior > 0.0f ? ior * ior : 1.0f;
}

inline BRDFSample MDLMaterial::sampleWithState(const RayHit& ray_hit, unsigned int& seed,
                                               ShadingStateData* prepared, const float* xi,
                                               float outsideIor)
{
    BRDFSample s;

    if (!m_valid) {
        s.scattered = false;
        s.color = Color3(0.0f);
        s.emission = Color3(1.0f, 0.0f, 1.0f); // visible even when the path terminates
        s.wi = Float3(0.0f);
        return s;
    }

    // ------------------------------------------------------------
    // RayHit already delivers normals flipped toward the
    // ray (exactly what MDL's generated code expects) and records
    // which side was hit in front_face. So the side signal comes
    // straight from the hit — no re-derivation, no re-flipping.
    // ------------------------------------------------------------
    const bool backface = !ray_hit.front_face;

    ShadingStateData local;
    ShadingStateData& ss=prepared?*prepared:local;
    if(!prepared) build_shading_state(ray_hit, ss);

    // NOTE: in single-init mode, execute_init may *modify*
    // ss.base().normal (this is how MaterialX normal maps are
    // applied). Everything after this call sees the perturbed
    // shading normal.
    if (!prepared && m_target.program->target_code->execute_init(
        m_target.program->functions.init_function_index,
        ss.base(), m_target.texture_handler(), m_target.argument_data()) != 0)
        return error_sample();

    // Outgoing direction: from the hit point toward the previous
    // path vertex / camera. Shared by BSDF sampling (k1) and EDF
    // evaluation.
    Float3 d_normalized = ray_hit.d.normalize();
    mi::Float32_3 wo(-d_normalized.x(), -d_normalized.y(), -d_normalized.z());
    // Stochastic coverage: a hole transmits the ray unchanged and emits nothing.
    const float opacity = cutoutOpacity(ray_hit);
    // Another state built since prepare (a light sample's emission, a
    // cutout) may have set another hit.
    SetHit(ray_hit, Float3(wo.x, wo.y, wo.z));

    if (opacity <= 0.0f || (opacity < 1.0f && rnd(seed) >= opacity)) {
        s.scattered = true;
        s.color = Color3(1.0f);
        s.emission = Color3(0.0f);
        s.wi = ray_hit.d;
        s.delta = true;
        s.null_event = true;
        return s;
    }

    // BSDF sample
    mi::neuraylib::Bsdf_sample_data sd;
    memset(&sd, 0, sizeof(sd));
    sd.k1 = wo;

    // ------------------------------------------------------------
    // ior1 = medium the incoming ray travels in,
    // ior2 = medium on the other side of the interface.
    //
    // Frontface hit (ray outside the object):  vacuum -> material
    // Backface hit  (ray inside the object):   material -> vacuum
    //
    // Without this swap, refraction at the *exit* interface of any
    // transmissive material runs Snell's law backwards
    // (1.0 -> ior instead of ior -> 1.0), breaking glass entirely.
    //
    // Nested dielectrics: the far side is outsideIor, the IOR of the
    // object the path is in besides this one (1: none). Thin walls keep 1.
    // ------------------------------------------------------------
    const bool thinWalled = get_thin_walled(ss);
    if (thinWalled) {
        sd.ior1 = mi::Float32_3(1.0f, 1.0f, 1.0f);
        sd.ior2 = mi::Float32_3(MI_NEURAYLIB_BSDF_USE_MATERIAL_IOR);
    } else if (!backface) {
        sd.ior1 = mi::Float32_3(outsideIor, outsideIor, outsideIor);
        sd.ior2 = mi::Float32_3(MI_NEURAYLIB_BSDF_USE_MATERIAL_IOR);
    } else {
        sd.ior1 = mi::Float32_3(MI_NEURAYLIB_BSDF_USE_MATERIAL_IOR);
        sd.ior2 = mi::Float32_3(outsideIor, outsideIor, outsideIor);
    }

    if (xi) {
        sd.xi.x = xi[0]; sd.xi.y = xi[1]; sd.xi.z = xi[2]; sd.xi.w = xi[3];
    } else {
        sd.xi.x = rnd(seed);
        sd.xi.y = rnd(seed);
        sd.xi.z = rnd(seed);
        sd.xi.w = rnd(seed);
    }

    // A curve hit of a material with a hair BSDF: the hair BSDF, over the
    // whole sphere (it takes its own IOR; curves bound no medium).
    if (const mi::Size hair = ray_hit.curve ? hairIndex() : ~mi::Size(0); hair != ~mi::Size(0)) {
        sd.ior1 = mi::Float32_3(1.0f, 1.0f, 1.0f);
        sd.ior2 = mi::Float32_3(MI_NEURAYLIB_BSDF_USE_MATERIAL_IOR);
        if (m_target.program->target_code->execute_bsdf_sample(hair + mdl::MaterialFunctions::DF_SAMPLE, &sd,
                ss.base(), m_target.texture_handler(), m_target.argument_data()) != 0)
            return error_sample();
        s.emission = get_emission(ss, wo, backface);
        if (sd.event_type == mi::neuraylib::BSDF_EVENT_ABSORB ||
            !(finite3(sd.bsdf_over_pdf) && finite3(sd.k2) && isFinite(sd.pdf))) {
            s.scattered = false;
            s.color = Color3(0.0f);
            s.wi = Float3(0.0f);
            return s;
        }
        s.scattered = true;
        s.wi = Float3(sd.k2.x, sd.k2.y, sd.k2.z);
        s.color = Color3(sd.bsdf_over_pdf.x, sd.bsdf_over_pdf.y, sd.bsdf_over_pdf.z);
        s.pdf = sd.pdf;
        s.delta = (sd.event_type & mi::neuraylib::BSDF_EVENT_SPECULAR) != 0;
        s.nee_compatible = !s.delta && s.pdf > 0.0f;
        s.transmitted = (sd.event_type & mi::neuraylib::BSDF_EVENT_TRANSMISSION) != 0;
        return s;
    }

    const mi::Size bsdf_index = backface && thinWalled
        ? m_target.program->functions.backface_bsdf_function_index
        : m_target.program->functions.surface_bsdf_function_index;
    bool sideAllowed = true;
    {
        const bool setsNormals = m_target.program->sets_normals && bsdf_index != ~mi::Size(0);
        const ShadingGeometry geometry(setsNormals, ss.base(), GeometricNormal(ray_hit), wo, [&] {
            mi::neuraylib::Bsdf_pdf_data<> pd;
            memset(&pd, 0, sizeof(pd));
            pd.ior1 = sd.ior1; pd.ior2 = sd.ior2; pd.k1 = wo; pd.k2 = ss.base().normal;
            m_target.program->target_code->execute_bsdf_pdf(bsdf_index + mdl::MaterialFunctions::DF_PDF, &pd,
                ss.base(), m_target.texture_handler(), m_target.argument_data());
        });
        // An invalid DF index represents a zero BSDF, not an execution error.
        if (bsdf_index != ~mi::Size(0) &&
            m_target.program->target_code->execute_bsdf_sample(
                bsdf_index + mdl::MaterialFunctions::DF_SAMPLE,
                &sd, ss.base(), m_target.texture_handler(), m_target.argument_data()) != 0)
            return error_sample();
        sideAllowed = sd.event_type == mi::neuraylib::BSDF_EVENT_ABSORB ||
            geometry.allows(sd.k2, (sd.event_type & mi::neuraylib::BSDF_EVENT_TRANSMISSION) != 0);
    }

    // libbsdf's NaN from finite inputs (bsdf_inputs_finite): an absorption.
    const bool libbsdfNonFinite = sd.event_type != mi::neuraylib::BSDF_EVENT_ABSORB &&
        !(finite3(sd.bsdf_over_pdf) && finite3(sd.k2) && isFinite(sd.pdf)) &&
        bsdf_inputs_finite(ss.base(), wo);
    // A direction on the wrong side of the geometric surface: an absorption (ShadingGeometry).
    if (sd.event_type == mi::neuraylib::BSDF_EVENT_ABSORB || libbsdfNonFinite || !sideAllowed) {
        s.scattered = false;
        s.color = Color3(0.0f);
        s.wi = Float3(0.0f);
        s.emission = get_emission(ss, wo, backface);
        return s;
    }

    s.scattered = true;
    s.wi = Float3(sd.k2.x, sd.k2.y, sd.k2.z);
    s.color = Color3(sd.bsdf_over_pdf.x, sd.bsdf_over_pdf.y, sd.bsdf_over_pdf.z);
    s.pdf = sd.pdf;
    s.delta = (sd.event_type & mi::neuraylib::BSDF_EVENT_SPECULAR) != 0;
    s.nee_compatible = !s.delta && s.pdf > 0.0f;

    // Crossing the interface enters or leaves the material's volume.
    s.transmitted = (sd.event_type & mi::neuraylib::BSDF_EVENT_TRANSMISSION) != 0;
    // The density evaluateWithState reports.
    if (s.transmitted && !s.delta && !thinWalled && m_target.program->refraction_only) s.pdf *= RefractionScale(sd.ior2);

    s.emission = get_emission(ss, wo, backface);
    return s;
}

inline BRDFEvaluation MDLMaterial::evaluatePrepared(const RayHit& hit,const Float3& wi,
    PreparedShadingContext& context)
{
    auto* ss=context.owner==this&&context.valid
        ? reinterpret_cast<ShadingStateData*>(context.storage):nullptr;
    return evaluateWithState(hit,wi,ss,context.outsideIor,context.misDensity);
}

inline BRDFEvaluation MDLMaterial::evaluateWithState(const RayHit& ray_hit,const Float3& wi,
                                                     ShadingStateData* prepared, float outsideIor,
                                                     bool misDensity)
{
    BRDFEvaluation result;
    if (!m_valid) return result;
    const bool backface = !ray_hit.front_face;
    ShadingStateData local; ShadingStateData& ss=prepared?*prepared:local;
    if(!prepared) build_shading_state(ray_hit,ss);
    if (!prepared && m_target.program->target_code->execute_init(m_target.program->functions.init_function_index,
        ss.base(), m_target.texture_handler(), m_target.argument_data()) != 0) return result;
    const Float3 wo = -ray_hit.d.normalize(), in = wi.normalize();
    SetHit(ray_hit, wo);
    if (const mi::Size hair = ray_hit.curve ? hairIndex() : ~mi::Size(0); hair != ~mi::Size(0)) {
        mi::neuraylib::Bsdf_evaluate_data<mi::neuraylib::DF_HSM_NONE> ed;
        memset(&ed, 0, sizeof(ed));
        ed.k1 = mi::Float32_3(wo.x(), wo.y(), wo.z());
        ed.k2 = mi::Float32_3(in.x(), in.y(), in.z());
        ed.ior1 = mi::Float32_3(1.0f);
        ed.ior2 = mi::Float32_3(MI_NEURAYLIB_BSDF_USE_MATERIAL_IOR);
        if (m_target.program->target_code->execute_bsdf_evaluate(hair + mdl::MaterialFunctions::DF_EVALUATE, &ed,
                ss.base(), m_target.texture_handler(), m_target.argument_data()) != 0 ||
            !(finite3(ed.bsdf_diffuse) && finite3(ed.bsdf_glossy) && isFinite(ed.pdf)))
            return result;
        result.value = Color3(ed.bsdf_diffuse.x + ed.bsdf_glossy.x, ed.bsdf_diffuse.y + ed.bsdf_glossy.y,
                              ed.bsdf_diffuse.z + ed.bsdf_glossy.z);
        result.diffuse = Color3(ed.bsdf_diffuse.x, ed.bsdf_diffuse.y, ed.bsdf_diffuse.z);
        // libbsdf's hair evaluate reports the density its sample function draws with.
        result.pdf = ed.pdf;
        result.valid = result.pdf >= 0.0f;
        return result;
    }
    const bool thinWalled = get_thin_walled(ss);
    const mi::Size index = backface && thinWalled
        ? m_target.program->functions.backface_bsdf_function_index
        : m_target.program->functions.surface_bsdf_function_index;
    if (index == ~mi::Size(0)) return result;
    mi::neuraylib::Bsdf_evaluate_data<mi::neuraylib::DF_HSM_NONE> ed;
    memset(&ed, 0, sizeof(ed));
    ed.k1 = mi::Float32_3(wo.x(), wo.y(), wo.z());
    ed.k2 = mi::Float32_3(in.x(), in.y(), in.z());
    if (thinWalled) {
        ed.ior1 = mi::Float32_3(1.0f); ed.ior2 = mi::Float32_3(MI_NEURAYLIB_BSDF_USE_MATERIAL_IOR);
    } else if (!backface) {
        ed.ior1 = mi::Float32_3(outsideIor); ed.ior2 = mi::Float32_3(MI_NEURAYLIB_BSDF_USE_MATERIAL_IOR);
    } else {
        ed.ior1 = mi::Float32_3(MI_NEURAYLIB_BSDF_USE_MATERIAL_IOR); ed.ior2 = mi::Float32_3(outsideIor);
    }
    const ShadingGeometry geometry(m_target.program->sets_normals, ss.base(), GeometricNormal(ray_hit), ed.k1, [&] {
        mi::neuraylib::Bsdf_pdf_data<> pd;
        memset(&pd, 0, sizeof(pd));
        pd.ior1 = ed.ior1; pd.ior2 = ed.ior2; pd.k1 = ed.k1; pd.k2 = ed.k2;
        m_target.program->target_code->execute_bsdf_pdf(index + mdl::MaterialFunctions::DF_PDF, &pd,
            ss.base(), m_target.texture_handler(), m_target.argument_data());
    });
    // A direction on the wrong side of the geometric surface: a zero BSDF (ShadingGeometry).
    if (!geometry.allows(ed.k2)) {
        result.valid = true;
        return result;
    }
    if (m_target.program->target_code->execute_bsdf_evaluate(index + mdl::MaterialFunctions::DF_EVALUATE,
        &ed, ss.base(), m_target.texture_handler(), m_target.argument_data()) != 0) return result;
    // libbsdf's NaN from finite inputs (bsdf_inputs_finite): no evaluation.
    if (!(finite3(ed.bsdf_diffuse) && finite3(ed.bsdf_glossy) && isFinite(ed.pdf)) &&
        finite3(ed.k2) && bsdf_inputs_finite(ss.base(), ed.k1))
        return result;
    // Glossy transmission through a solid is refraction (MaterialX has no other).
    const float refraction = !thinWalled && geometry.crosses(ed.k2) ? RefractionScale(ed.ior2) : 1.0f;
    ed.bsdf_glossy.x *= refraction; ed.bsdf_glossy.y *= refraction; ed.bsdf_glossy.z *= refraction;
    result.value = Color3(ed.bsdf_diffuse.x + ed.bsdf_glossy.x,
                          ed.bsdf_diffuse.y + ed.bsdf_glossy.y,
                          ed.bsdf_diffuse.z + ed.bsdf_glossy.z);
    result.diffuse = Color3(ed.bsdf_diffuse.x, ed.bsdf_diffuse.y, ed.bsdf_diffuse.z);
    result.pdf = ed.pdf;
    // The density MIS weighs this direction with: the generated pdf function's, which agrees with
    // the sample function's. libbsdf's evaluate functions report the density of a multiple-
    // scattering microfacet lobe without its cosine, so theirs would not. Skipped where it cannot
    // weigh anything: no MIS (delta lights, the lobes' diffuse fraction) or a zero value.
    const bool zero = result.value.x() == 0.0f && result.value.y() == 0.0f && result.value.z() == 0.0f;
    if (misDensity && !zero) {
        mi::neuraylib::Bsdf_pdf_data<> pd;
        memset(&pd, 0, sizeof(pd));
        pd.ior1 = ed.ior1; pd.ior2 = ed.ior2; pd.k1 = ed.k1; pd.k2 = ed.k2;
        if (m_target.program->target_code->execute_bsdf_pdf(index + mdl::MaterialFunctions::DF_PDF,
            &pd, ss.base(), m_target.texture_handler(), m_target.argument_data()) == 0 && isFinite(pd.pdf))
            result.pdf = pd.pdf;
    }
    // Beside diffuse transmission the refracted share of the density is unknown: both the sample's
    // and this one then stay libbsdf's, which keeps MIS unbiased.
    if (m_target.program->refraction_only) result.pdf *= refraction;
    result.valid = result.pdf >= 0.0f && isFinite(result.pdf);
    return result;
}

inline float MDLMaterial::cutoutOpacity(const RayHit& ray_hit) {
    if (!m_valid) return 1.0f;
    if (auto constant = constant_cutout()) return *constant;
    auto const& functions = m_target.program->functions;
    const bool own = functions.cutout_only_function_index != ~mi::Size(0);
    // Textures at their finest level: the samples average the coverage of the
    // surface itself, a filtered lookup would mix in texels beside it.
    RayHit finest = ray_hit;
    finest.texture_footprint.filtering = prism::TextureFiltering::Bilinear;
    finest.dpdx = finest.dpdy = Float3(0.0f);
    ShadingStateData ss; build_shading_state(finest, ss);
    if (m_target.program->target_code->execute_init(
            own ? functions.cutout_init_function_index : functions.init_function_index,
            ss.base(), m_target.texture_handler(), m_target.argument_data()) != 0) return 1.0f;
    if (!own) return get_opacity(ss.base());
    mi::Float32 opacity = 1.0f;
    const mi::Sint32 result = m_target.program->target_code->execute(functions.cutout_only_function_index,
        ss.base(), m_target.texture_handler(), m_target.argument_data(), &opacity);
    return result == 0 && isFinite(opacity) ? std::clamp(opacity, 0.0f, 1.0f) : 1.0f;
}

inline Color3 MDLMaterial::emittedRadiance(const RayHit& hit) {
    auto& shading = mdl::NativeTextureRuntime::Thread();
    const auto saved = shading;
    const Color3 radiance = m_valid ? evaluate_emission(hit) : Color3(0.0f);
    shading = saved;
    return radiance;
}

inline Float3 MDLMaterial::displacement(const RayHit& hit) const {
    if (!hasDisplacement()) return Float3(0.0f);
    ShadingStateData ss;
    build_shading_state(hit, ss);
    if (m_target.program->target_code->execute_init(m_target.program->functions.init_function_index,
            ss.base(), m_target.texture_handler(), m_target.argument_data()) != 0) return Float3(0.0f);
    mi::Float32_3 offset(0.0f, 0.0f, 0.0f);
    if (m_target.program->target_code->execute(m_target.program->functions.displacement_function_index,
            ss.base(), m_target.texture_handler(), m_target.argument_data(), &offset) != 0)
        return Float3(0.0f);
    const Float3 result(offset.x, offset.y, offset.z);
    return isFinite(result.x()) && isFinite(result.y()) && isFinite(result.z())
        ? result : Float3(0.0f);
}

inline std::optional<SurfaceMedium> MDLMaterial::medium(const RayHit& hit,
                                                       PreparedShadingContext& context) const
{
    if (!m_valid) return std::nullopt;
    auto const& functions = m_target.program->functions;
    if (functions.volume_absorption_function_index == ~mi::Size(0) &&
        functions.volume_scattering_function_index == ~mi::Size(0)) return std::nullopt;
    ShadingStateData local;
    ShadingStateData* ss = context.owner == this && context.valid
        ? reinterpret_cast<ShadingStateData*>(context.storage) : nullptr;
    if (!ss) {
        build_shading_state(hit, local);
        if (m_target.program->target_code->execute_init(functions.init_function_index, local.base(),
                m_target.texture_handler(), m_target.argument_data()) != 0) return std::nullopt;
        ss = &local;
    }
    if (get_thin_walled(*ss)) return std::nullopt;
    auto color = [&](mi::Size index) {
        mi::Float32_3 value(0.0f, 0.0f, 0.0f);
        if (index == ~mi::Size(0) || m_target.program->target_code->execute(index, ss->base(),
                m_target.texture_handler(), m_target.argument_data(), &value) != 0) return Color3(0.0f);
        Color3 c(value.x, value.y, value.z);
        for (int i = 0; i < 3; ++i) if (!isFinite(c[i]) || c[i] < 0.0f) c[i] = 0.0f;
        return c;
    };
    SurfaceMedium medium;
    medium.absorption = color(functions.volume_absorption_function_index);
    medium.scattering = color(functions.volume_scattering_function_index);
    if (medium.absorption.is_zero() && medium.scattering.is_zero()) return std::nullopt;
    if (functions.volume_anisotropy_function_index != ~mi::Size(0)) {
        mi::Float32 g = 0.0f;
        if (m_target.program->target_code->execute(functions.volume_anisotropy_function_index, ss->base(),
                m_target.texture_handler(), m_target.argument_data(), &g) == 0 && isFinite(g))
            medium.anisotropy = functions.phase_kind ? g : std::clamp(g, -0.99f, 0.99f);
    }
    if (functions.phase_kind) {
        medium.phaseKind = functions.phase_kind;
        auto scalar = [&](mi::Size index, bool isColor) {
            mi::Float32_3 value(0.0f, 0.0f, 0.0f);
            if (m_target.program->target_code->execute(index, ss->base(), m_target.texture_handler(),
                                                       m_target.argument_data(), &value) != 0) return 0.0f;
            return isColor ? (value.x + value.y + value.z) / 3.0f : value.x;
        };
        if (functions.phase_second_function_index != ~mi::Size(0))
            medium.secondValue = scalar(functions.phase_second_function_index, false);
        for (int c = 0; c < 2; ++c) {
            medium.weights[c] = 1.0f;
            for (int w = 0; w < 2; ++w)
                if (functions.phase_weight_function_index[c][w] != ~mi::Size(0))
                    medium.weights[c] *= scalar(functions.phase_weight_function_index[c][w],
                                                functions.phase_weight_color[c][w]);
        }
    }
    return medium;
}

inline std::optional<float> MDLMaterial::interiorIor(const RayHit& hit,
                                                    PreparedShadingContext& context) const
{
    if (!m_valid) return std::nullopt;
    ShadingStateData local;
    ShadingStateData* ss = context.owner == this && context.valid
        ? reinterpret_cast<ShadingStateData*>(context.storage) : nullptr;
    if (!ss) {
        build_shading_state(hit, local);
        if (m_target.program->target_code->execute_init(m_target.program->functions.init_function_index,
                local.base(), m_target.texture_handler(), m_target.argument_data()) != 0) return std::nullopt;
        ss = &local;
    }
    if (get_thin_walled(*ss)) return std::nullopt;
    const mi::Size index = m_target.program->functions.ior_function_index;
    mi::Float32_3 ior(1.0f, 1.0f, 1.0f);
    if (index != ~mi::Size(0) && m_target.program->target_code->execute(index, ss->base(),
            m_target.texture_handler(), m_target.argument_data(), &ior) != 0) return 1.0f;
    return isFinite(ior.x) && ior.x > 0.0f ? ior.x : 1.0f;
}

inline Color3 MDLMaterial::evaluate_emission(const RayHit& ray_hit) {
    if (!m_valid) return Color3(1.0f, 0.0f, 1.0f);

    const bool backface = !ray_hit.front_face;

    const float opacity = cutoutOpacity(ray_hit);
    ShadingStateData ss;
    build_shading_state(ray_hit, ss);

    if (m_target.program->target_code->execute_init(
        m_target.program->functions.init_function_index,
        ss.base(), m_target.texture_handler(), m_target.argument_data()) != 0)
        return Color3(1.0f, 0.0f, 1.0f);

    // Evaluate the EDF toward the actual observer direction
    Float3 d_normalized = ray_hit.d.normalize();
    mi::Float32_3 wo(-d_normalized.x(), -d_normalized.y(), -d_normalized.z());

    // Deterministic evaluation returns expected emission over surface coverage.
    return opacity * get_emission(ss, wo, backface);
}

inline bool MDLMaterial::get_thin_walled(ShadingStateData& ss) const {
    if (m_uniformThinWalled) return *m_uniformThinWalled;
    if (ss.thinWalled == 0) ss.thinWalled = evaluate_thin_walled(ss.base()) ? 2 : 1;
    return ss.thinWalled == 2;
}
inline bool MDLMaterial::evaluate_thin_walled(mi::neuraylib::Shading_state_material& state) const {
    bool value = false;
    const auto index = m_target.program->functions.thin_walled_function_index;
    if (index == ~mi::Size(0)) return false;
    return m_target.program->target_code->execute(index, state, m_target.texture_handler(),
        m_target.argument_data(), &value) == 0 && value;
}

inline float MDLMaterial::get_opacity(mi::neuraylib::Shading_state_material& state) const {
    if (auto constant = constant_cutout()) return *constant;
    mi::Float32 opacity = 1.0f;
    const mi::Sint32 result = m_target.program->target_code->execute(
        m_target.program->functions.cutout_opacity_function_index,
        state, m_target.texture_handler(), m_target.argument_data(), &opacity);
    // Preserve an opaque surface if evaluation fails instead of losing geometry.
    return result == 0 && isFinite(opacity)
        ? std::clamp(opacity, 0.0f, 1.0f) : 1.0f;
}

inline void MDLMaterial::build_shading_state(const RayHit& hit, ShadingStateData& ss) const
{
    BuildShadingState(hit, ss, m_target.program ? m_target.program->ro_data_segment : nullptr,
                      m_target.program ? m_target.program->texture_spaces : 1,
                      m_target.program && m_target.program->uses_transforms);
    if (hit.curve && hairBsdf()) HairFrame(hit, ss);
}

inline void MDLMaterial::HairFrame(const RayHit& hit, ShadingStateData& ss)
{
    if (hit.tangent.is_zero()) return;
    const Float3 axis = hit.tangent.normalize();
    // libbsdf's Chiang BSDF needs a normal perpendicular to the axis: the tube's
    // normal without its tilt along the axis, else the reversed ray direction.
    auto across = [&](Float3 const& v) { return v - dot(v, axis) * axis; };
    Float3 n = across(hit.n_g.is_zero() ? hit.n : hit.n_g);
    if (dot(n, n) < 1e-6f) n = across(-hit.d.normalize());
    if (dot(n, n) < 1e-12f)
        n = std::abs(axis.x()) > std::abs(axis.z()) ? Float3(-axis.y(), axis.x(), 0.0f)
                                                    : Float3(0.0f, -axis.z(), axis.y());
    n = n.normalize();
    Float3 b = cross(n, axis);
    if (hit.bitangent_sign < 0.0f) b = -b;
    ss.state.normal = ss.state.geom_normal = mi::Float32_3(n.x(), n.y(), n.z());
    ss.tangent_u[0] = mi::Float32_3(axis.x(), axis.y(), axis.z());
    ss.tangent_v[0] = mi::Float32_3(b.x(), b.y(), b.z());
}

inline void MDLMaterial::BuildShadingState(const RayHit& hit, ShadingStateData& ss, const char* roData,
                                           int textureSpaces, bool objectSpace)
{
    // Everything but the texture results (2 KB of the 2.4 KB): init
    // writes every result the material's functions read.
    memset(&ss, 0, size_t(reinterpret_cast<char const*>(ss.text_results) - reinterpret_cast<char const*>(&ss)));
    auto& shading = mdl::NativeTextureRuntime::Thread();
    SetHit(shading, hit, -hit.d.normalize());
    const bool filtered = hit.texture_footprint.filtering ==
        prism::TextureFiltering::Filtered;

    // UV
    ss.tex_coord[0].val = mi::Float32_3(hit.u, hit.v, 0.0f);
    ss.tex_coord[0].dx = filtered ? mi::Float32_3(
        hit.texture_footprint.dudx, hit.texture_footprint.dvdx, 0.0f)
        : mi::Float32_3(0.0f);
    ss.tex_coord[0].dy = filtered ? mi::Float32_3(
        hit.texture_footprint.dudy, hit.texture_footprint.dvdy, 0.0f)
        : mi::Float32_3(0.0f);

    // Ray-facing normals straight from the hit. The interpolated normal is the
    // state's geometric one too (ShadingGeometry); the thread keeps the triangle's.
    const Float3 n = hit.n;
    const Float3 n_g = hit.n.normalize();
    const mi::Float32_3 geometric = GeometricNormal(hit);
    shading.geometryNormal[0] = geometric.x;
    shading.geometryNormal[1] = geometric.y;
    shading.geometryNormal[2] = geometric.z;

    // --- Tangent frame ---
    Float3 t;
    bool have_uv_tangent = !hit.tangent.is_zero();

    if (have_uv_tangent) {
        // Gram-Schmidt: project dP/du into the plane perpendicular to n
        Float3 t_proj = hit.tangent - dot(n, hit.tangent) * n;

        // Degenerate after projection (tangent parallel to normal,
        // e.g. sphere poles or broken UVs) -> fall back below.
        if (dot(t_proj, t_proj) < 1e-12f)
            have_uv_tangent = false;
        else
            t = t_proj.normalize();
    }

    if (!have_uv_tangent) {
        // Fallback: arbitrary frame from the normal (previous
        // behavior). Fine for UV-less geometry; wrong for
        // anisotropy/normal maps, which is why geometry should
        // supply hit.tangent.
        if (std::abs(n.x()) > std::abs(n.z()))
            t = Float3(-n.y(), n.x(), 0.0f).normalize();
        else
            t = Float3(0.0f, -n.z(), n.y()).normalize();
    }

    Float3 b = cross(n, t);

    // Respect UV handedness (mirrored UV islands / glTF TANGENT.w /
    // the sphere parameterization, which is left-handed here).
    if (hit.bitangent_sign < 0.0f)
        b = -b;

    ss.tangent_u[0] = mi::Float32_3(t.x(), t.y(), t.z());
    ss.tangent_v[0] = mi::Float32_3(b.x(), b.y(), b.z());
    for (int set = 1; set < prism::material::kMaxTextureSpaces; ++set) {
        ss.tex_coord[set].val = mi::Float32_3(0.0f);
        ss.tex_coord[set].dx = mi::Float32_3(0.0f);
        ss.tex_coord[set].dy = mi::Float32_3(0.0f);
        ss.tangent_u[set] = mi::Float32_3(0.0f);
        ss.tangent_v[set] = mi::Float32_3(0.0f);
    }
    // Sets 1 .. textureSpaces - 1 the program reads: the mesh's primvar
    // tagged with the set, with its screen differentials as primvar lookups
    // give them (Mesh::interpolatePrimvar). Their tangents stay zero.
    if (textureSpaces > 1 && hit.primvarMesh) {
        Mesh const& mesh = *static_cast<Mesh const*>(hit.primvarMesh);
        for (auto const& primvar : mesh.primvars) {
            if (primvar.texcoordSet < 1 || primvar.texcoordSet >= textureSpaces) continue;
            float uv[2], dx[2], dy[2];
            if (!mesh.interpolatePrimvar(primvar.name.c_str(), unsigned(hit.primid), hit.bary_u, hit.bary_v, uv, 2,
                                         shading.primvarContext.derivatives, dx, dy))
                continue;
            auto& coordinate = ss.tex_coord[primvar.texcoordSet];
            coordinate.val = mi::Float32_3(uv[0], uv[1], 0.0f);
            coordinate.dx = mi::Float32_3(dx[0], dx[1], 0.0f);
            coordinate.dy = mi::Float32_3(dy[0], dy[1], 0.0f);
        }
    }

    // Identity transforms
    ss.identity[0] = { 1.0f, 0.0f, 0.0f, 0.0f };
    ss.identity[1] = { 0.0f, 1.0f, 0.0f, 0.0f };
    ss.identity[2] = { 0.0f, 0.0f, 1.0f, 0.0f };
    ss.identity[3] = { 0.0f, 0.0f, 0.0f, 1.0f };

    // MDL state
    ss.state.position.val = mi::Float32_3(hit.p.x(), hit.p.y(), hit.p.z());
    ss.state.position.dx = mi::Float32_3(hit.dpdx.x(),hit.dpdx.y(),hit.dpdx.z());
    ss.state.position.dy = mi::Float32_3(hit.dpdy.x(),hit.dpdy.y(),hit.dpdy.z());
    ss.state.normal      = mi::Float32_3(n.x(), n.y(), n.z());
    ss.state.geom_normal = mi::Float32_3(n_g.x(), n_g.y(), n_g.z());
    ss.state.tangent_u       = ss.tangent_u;
    ss.state.tangent_v       = ss.tangent_v;
    ss.state.text_coords     = ss.tex_coord;
    ss.state.animation_time  = hit.animation_time;
    ss.state.text_results    = ss.text_results;
    ss.state.ro_data_segment = roData;
    ss.state.world_to_object = ss.identity;
    ss.state.object_to_world = ss.identity;
    // The placement's object space (state::coordinate_object; the internal
    // space is world space). MDL's state::transform_normal applies the
    // inverse transpose from these two itself.
    prism::ObjectTransform object;
    if (objectSpace && ResolveObjectSpace(hit.objectSpace, &object)) {
        for (int r = 0; r < 4; ++r) {
            ss.objectToWorld[r] = {object.toWorld[r][0], object.toWorld[r][1], object.toWorld[r][2],
                                   object.toWorld[r][3]};
            ss.worldToObject[r] = {object.toObject[r][0], object.toObject[r][1], object.toObject[r][2],
                                   object.toObject[r][3]};
        }
        ss.state.world_to_object = ss.worldToObject;
        ss.state.object_to_world = ss.objectToWorld;
    }
    ss.state.object_id       = 0;
    ss.state.meters_per_scene_unit = 1.0f;
}

inline Color3 MDLMaterial::get_emission(ShadingStateData& ss,
                                        const mi::Float32_3& wo,
                                        bool backface) const
{
    // A side whose emission is provably zero (the program's analysis, as
    // in evaluateUniformEmission) runs neither its intensity nor its EDF.
    if (backface ? !m_backEmits || !get_thin_walled(ss) : !m_surfaceEmits)
        return Color3(0.0f);
    auto& state = ss.base();

    mi::Float32_3 ei(0.0f, 0.0f, 0.0f);
    const mi::Size intensity_index = backface
        ? m_target.program->functions.backface_emission_intensity_function_index
        : m_target.program->functions.surface_emission_intensity_function_index;
    if (m_target.program->target_code->execute(
        intensity_index,
        state, m_target.texture_handler(), m_target.argument_data(), &ei) != 0)
        return Color3(1.0f, 0.0f, 1.0f);

    if (ei.x <= 0.0f && ei.y <= 0.0f && ei.z <= 0.0f)
        return Color3(0.0f);

    mi::neuraylib::Edf_evaluate_data<mi::neuraylib::DF_HSM_NONE> ed;
    memset(&ed, 0, sizeof(ed));
    ed.k1 = wo;

    const mi::Size edf_index = backface
        ? m_target.program->functions.backface_edf_function_index
        : m_target.program->functions.surface_edf_function_index;
    if (edf_index == ~mi::Size(0)) return Color3(0.0f);
    if (m_target.program->target_code->execute_edf_evaluate(
        edf_index + mdl::MaterialFunctions::DF_EVALUATE,
        &ed, state, m_target.texture_handler(), m_target.argument_data()) != 0)
        return Color3(1.0f, 0.0f, 1.0f);

    return Color3(ei.x * ed.edf.x, ei.y * ed.edf.y, ei.z * ed.edf.z);
}
