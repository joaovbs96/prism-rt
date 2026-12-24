// MDL materials of the GPU backend (gpu_backend.hlsl, which includes this
// file; material/mdl/mdl_material.h): shading states, BSDF sampling and
// evaluation, emission, media and cutouts.

#pragma once

// A prepared shading point: the hit after normal mapping and, for MDL
// materials, the state after the material's init function (which runs in
// the called program with PRISM_CALL_MATERIALS).
struct GpuShading {
    SurfaceHit surface;
    uint material;
#ifndef PRISM_CALL_MATERIALS
    Shading_state_material state;
#endif
};

#ifndef PRISM_CALL_MATERIALS

#if PRISM_FEATURE_TEXTURE_SPACES > 1
// Texture coordinate sets 1 .. PRISM_FEATURE_TEXTURE_SPACES - 1 of the hit's
// mesh: the primvar tagged with the set (kPrimvarTexcoordSetShift), with its
// screen differentials as prism_primvar_derivatives gives them. A set the
// mesh has not stays zero, and so do the sets' tangents.
void gpu_fill_texture_spaces(inout Shading_state_material state)
{
    if (state.primvar_prototype == 0xffffffffu) return;
    const GpuPrototype prototype = gpu_prototype(state.primvar_prototype);
    const float w[3] = {1.0f - state.primvar_bary.x - state.primvar_bary.y, state.primvar_bary.x,
                        state.primvar_bary.y};
    for (uint i = 0u; i < prototype.info2.z; ++i) {
        const GpuPrimvar primvar = gpu_primvar(prototype.info2.y + i);
        const uint set = (primvar.info.y >> kPrimvarTexcoordSetShift) & kPrimvarTexcoordSetMask;
        if (set == 0u || set >= uint(PRISM_FEATURE_TEXTURE_SPACES)) continue;
        float2 corner[3];
        float2 value = (float2)0.0f;
        for (uint k = 0u; k < 3u; ++k) {
            const uint base = prototype.info2.w + (state.primvar_vertex[k] - prototype.info.y) * primvar.info.w +
                primvar.info.z;
            corner[k] = float2(gpu_primvar_value(base), gpu_primvar_value(base + 1u));
            value += w[k] * corner[k];
        }
        const float2 d1 = corner[1] - corner[0];
        const float2 d2 = corner[2] - corner[0];
        const float4 bary = prototype.info.x == kProtoTriangles ? prism_primvar_bary_derivatives(state) : (float4)0.0f;
        Derived_float3 coordinate;
        coordinate.val = float3(value, 0.0f);
        coordinate.dx = float3(d1 * bary.x + d2 * bary.y, 0.0f);
        coordinate.dy = float3(d1 * bary.z + d2 * bary.w, 0.0f);
        [unroll] for (uint s = 1u; s < uint(PRISM_FEATURE_TEXTURE_SPACES); ++s)
            if (s == set) state.text_coords[s] = coordinate;
    }
}
#endif

// The object space of the hit's instance (SceneManager::placementTransform;
// ~0u: none, world space): MDL's state::transform_*() matrices, rows for
// column vectors. An instance's object space is its placement transform
// (GpuInstance's columns, translations in w), after the object space of
// geometry flattened into world space (GpuInstance.emitters.y). MDL applies
// the inverse transpose to normals itself.
void gpu_object_transforms(uint record, out float4x4 toWorld, out float4x4 toObject)
{
    toWorld = identityMatrix();
    toObject = identityMatrix();
    if (record == 0xffffffffu) return;
    const GpuInstance inst = gpu_instance(record);
    if ((inst.info.y & kInstancePlacement) != 0u) {
        toWorld = float4x4(inst.tangentColumns[0], inst.tangentColumns[1], inst.tangentColumns[2],
                           float4(0.0f, 0.0f, 0.0f, 1.0f));
        toObject = float4x4(inst.normalColumns[0].x, inst.normalColumns[1].x, inst.normalColumns[2].x,
                            inst.normalColumns[0].w,
                            inst.normalColumns[0].y, inst.normalColumns[1].y, inst.normalColumns[2].y,
                            inst.normalColumns[1].w,
                            inst.normalColumns[0].z, inst.normalColumns[1].z, inst.normalColumns[2].z,
                            inst.normalColumns[2].w,
                            0.0f, 0.0f, 0.0f, 1.0f);
    }
    if (inst.emitters.y != kInstanceNoObject) {
        float4 rows[6];
        for (uint r = 0u; r < 6u; ++r)
            rows[r] = float4(gpu_primvar_value(inst.emitters.y + 4u * r), gpu_primvar_value(inst.emitters.y + 4u * r + 1u),
                             gpu_primvar_value(inst.emitters.y + 4u * r + 2u),
                             gpu_primvar_value(inst.emitters.y + 4u * r + 3u));
        const float4 last = float4(0.0f, 0.0f, 0.0f, 1.0f);
        toWorld = mul(toWorld, float4x4(rows[0], rows[1], rows[2], last));
        toObject = mul(float4x4(rows[3], rows[4], rows[5], last), toObject);
    }
}

#if PRISM_FEATURE_CURVES && defined(PRISM_HAIR_PROGRAMS)
// A curve hit of a program with a hair BSDF, which scatters with it.
bool gpu_mdl_hair(SurfaceHit hit, GpuMaterial material)
{
    return gpu_on_curve(hit) && prism_mdl_has_hair(material.info.y);
}

// MDLMaterial::HairFrame: the fibre axis as texture tangent u, the normal
// across the fibre (the tube's normal without its tilt along the axis, else
// the reversed ray direction), as libbsdf's hair BSDF needs.
void gpu_hair_frame(SurfaceHit hit, inout Shading_state_material state)
{
    if (isZero(hit.tangent)) return;
    const float3 axis = normalize(hit.tangent);
    float3 n = isZero(hit.n_g) ? hit.n : hit.n_g;
    n -= dot(n, axis) * axis;
    if (dot(n, n) < 1e-6f) {
        const float3 back = -normalize(hit.d);
        n = back - dot(back, axis) * axis;
    }
    if (dot(n, n) < 1e-12f)
        n = abs(axis.x) > abs(axis.z) ? float3(-axis.y, axis.x, 0.0f) : float3(0.0f, -axis.z, axis.y);
    n = normalize(n);
    float3 b = cross(n, axis);
    if (hit.bitangent_sign < 0.0f) b = -b;
    state.normal = n;
    state.geom_normal = n;
    state.tangent_u[0] = axis;
    state.tangent_v[0] = b;
}
#endif

// The triangle's normal; the interpolated one where the hit has none.
float3 gpu_mdl_geometric_normal(SurfaceHit hit) { return isZero(hit.n_g) ? hit.n : hit.n_g; }

// MDLMaterial::build_shading_state
void gpu_build_mdl_state(SurfaceHit hit, GpuMaterial material, out Shading_state_material state)
{
#ifdef PRISM_OUTGOING_PROGRAMS
    // The scene data the layer-split repair reads (MDLMaterial::BuildShadingState).
    g_prism_outgoing_direction = -normalize(hit.d);
#endif
    state.view_origin = hit.o;
    state.primvar_prototype = hit.prototype;
    state.primvar_vertex[0] = hit.vertex0;
    state.primvar_vertex[1] = hit.vertex1;
    state.primvar_vertex[2] = hit.vertex2;
    state.primvar_bary = float2(hit.bary_u, hit.bary_v);
    state.primvar_instance = hit.instanceRecord;
    state.text_coords[0].val = float3(hit.u, hit.v, 0.0f);
    bool filtered = hit.texture_footprint.filtered;
    state.text_coords[0].dx = filtered ? float3(hit.texture_footprint.dudx, hit.texture_footprint.dvdx, 0.0f)
                                       : (float3)0.0f;
    state.text_coords[0].dy = filtered ? float3(hit.texture_footprint.dudy, hit.texture_footprint.dvdy, 0.0f)
                                       : (float3)0.0f;
    // The interpolated normal is the state's geometric one too (gpu_mdl_shading_geometry).
    const float3 n = hit.n;
    g_prism_geometry_normal = gpu_mdl_geometric_normal(hit);
    float3 t = (float3)0.0f;
    bool haveTangent = !isZero(hit.tangent);
    if (haveTangent) {
        float3 projected = hit.tangent - dot(n, hit.tangent) * n;
        if (dot(projected, projected) < 1e-12f) haveTangent = false;
        else t = normalize(projected);
    }
    if (!haveTangent) {
        if (abs(n.x) > abs(n.z)) t = normalize(float3(-n.y, n.x, 0.0f));
        else t = normalize(float3(0.0f, -n.z, n.y));
    }
    float3 b = cross(n, t);
    if (hit.bitangent_sign < 0.0f) b = -b;
    state.tangent_u[0] = t;
    state.tangent_v[0] = b;
    // Sets 1 .. kMdlTextureSpaces - 1: zero, then those the scene's programs
    // read from the mesh (gpu_fill_texture_spaces, once the position's
    // differentials are in).
    for (int set = 1; set < kMdlTextureSpaces; ++set) {
        state.text_coords[set].val = (float3)0.0f;
        state.text_coords[set].dx = (float3)0.0f;
        state.text_coords[set].dy = (float3)0.0f;
        state.tangent_u[set] = (float3)0.0f;
        state.tangent_v[set] = (float3)0.0f;
    }
    state.position.val = hit.p;
    state.position.dx = hit.dpdx;
    state.position.dy = hit.dpdy;
#if PRISM_FEATURE_TEXTURE_SPACES > 1
    gpu_fill_texture_spaces(state);
#endif
    state.normal = n;
    state.geom_normal = normalize(n);
#if PRISM_FEATURE_MOTION
    state.animation_time = gpu_frame().motion.x;  // the pass's instant (0 without motion blur)
#else
    state.animation_time = 0.0f;
#endif
    for (int i = 0; i < kMdlTextureResults; ++i) state.text_results[i] = float4(0.0f, 0.0f, 0.0f, 0.0f);
    state.ro_data_segment_offset = 0;
    gpu_object_transforms(hit.instanceRecord, state.object_to_world, state.world_to_object);
    state.object_id = 0;
    state.meters_per_scene_unit = 1.0f;
    state.arg_block_offset = int(material.info.z);
#ifdef PRISM_MDL_PROGRAM_TABLES
    g_prism_rodata_base = material.textures.x;
    g_prism_texture_table = material.textures.y;
    g_prism_string_table = material.textures.z;
#endif
#if PRISM_FEATURE_CURVES && defined(PRISM_HAIR_PROGRAMS)
    if (gpu_mdl_hair(hit, material)) gpu_hair_frame(hit, state);
#endif
}

// The hit whose lookups read textures at their finest level, for a cutout: the
// samples average the coverage of the surface itself, a filtered lookup would
// mix in texels beside it (MDLMaterial::cutoutOpacity).
SurfaceHit gpu_cutout_hit(SurfaceHit hit)
{
    hit.texture_footprint.filtered = false;
    hit.dpdx = (float3)0.0f;
    hit.dpdy = (float3)0.0f;
    return hit;
}

// A cutout function's value as an opacity.
float gpu_cutout_value(float opacity) { return isfinite(opacity) ? saturate(opacity) : 1.0f; }

#ifdef PRISM_MDL_PROGRAM_TABLES
// The resource tables of the material being shaded, which another material's
// state (a shadow ray's cutout, a light sample's emitter) replaces while the
// shaded material's state is still in use: kept and set back around it.
struct GpuMdlTables {
    uint rodata, textures, strings;
};
GpuMdlTables gpu_mdl_keep_tables()
{
    GpuMdlTables tables;
    tables.rodata = g_prism_rodata_base;
    tables.textures = g_prism_texture_table;
    tables.strings = g_prism_string_table;
    return tables;
}
void gpu_mdl_restore_tables(GpuMdlTables tables)
{
    g_prism_rodata_base = tables.rodata;
    g_prism_texture_table = tables.textures;
    g_prism_string_table = tables.strings;
}
#endif

// The cutout opacity of a program with a varying cutout. Its init has its own
// dispatch so the full material set is not inlined a second time.
float gpu_mdl_cutout_opacity(SurfaceHit hit, GpuMaterial material)
{
#ifdef PRISM_MDL_PROGRAM_TABLES
    const GpuMdlTables kept = gpu_mdl_keep_tables();
#endif
    Shading_state_material state;
    gpu_build_mdl_state(gpu_cutout_hit(hit), material, state);
    prism_mdl_init_cutout(material.info.y, state);
    const float opacity = prism_mdl_cutout(material.info.y, state);
#ifdef PRISM_MDL_PROGRAM_TABLES
    gpu_mdl_restore_tables(kept);
#endif
    return gpu_cutout_value(opacity);
}

float gpu_mdl_opacity(SurfaceHit hit, GpuMaterial material)
{
    if ((material.info.w & kMaterialConstantCutout) != 0u) return material.params.w;
    return gpu_mdl_cutout_opacity(hit, material);
}

float3 gpu_mdl_emission(GpuMaterial material, inout Shading_state_material state, float3 wo, bool backface)
{
    if (backface && !prism_mdl_thin_walled(material.info.y, state)) return (float3)0.0f;
    float3 intensity = prism_mdl_emission_intensity(material.info.y, backface, state);
    if (intensity.x <= 0.0f && intensity.y <= 0.0f && intensity.z <= 0.0f) return (float3)0.0f;
    Edf_evaluate_data data;
    data.k1 = wo;
    data.cos = 0.0f;
    data.edf = (float3)0.0f;
    data.pdf = 0.0f;
    if (!prism_mdl_edf_evaluate(material.info.y, backface, data, state)) return (float3)0.0f;
    return intensity * data.edf;
}

// MDLMaterial::sampleWithState
bool gpu_finite3(float3 v) { return isfinite(v.x) && isfinite(v.y) && isfinite(v.z); }

// MDLMaterial::bsdf_inputs_finite: libbsdf's rough diffuse returns NaN for a
// cosine that rounds above 1; a NaN from these finite inputs is libbsdf's.
bool gpu_bsdf_inputs_finite(Shading_state_material state, float3 k1)
{
    return gpu_finite3(k1) && gpu_finite3(state.normal) && gpu_finite3(state.geom_normal);
}

// MDLMaterial's ShadingGeometry (src/material/mdl/mdl_material_shading.h):
// for a program whose BSDFs take one normal other than the state's (a normal
// map), the BSDF calls run with that normal as the state's geometric one, so
// libbsdf's sample, evaluate and pdf functions describe the same BSDF; a
// direction then counts only on the same side of that normal and of the
// interpolated or the triangle's (gpu_mdl_side_allowed). A pdf call first
// records the normal through mdl_adapt_normal. For BSDFs with several normals
// the state takes the triangle's surface if one of them is nearer to it or the
// interpolated one faces away from the viewer, and they then all adapt to it.
struct GpuShadingGeometry {
    bool overrides;    // the state changed: gpu_mdl_restore_geometry
    bool flat;         // the BSDFs take one normal, `mapped`
    bool onShading;    // the outgoing direction is on the same side of `mapped` and the interpolated normal
    bool onGeometric;  // ... and the triangle's
    float3 shading;    // the interpolated normal
    float3 mapped;     // the BSDFs' geometric normal
};
GpuShadingGeometry gpu_mdl_shading_geometry(SurfaceHit hit, GpuMaterial material, bool backface,
                                            inout Shading_state_material state, float3 k1, float3 ior1, float3 ior2)
{
    GpuShadingGeometry g;
    g.overrides = g.flat = g.onShading = g.onGeometric = false;
    g.shading = state.geom_normal;
    g.mapped = g.shading;
    if ((material.info.w & kMaterialSetsNormals) == 0u) return g;
    // Another state built since init may have set another point's.
    const float3 geometric = gpu_mdl_geometric_normal(hit);
    g_prism_geometry_normal = geometric;
    Bsdf_pdf_data pd;
    pd.ior1 = ior1;
    pd.ior2 = ior2;
    pd.k1 = k1;
    pd.k2 = state.normal;
    pd.pdf = 0.0f;
    pd.flags = 0;
    g_prism_capture_normals = true;
    g_prism_captured_normals = 0u;
    g_prism_captured_several = g_prism_captured_triangle = false;
    prism_mdl_bsdf_pdf(material.info.y, backface, pd, state);
    g_prism_capture_normals = false;
    if (g_prism_captured_normals == 0u) return g;
    const float3 n = g_prism_captured_normal;
    g_prism_shading_normal = g.shading;
    if (g_prism_captured_several) {
        g.overrides = g_prism_captured_triangle || dot(g.shading, k1) * dot(geometric, k1) < 0.0f;
        if (g.overrides)
            state.geom_normal = g.mapped = g_prism_shading_normal = g_prism_captured_normal = g_prism_captured_input =
                geometric;
    } else if (dot(abs(n - g.shading), (float3)1.0f) > 1e-5f) {
        g.onShading = dot(g.shading, k1) * dot(n, k1) > 0.0f;
        g.onGeometric = dot(geometric, k1) * dot(n, k1) > 0.0f;
        g.overrides = g.flat = g.onShading || g.onGeometric;
        if (g.flat) state.geom_normal = g.mapped = n;
    }
    g_prism_overrides_geometry = g.overrides;
    return g;
}

void gpu_mdl_restore_geometry(GpuShadingGeometry g, inout Shading_state_material state)
{
    if (!g.overrides) return;
    state.geom_normal = g.shading;
    g_prism_overrides_geometry = false;
}

// k2 on the same side of the BSDFs' surface and of the interpolated or the
// triangle's and, for a sampled event (`event`), on the side its kind needs;
// across the BSDFs' surface only across the triangle too.
bool gpu_mdl_side_allowed(GpuShadingGeometry g, SurfaceHit hit, float3 k1, float3 k2, bool event, bool transmission)
{
    if (!transmissionCrossesTriangle(g.mapped, gpu_mdl_geometric_normal(hit), k1, k2)) return false;
    if (!g.flat) return true;
    const float side = dot(g.mapped, k2);
    if (!((g.onShading && side * dot(g.shading, k2) > 0.0f) ||
          (g.onGeometric && side * dot(g_prism_geometry_normal, k2) > 0.0f))) return false;
    return !event || ((dot(g.mapped, k1) * side < 0.0f) == transmission);
}

#if PRISM_FEATURE_CURVES && defined(PRISM_HAIR_PROGRAMS)
// MDLMaterial::sampleWithState on a curve hit of a hair program: the hair
// BSDF over the whole sphere (it takes its own IOR; curves bound no medium).
BsdfSample gpu_mdl_hair_sample(GpuMaterial material, inout Shading_state_material state, float4 xi, float3 wo,
                               bool backface)
{
    Bsdf_sample_data data;
    data.ior1 = (float3)1.0f;
    data.ior2 = (float3)-1.0f;
    data.k1 = wo;
    data.k2 = (float3)0.0f;
    data.xi = xi;
    data.pdf = 0.0f;
    data.bsdf_over_pdf = (float3)0.0f;
    data.event_type = 0;
    data.handle = 0;
#ifdef PRISM_MDL_BSDF_FLAGS
    data.flags = 3; // DF_FLAGS_ALLOW_REFLECT_AND_TRANSMIT
#else
    data.flags = 0;
#endif
#ifdef PRISM_OUTGOING_PROGRAMS
    g_prism_outgoing_direction = wo;
#endif
    prism_mdl_hair_sample(material.info.y, data, state);
    BsdfSample s = gpu_bsdf_sample_empty();
    if (data.event_type != 0 && gpu_finite3(data.bsdf_over_pdf) && gpu_finite3(data.k2) && isfinite(data.pdf)) {
        s.scattered = true;
        s.wi = data.k2;
        s.color = data.bsdf_over_pdf;
        s.pdf = data.pdf;
        s.delta = (data.event_type & 4) != 0;
        s.transmitted = (data.event_type & 16) != 0; // BSDF_EVENT_TRANSMISSION
    }
    s.emission = gpu_mdl_emission(material, state, wo, backface);
    return s;
}

// MDLMaterial::evaluateWithState on a curve hit of a hair program: libbsdf's
// hair evaluate reports the density its sample function draws with.
BsdfEvaluation gpu_mdl_hair_evaluate(SurfaceHit hit, GpuMaterial material, inout Shading_state_material state,
                                     float3 wi)
{
    BsdfEvaluation result;
    result.value = (float3)0.0f;
    result.pdf = 0.0f;
    result.valid = false;
    result.diffuse = (float3)0.0f;
    Bsdf_evaluate_data data;
    data.k1 = -normalize(hit.d);
    data.k2 = normalize(wi);
    data.ior1 = (float3)1.0f;
    data.ior2 = (float3)-1.0f;
    data.bsdf_diffuse = (float3)0.0f;
    data.bsdf_glossy = (float3)0.0f;
    data.pdf = 0.0f;
#ifdef PRISM_MDL_BSDF_FLAGS
    data.flags = 3;
#else
    data.flags = 0;
#endif
#ifdef PRISM_OUTGOING_PROGRAMS
    g_prism_outgoing_direction = data.k1;
#endif
    if (!prism_mdl_hair_evaluate(material.info.y, data, state) ||
        !(gpu_finite3(data.bsdf_diffuse) && gpu_finite3(data.bsdf_glossy) && isfinite(data.pdf)))
        return result;
    result.value = data.bsdf_diffuse + data.bsdf_glossy;
    result.diffuse = data.bsdf_diffuse;
    result.pdf = data.pdf;
    result.valid = result.pdf >= 0.0f;
    return result;
}
#endif

// RefractionScale (src/material/mdl/mdl_material_shading.h): the square of the far side's IOR, which
// libbsdf leaves out of the value and density of rough refraction.
float gpu_mdl_refraction_scale(float3 ior2)
{
    const float ior = (ior2.x + ior2.y + ior2.z) / 3.0f;
    return ior > 0.0f ? ior * ior : 1.0f;
}

BsdfSample gpu_mdl_sample(SurfaceHit hit, GpuMaterial material, inout Shading_state_material state,
                          inout Rng rng, float4 xi, float outsideIor)
{
    bool backface = !hit.front_face;
    float3 wo = -normalize(hit.d);
    const float opacity = gpu_mdl_opacity(hit, material);
    if (opacity <= 0.0f || (opacity < 1.0f && rng.next() >= opacity)) return gpu_null_sample(hit);
#if PRISM_FEATURE_CURVES && defined(PRISM_HAIR_PROGRAMS)
    if (gpu_mdl_hair(hit, material)) return gpu_mdl_hair_sample(material, state, xi, wo, backface);
#endif
    bool thinWalled = prism_mdl_thin_walled(material.info.y, state);
    Bsdf_sample_data data;
    // Nested dielectrics: the far side is outsideIor (MDLMaterial::sampleWithState).
    if (thinWalled) {
        data.ior1 = (float3)1.0f;
        data.ior2 = (float3)-1.0f;
    } else if (!backface) {
        data.ior1 = (float3)outsideIor;
        data.ior2 = (float3)-1.0f;
    } else {
        data.ior1 = (float3)-1.0f;
        data.ior2 = (float3)outsideIor;
    }
    data.k1 = wo;
    data.k2 = (float3)0.0f;
    data.xi = xi;
    data.pdf = 0.0f;
    data.bsdf_over_pdf = (float3)0.0f;
    data.event_type = 0;
    data.handle = 0;
#ifdef PRISM_MDL_BSDF_FLAGS
    data.flags = 3; // DF_FLAGS_ALLOW_REFLECT_AND_TRANSMIT
#else
    data.flags = 0;
#endif
#ifdef PRISM_OUTGOING_PROGRAMS
    // Another state built since init may have set another vertex's direction.
    g_prism_outgoing_direction = wo;
#endif
    const GpuShadingGeometry geometry = gpu_mdl_shading_geometry(hit, material, backface && thinWalled, state, wo,
                                                                 data.ior1, data.ior2);
    // A missing DF is a zero BSDF: the data stays an absorption event.
    prism_mdl_bsdf_sample(material.info.y, backface && thinWalled, data, state);
    gpu_mdl_restore_geometry(geometry, state);
    BsdfSample s = gpu_bsdf_sample_empty();
    // libbsdf's NaN from finite inputs (MDLMaterial::bsdf_inputs_finite): an absorption.
    const bool libbsdfNonFinite = data.event_type != 0 &&
        !(gpu_finite3(data.bsdf_over_pdf) && gpu_finite3(data.k2) && isfinite(data.pdf)) &&
        gpu_bsdf_inputs_finite(state, wo);
    // A direction on the wrong side of the geometric surface: an absorption.
    if (data.event_type != 0 && !libbsdfNonFinite &&
        gpu_mdl_side_allowed(geometry, hit, wo, data.k2, true, (data.event_type & 16) != 0)) {
        s.scattered = true;
        s.wi = data.k2;
        s.color = data.bsdf_over_pdf;
        s.pdf = data.pdf;
        s.delta = (data.event_type & 4) != 0;
        s.transmitted = (data.event_type & 16) != 0; // BSDF_EVENT_TRANSMISSION
        // The density gpu_mdl_evaluate reports.
        if (s.transmitted && !s.delta && !thinWalled && (material.info.w & kMaterialRefractionOnly) != 0u)
            s.pdf *= gpu_mdl_refraction_scale(data.ior2);
    }
    s.emission = gpu_mdl_emission(material, state, wo, backface);
    return s;
}

// MDLMaterial::evaluateWithState
BsdfEvaluation gpu_mdl_evaluate(SurfaceHit hit, GpuMaterial material, inout Shading_state_material state,
                                             float3 wi, float outsideIor, bool misDensity)
{
    BsdfEvaluation result;
    result.value = (float3)0.0f;
    result.pdf = 0.0f;
    result.valid = false;
    result.diffuse = (float3)0.0f;
#if PRISM_FEATURE_CURVES && defined(PRISM_HAIR_PROGRAMS)
    if (gpu_mdl_hair(hit, material)) return gpu_mdl_hair_evaluate(hit, material, state, wi);
#endif
    bool backface = !hit.front_face;
    bool thinWalled = prism_mdl_thin_walled(material.info.y, state);
    Bsdf_evaluate_data data;
    data.k1 = -normalize(hit.d);
    data.k2 = normalize(wi);
    if (thinWalled) {
        data.ior1 = (float3)1.0f;
        data.ior2 = (float3)-1.0f;
    } else if (!backface) {
        data.ior1 = (float3)outsideIor;
        data.ior2 = (float3)-1.0f;
    } else {
        data.ior1 = (float3)-1.0f;
        data.ior2 = (float3)outsideIor;
    }
    data.bsdf_diffuse = (float3)0.0f;
    data.bsdf_glossy = (float3)0.0f;
    data.pdf = 0.0f;
    data.flags = 0;
#ifdef PRISM_OUTGOING_PROGRAMS
    g_prism_outgoing_direction = data.k1;
#endif
    const GpuShadingGeometry geometry = gpu_mdl_shading_geometry(hit, material, backface && thinWalled, state,
                                                                 data.k1, data.ior1, data.ior2);
    // A direction on the wrong side of the geometric surface: a zero BSDF.
    if (!gpu_mdl_side_allowed(geometry, hit, data.k1, data.k2, false, false)) {
        gpu_mdl_restore_geometry(geometry, state);
        result.valid = true;
        return result;
    }
#ifdef PRISM_MDL_BSDF_FLAGS
    // Only the lobes of k2's side contribute: DF_FLAGS_ALLOW_REFLECT (1) or _TRANSMIT (2).
    data.flags = dot(data.k1, state.geom_normal) * dot(data.k2, state.geom_normal) > 0.0f ? 1 : 2;
#endif
    const bool evaluated = prism_mdl_bsdf_evaluate(material.info.y, backface && thinWalled, data, state);
    if (!evaluated) {
        gpu_mdl_restore_geometry(geometry, state);
        return result;
    }
    // libbsdf's NaN from finite inputs (MDLMaterial::bsdf_inputs_finite): no evaluation.
    if (!(gpu_finite3(data.bsdf_diffuse) && gpu_finite3(data.bsdf_glossy) && isfinite(data.pdf)) &&
        gpu_finite3(data.k2) && gpu_bsdf_inputs_finite(state, data.k1)) {
        gpu_mdl_restore_geometry(geometry, state);
        return result;
    }
    float refraction = 1.0f;
    if (!thinWalled && dot(data.k1, state.geom_normal) * dot(data.k2, state.geom_normal) < 0.0f)
        refraction = gpu_mdl_refraction_scale(data.ior2);
    result.value = data.bsdf_diffuse + data.bsdf_glossy * refraction;
    result.diffuse = data.bsdf_diffuse;
    result.pdf = data.pdf;
    // MIS's density: the generated pdf function's (MDLMaterial::evaluateWithState), where it can weigh
    // anything.
    if (misDensity && any(result.value != 0.0f)) {
        Bsdf_pdf_data pd;
        pd.ior1 = data.ior1;
        pd.ior2 = data.ior2;
        pd.k1 = data.k1;
        pd.k2 = data.k2;
        pd.pdf = 0.0f;
        pd.flags = 0;
        if (prism_mdl_bsdf_pdf(material.info.y, backface && thinWalled, pd, state) && isfinite(pd.pdf))
            result.pdf = pd.pdf;
    }
    if ((material.info.w & kMaterialRefractionOnly) != 0u) result.pdf *= refraction;
    gpu_mdl_restore_geometry(geometry, state);
    result.valid = result.pdf >= 0.0f && isfinite(result.pdf);
    return result;
}

// The medium behind the front face (MDLMaterial::medium).
MediumCoefficients gpu_mdl_medium(GpuMaterial material, Shading_state_material state)
{
    MediumCoefficients m = noMedium();
    if (prism_mdl_thin_walled(material.info.y, state)) return m;
    m.sigmaA = max(prism_mdl_volume_absorption(material.info.y, state), (float3)0.0f);
    m.sigmaS = max(prism_mdl_volume_scattering(material.info.y, state), (float3)0.0f);
    const float g = prism_mdl_volume_anisotropy(material.info.y, state);
    m.g = isfinite(g) ? clamp(g, -0.99f, 0.99f) : 0.0f;
#if defined(PRISM_PHASE_LOBE_PROGRAMS) && PRISM_FEATURE_PHASE_LOBES
    float value1, weight0, weight1;
    const uint kind = prism_mdl_volume_phase(material.info.y, state, value1, weight0, weight1);
    if (kind != 0u) {
        const PhaseLobes lobes = makePhaseLobes(kind, g, value1, weight0, weight1);
        m.g = lobes.g0;
        m.g1 = lobes.g1;
        m.alpha1 = lobes.alpha1;
        m.weight1 = lobes.weight1;
    }
#endif
    m.valid = isfinite(m.sigmaA.x + m.sigmaA.y + m.sigmaA.z + m.sigmaS.x + m.sigmaS.y + m.sigmaS.z);
    return m;
}

// The refraction IOR of the interior behind the front face (MDLMaterial::
// interiorIor); false for thin-walled materials.
bool gpu_mdl_interior(GpuMaterial material, Shading_state_material state, out float ior)
{
    ior = 1.0f;
    if (prism_mdl_thin_walled(material.info.y, state)) return false;
    const float value = prism_mdl_ior(material.info.y, state).x;
    if (isfinite(value) && value > 0.0f) ior = value;
    return true;
}

#if (PRISM_FEATURE_THIN_WALLS || PRISM_FEATURE_MNEE) && !defined(PRISM_MATERIAL_CALLABLE)
// A shadow ray's sample of a thin wall (GpuBackend::thinSample): gpu_mdl_sample
// for a thin-walled material, through the dispatch of the thin walls'
// programs only (prism_mdl_*_thin), so shadow rays do not inline every
// program's BSDF a second time.
// Unlike gpu_mdl_sample it sets the BSDFs' surface (gpu_mdl_shading_geometry)
// only where the interpolated normal has the ray on its other side or several
// normals adapt to the triangle's: its callers keep only a null event (a
// cutout) or a straight transmission (k2 = -k1). For those the override
// changes neither the sample nor its weight elsewhere (k1
// lies on one side of both normals, so -k1 lies beyond both, and the
// thin-walled transmission flips about the shading normal either way), and an
// MNEE vertex with a leaning normal already fails the chain's refraction test
// about the geometric normal.
BsdfSample gpu_mdl_thin_sample(SurfaceHit hit, GpuMaterial material, inout Rng rng, float4 xi)
{
#ifdef PRISM_MDL_PROGRAM_TABLES
    const GpuMdlTables kept = gpu_mdl_keep_tables();
#endif
#ifdef PRISM_OUTGOING_PROGRAMS
    const float3 keptOutgoing = g_prism_outgoing_direction;
#endif
    Shading_state_material state;
    float opacity = material.params.w;
    if ((material.info.w & kMaterialConstantCutout) == 0u) {
        gpu_build_mdl_state(gpu_cutout_hit(hit), material, state);
        prism_mdl_init_thin(material.info.y, state);
        opacity = gpu_cutout_value(prism_mdl_cutout_thin(material.info.y, state));
    }
    gpu_build_mdl_state(hit, material, state);
    prism_mdl_init_thin(material.info.y, state);
    BsdfSample s = gpu_bsdf_sample_empty();
    if (opacity <= 0.0f || (opacity < 1.0f && rng.next() >= opacity)) {
        s = gpu_null_sample(hit);
    } else {
        const float3 wo = -normalize(hit.d);
        Bsdf_sample_data data;
        // A thin wall has air on both sides; smooth solid glass (manifold
        // next-event estimation) has air outside and its own IOR inside, so a
        // back face is left from the inside, as in gpu_mdl_sample.
        const bool thinWall = (material.info.w & kMaterialThinWall) != 0u;
        if (thinWall || hit.front_face) {
            data.ior1 = (float3)1.0f;
            data.ior2 = (float3)-1.0f;
        } else {
            data.ior1 = (float3)-1.0f;
            data.ior2 = (float3)1.0f;
        }
        data.k1 = wo;
        data.k2 = (float3)0.0f;
        data.xi = xi;
        data.pdf = 0.0f;
        data.bsdf_over_pdf = (float3)0.0f;
        data.event_type = 0;
        data.handle = 0;
#ifdef PRISM_MDL_BSDF_FLAGS
        data.flags = 3; // DF_FLAGS_ALLOW_REFLECT_AND_TRANSMIT
#else
        data.flags = 0;
#endif
#ifdef PRISM_OUTGOING_PROGRAMS
        g_prism_outgoing_direction = wo;
#endif
        // MDL's back-face BSDF belongs to thin-walled materials only; solid
        // glass uses its surface BSDF on both sides.
        g_prism_captured_normals = 0u;
        g_prism_captured_several = g_prism_captured_triangle = false;
        for (int pass = 0; pass < 2; ++pass) {
            g_prism_capture_normals = pass == 0;
            prism_mdl_bsdf_sample_thin(material.info.y, !hit.front_face && thinWall, data, state);
            g_prism_capture_normals = false;
            const bool several = g_prism_captured_several;
            if (several) g_prism_captured_normal = g_prism_captured_input = g_prism_geometry_normal;
            const float side = dot(g_prism_captured_normal, wo);
            const bool nearTriangle = several && g_prism_captured_triangle;
            if (pass == 1 || g_prism_captured_normals == 0u || !(side * dot(g_prism_geometry_normal, wo) > 0.0f) ||
                (!nearTriangle && side * dot(state.geom_normal, wo) > 0.0f)) break;
            g_prism_shading_normal = several ? g_prism_geometry_normal : state.geom_normal;
            g_prism_overrides_geometry = true;
            state.geom_normal = g_prism_captured_normal;
            data.xi = xi;  // libbsdf rescales it when it picks a lobe
            data.k2 = (float3)0.0f;
            data.pdf = 0.0f;
            data.bsdf_over_pdf = (float3)0.0f;
            data.event_type = 0;
        }
        g_prism_overrides_geometry = false;
        const bool libbsdfNonFinite = data.event_type != 0 &&
            !(gpu_finite3(data.bsdf_over_pdf) && gpu_finite3(data.k2) && isfinite(data.pdf)) &&
            gpu_bsdf_inputs_finite(state, wo);
        if (data.event_type != 0 && !libbsdfNonFinite) {
            s.scattered = true;
            s.wi = data.k2;
            s.color = data.bsdf_over_pdf;
            s.pdf = data.pdf;
            s.delta = (data.event_type & 4) != 0;
            s.transmitted = (data.event_type & 16) != 0; // BSDF_EVENT_TRANSMISSION
        }
    }
#ifdef PRISM_OUTGOING_PROGRAMS
    g_prism_outgoing_direction = keptOutgoing;
#endif
#ifdef PRISM_MDL_PROGRAM_TABLES
    gpu_mdl_restore_tables(kept);
#endif
    return s;
}
#endif

// MDLMaterial::prepare after normal mapping: the state after init.
void gpu_mdl_init_shading(inout GpuShading shading, GpuMaterial material)
{
    gpu_build_mdl_state(shading.surface, material, shading.state);
    prism_mdl_init(material.info.y, shading.state);
}

// MDLMaterial::evaluate_emission of an initialized state: the opacity times
// the emission toward the ray's origin. Through the dispatch of the programs
// with varying emission only (prism_mdl_*_emitter), so light samples do not
// inline every program's emission a second time.
float3 gpu_mdl_emitter_emission(SurfaceHit hit, GpuMaterial material, inout Shading_state_material state)
{
    const bool backface = !hit.front_face;
    float opacity = material.params.w;
    if ((material.info.w & kMaterialConstantCutout) == 0u) {
        Shading_state_material cutout;
        gpu_build_mdl_state(gpu_cutout_hit(hit), material, cutout);
        prism_mdl_init_emitter(material.info.y, cutout);
        opacity = gpu_cutout_value(prism_mdl_cutout_emitter(material.info.y, cutout));
    }
    if (backface && !prism_mdl_thin_walled_emitter(material.info.y, state)) return (float3)0.0f;
    const float3 intensity = prism_mdl_emission_intensity_emitter(material.info.y, backface, state);
    if (intensity.x <= 0.0f && intensity.y <= 0.0f && intensity.z <= 0.0f) return (float3)0.0f;
    Edf_evaluate_data data;
    data.k1 = -normalize(hit.d);
    data.cos = 0.0f;
    data.edf = (float3)0.0f;
    data.pdf = 0.0f;
    if (!prism_mdl_edf_evaluate_emitter(material.info.y, backface, data, state)) return (float3)0.0f;
    return opacity * (intensity * data.edf);
}

// The emission of a hit on a triangle of varying emission (light samples).
float3 gpu_mdl_emitter_radiance(SurfaceHit hit, GpuMaterial material)
{
#ifdef PRISM_MDL_PROGRAM_TABLES
    const GpuMdlTables kept = gpu_mdl_keep_tables();
#endif
    Shading_state_material state;
    gpu_build_mdl_state(hit, material, state);
    prism_mdl_init_emitter(material.info.y, state);
    const float3 radiance = gpu_mdl_emitter_emission(hit, material, state);
#ifdef PRISM_MDL_PROGRAM_TABLES
    gpu_mdl_restore_tables(kept);
#endif
    return radiance;
}

#endif // PRISM_CALL_MATERIALS
