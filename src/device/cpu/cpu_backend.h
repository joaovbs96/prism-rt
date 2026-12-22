#pragma once

// The CPU backend of the shared path tracer (shaders/integrator): Embree
// intersection through SceneManager and the CPU Material / Environment
// classes, including native MDL code.

#include "integrator/cpp/hlsl_math.h"
// The light AOVs are compiled in and gathered when a render asks for them
// (CpuPathTracer::aovs).
#define PRISM_LIGHT_AOVS 1
// The integrator's stages in the render profile (PRISM_RENDER_PROFILE).
#include "core/render_profile.h"
#define PRISM_PROFILE(stage) ::prism::profiling::Scope prismProfileScope(::prism::profiling::stage)
#if PRISM_HAS_OPENVDB
// Heterogeneous volumes (integrator/volumes.h; the grids' buffers in cpu_volumes.h).
#undef PRISM_FEATURE_VOLUMES // features.h's default, included before this file
#define PRISM_FEATURE_VOLUMES 1
#endif
#include "integrator/path_tracer.h"
#if PRISM_FEATURE_VOLUMES
#include "integrator/volume_grid.h"
#include "device/cpu/cpu_volumes.h"
#endif
#include "device/light_table.h"
#include "device/mnee_scene.h"
#include "device/opaque_occluders.h"
#include "device/cpu/cpu_placements.h"
#include "device/cpu/caustic_film.h"
#include "camera/camera_rays.h"
#include "scene/scene_manager.h"
#include "material/program/dispersion.h"

#include <algorithm>
#include <memory>
#include <optional>

namespace prism::device {

// The shared path tracer's types live in the global namespace; ::PathRay and
// ::RayFootprint are distinct from prism::PathRay and prism::RayFootprint.

struct CpuHit {
    SurfaceHit surface;
    ::Material* material = nullptr;
    const void* primvarMesh = nullptr;
    const void* instancePrimvars = nullptr;
    prism::ObjectSpace objectSpace;  // RayHit::objectSpace
    // RayHit::bary_derivatives
    float baryDerivatives[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    // A curve: thin, it bounds no medium.
    bool curve = false;
};

struct CpuShading {
    std::optional<RayHit> hit;   // after Material::perturbNormal
    ::Material* material = nullptr;
    bool thin = false;           // CpuHit::curve
    // prepare() results are only read through the shading context.
    mutable ::Material::PreparedShadingContext prepared;
};

inline Float3 ToFloat3(float3 v) { return Float3(v.x, v.y, v.z); }
inline float3 FromFloat3(Float3 const& v) { return float3(v.x(), v.y(), v.z()); }

struct CpuBackend {
    SceneManager* scene = nullptr;
    LightTable const* lights = nullptr;
    // CpuSceneState::placements (null: every question goes to the scene's maps).
    CpuPlacements const* placements = nullptr;
    Rng rng = {0u};

    CpuPlacement const* placement(unsigned id) const { return placements ? placements->find(id) : nullptr; }
    // SceneManager::getMaterial through the placement table.
    ::Material* materialOf(RTCRayHit const& raw) const
    {
        const unsigned id = raw.hit.instID[0] != RTC_INVALID_GEOMETRY_ID ? raw.hit.instID[0] : raw.hit.geomID;
        if (CpuPlacement const* p = placement(id))
            return CpuPlacements::MaterialOf(*p, raw.hit.primID, raw.hit.instID[0]);
        return scene->getMaterial(raw);
    }
    ::Material* materialOf(RayHit const& rh) const
    {
        if (CpuPlacement const* p = placement(unsigned(rh.geomid)))
            return CpuPlacements::MaterialOf(*p, rh.primid, rh.instid);
        return scene->getMaterial(rh);
    }
    // Whether a placement is an analytic-sphere geometry.
    bool sphereGeometry(int id) const
    {
        if (CpuPlacement const* p = placement(unsigned(id))) return p->sphere;
        auto geometry = scene->geometry.find(id);
        return geometry != scene->geometry.end() && geometry->second &&
               geometry->second->type == RTC_GEOMETRY_TYPE_SPHERE_POINT;
    }
    // Whether a placement is a curve geometry.
    bool curveGeometry(int id) const
    {
        if (CpuPlacement const* p = placement(unsigned(id))) return p->curve;
        auto geometry = scene->geometry.find(id);
        return geometry != scene->geometry.end() && geometry->second &&
               geometry->second->type == RTC_GEOMETRY_TYPE_ROUND_LINEAR_CURVE;
    }
    // The primitives that always block shadow rays (CpuSceneState::occluders;
    // null: none known, every shadow ray takes the per-hit path).
    OpaqueOccluders const* occluders = nullptr;
    // LightTable::lobes
    bool lobes = false;
    // CpuSceneState::culling
    bool culling = false;
    // A blurring render's motion layer (null: the static scene), the
    // sample's Embree ray time over it and MDL's animation_time (seconds).
    prism::motion::Layer const* motion = nullptr;
    float time = 0.0f;
    float animationTime = 0.0f;

    prism::PathRay ToQuery(::PathRay const& ray) const
    {
        prism::PathRay query;
        query.ray.time = time;
        query.motion = motion;
        query.ray.org_x = ray.ray.origin.x;
        query.ray.org_y = ray.ray.origin.y;
        query.ray.org_z = ray.ray.origin.z;
        query.ray.dir_x = ray.ray.direction.x;
        query.ray.dir_y = ray.ray.direction.y;
        query.ray.dir_z = ray.ray.direction.z;
        query.ray.tnear = ray.ray.tnear;
        query.ray.tfar = ray.ray.tfar;
        query.ray.mask = -1;
        query.footprint = ToFootprint(ray.footprint);
        return query;
    }

    // Whether a primitive that always blocks (OpaqueOccluders) lies on the
    // shadow ray. Without culling, one closest-hit query answers most rays:
    // a miss is visible, an opaque first hit blocks; only a cutout first hit
    // asks the opaque primitives behind it (an any-hit query). The closest
    // hit is kept for visible()'s first intersectNonOpaque (same ray), so an
    // unblocked ray is traced once, as before. With culling, the any-hit
    // query (which skips culled back faces) comes first.
    bool occludedByOpaque(::PathRay const& ray)
    {
        pending = false;
        if (!occluders) return false;
        RTCRay query = ToQuery(ray).ray;
        RTCScene top = motion && motion->scene ? motion->scene : scene->scene;
        if (occluders->allOpaque() || culling) return occluders->occluded(*scene, query, top);
        profiling::ShadowScope shadowScope;
        const RTCRayHit raw = scene->intersectRaw(ToQuery(ray));
        if (raw.hit.geomID != RTC_INVALID_GEOMETRY_ID) {
            const unsigned placement = raw.hit.instID[0] != RTC_INVALID_GEOMETRY_ID ? raw.hit.instID[0]
                                                                                   : raw.hit.geomID;
            if (occluders->opaquePrimitive(int(placement), raw.hit.primID)) return true;
            query.tnear = raw.ray.tfar;
            if (occluders->occluded(*scene, query, top)) return true;
        }
        pending = true;
        pendingRay = ray.ray;
        pendingHit = raw;
        return false;
    }

    bool mayHaveCutouts() { return !occluders || occluders->mayHaveCutouts(); }
    // A shadow ray's next crossing. When it is on a material that always
    // blocks, visible() reads nothing of the hit but that (with every surface
    // casting shadows, which holds without light linking), so the hit is not
    // prepared: same blockers, same random numbers, same image. Culled back
    // faces need the prepared hit's side, so culling takes the full path.
    CpuHit intersectNonOpaque(::PathRay const& ray)
    {
        profiling::ShadowScope shadowScope;
        const bool cached = pending && SameRay(pendingRay, ray.ray);
        pending = false;
        if (culling) return intersect(ray);
        const prism::PathRay query = ToQuery(ray);
        const RTCRayHit raw = cached ? pendingHit : scene->intersectRaw(query);
        if (raw.hit.geomID == RTC_INVALID_GEOMETRY_ID || scene->lightLinking)
            return Prepared(prepareHit(raw, query));
        ::Material* material = materialOf(raw);
        if (!material || !material->provenOpaque()) return Prepared(prepareHit(raw, query), material);
        CpuHit hit;
        hit.surface.valid = true;
        hit.surface.t = raw.ray.tfar;
        hit.surface.instance = raw.hit.instID[0] != RTC_INVALID_GEOMETRY_ID ? raw.hit.instID[0] : raw.hit.geomID;
        hit.surface.primitive = raw.hit.primID;
        hit.surface.offsetError = 0.0f;
        hit.material = material;
        return hit;
    }

    // occludedByOpaque's closest hit, for the next intersectNonOpaque of its ray.
    bool pending = false;
    ::Ray pendingRay;
    RTCRayHit pendingHit;
    static bool SameRay(::Ray const& a, ::Ray const& b)
    {
        return a.origin.x == b.origin.x && a.origin.y == b.origin.y && a.origin.z == b.origin.z &&
            a.direction.x == b.direction.x && a.direction.y == b.direction.y && a.direction.z == b.direction.z &&
            a.tnear == b.tnear && a.tfar == b.tfar;
    }

    // SceneManager::prepareHit with the placement's facts from the table.
    RayHit prepareHit(RTCRayHit const& raw, prism::PathRay const& query) const
    {
        if (raw.hit.geomID != RTC_INVALID_GEOMETRY_ID) {
            const unsigned id = raw.hit.instID[0] != RTC_INVALID_GEOMETRY_ID ? raw.hit.instID[0] : raw.hit.geomID;
            if (CpuPlacement const* p = placement(id)) return scene->prepareHit(raw, query, &p->hit);
        }
        return scene->prepareHit(raw, query);
    }

    // SceneManager::castRayCulled; without culling, one query prepared
    // through the placement table.
    CpuHit intersect(::PathRay const& ray)
    {
        if (culling) return Prepared(scene->castRayCulled(ToQuery(ray), culling));
        const prism::PathRay query = ToQuery(ray);
        return Prepared(prepareHit(scene->intersectRaw(query), query));
    }

    // `material`: the hit's material when already looked up.
    CpuHit Prepared(RayHit const& rh, ::Material* material = nullptr)
    {
        CpuHit hit;
        hit.surface = FromRayHit(rh);
        hit.primvarMesh = rh.primvarMesh;
        hit.instancePrimvars = rh.instancePrimvars;
        hit.objectSpace = rh.objectSpace;
        for (int i = 0; i < 4; ++i) hit.baryDerivatives[i] = rh.bary_derivatives[i];
        if (hit.surface.valid) hit.material = material ? material : materialOf(rh);
        if (hit.surface.valid && curveGeometry(rh.geomid)) {
            // The curve's radius scales its intersection error.
            CpuPlacement const* known = placement(unsigned(rh.geomid));
            auto const* curve = static_cast<CurveGeometry const*>(known ? known->geometry : scene->geometry.at(rh.geomid));
            hit.curve = true;
            hit.surface.offsetError = hitOffsetError(hit.surface.o, hit.surface.t,
                                                     curve->radiusAt(unsigned(rh.primid), rh.bary_u));
        }
        if (hit.surface.valid && sphereGeometry(rh.geomid)) {
            // An analytic sphere's radius scales its intersection error.
            CpuPlacement const* known = placement(unsigned(rh.geomid));
            Geometry* geometry = known ? known->geometry : scene->geometry.at(rh.geomid);
            float radius = 0.0f;
            if (geometry->analyticSphere(unsigned(rh.primid), nullptr, &radius))
                hit.surface.offsetError = hitOffsetError(hit.surface.o, hit.surface.t, radius);
        }
        return hit;
    }

    CpuShading prepare(CpuHit const& hit)
    {
        profiling::Scope timer(profiling::MaterialPrepare);
        CpuShading shading;
        shading.hit = ToRayHit(hit.surface);
        shading.hit->primvarMesh = hit.primvarMesh;
        shading.hit->instancePrimvars = hit.instancePrimvars;
        shading.hit->objectSpace = hit.objectSpace;
        for (int i = 0; i < 4; ++i) shading.hit->bary_derivatives[i] = hit.baryDerivatives[i];
        shading.hit->animation_time = animationTime;
        shading.material = hit.material;
        shading.thin = hit.curve;
        shading.hit->curve = hit.curve;
        hit.material->perturbNormal(*shading.hit);
        hit.material->prepare(*shading.hit, shading.prepared);
        return shading;
    }

    BsdfSample sample(CpuShading const& shading, float4 xi)
    {
        profiling::Scope timer(profiling::MaterialSample);
        shading.prepared.hasXi = true;
        shading.prepared.xi[0] = xi.x;
        shading.prepared.xi[1] = xi.y;
        shading.prepared.xi[2] = xi.z;
        shading.prepared.xi[3] = xi.w;
        const BRDFSample s = shading.material->samplePrepared(*shading.hit, rng.state, shading.prepared);
        const BsdfSample result = {FromFloat3(s.wi), FromFloat3(s.color), FromFloat3(s.emission), s.scattered,
                                   s.pdf, s.delta, s.null_event, s.transmitted};
        return result;
    }

    MediumCoefficients medium(CpuShading const& shading)
    {
        profiling::Scope timer(profiling::MaterialMedium);
        MediumCoefficients result = noMedium();
        const auto medium = shading.material->medium(*shading.hit, shading.prepared);
        if (!medium) return result;
        result.sigmaA = FromFloat3(medium->absorption);
        result.sigmaS = FromFloat3(medium->scattering);
        result.g = medium->anisotropy;
        if (medium->phaseKind != 0u) {
            const PhaseLobes lobes = makePhaseLobes(medium->phaseKind, medium->anisotropy, medium->secondValue,
                                                    medium->weights[0], medium->weights[1]);
            result.g = lobes.g0;
            result.g1 = lobes.g1;
            result.alpha1 = lobes.alpha1;
            result.weight1 = lobes.weight1;
        }
        result.valid = true;
        return result;
    }

    BsdfEvaluation evaluate(CpuShading const& shading, float3 wi, bool misDensity)
    {
        profiling::Scope timer(profiling::MaterialEvaluate);
        shading.prepared.misDensity = misDensity;
        const BRDFEvaluation e = shading.material->evaluatePrepared(*shading.hit, ToFloat3(wi), shading.prepared);
        const BsdfEvaluation result = {FromFloat3(e.value), e.pdf, e.valid, FromFloat3(e.diffuse)};
        return result;
    }

    // Texture streaming feedback weight (GPU devices only).
    void pathWeight(float3 const&) {}

    MaterialResult shade(CpuShading const& shading, MaterialQuery const& query)
    {
        MaterialResult result;
        shading.prepared.outsideIor = query.outsideIor;
        if (query.evaluateOnly) {
            result.sample = noBsdfSample();
            result.light =
                query.evaluateLight ? evaluate(shading, query.lightWi, query.lightPdf) : invalidBsdfEvaluation();
            result.medium = noMedium();
            result.interior = false;
            result.ior = 1.0f;
            result.sampleDiffuse = float3(0.0f);
            return result;
        }
        result.sample = sample(shading, query.xi);
        result.light = evaluatesLight(query, result.sample) ? evaluate(shading, query.lightWi, query.lightPdf)
                                                             : invalidBsdfEvaluation();
        result.medium = noMedium();
        result.interior = false;
        result.ior = 1.0f;
        if (!shading.thin && entersMedium(result.sample, shading.hit->front_face)) {
            result.medium = medium(shading);
            profiling::Scope timer(profiling::MaterialMedium);
            if (const auto ior = shading.material->interiorIor(*shading.hit, shading.prepared)) {
                result.interior = true;
                result.ior = *ior;
            }
        }
        // The diffuse part of the BSDF towards the sample (light lobes).
        result.sampleDiffuse = float3(0.0f);
        if (query.lobes && result.sample.scattered && !result.sample.delta && !result.sample.null_event)
            result.sampleDiffuse = diffuseFraction(evaluate(shading, result.sample.wi, false));
        return result;
    }

    // The object a hit belongs to, for nested dielectrics (mediumObjectId):
    // the placement, and for analytic spheres batched in one geometry the
    // sphere too.
    uint mediumObject(CpuHit const& hit)
    {
        return mediumObjectId(hit.surface.instance, hit.surface.primitive, sphereGeometry(int(hit.surface.instance)));
    }

    bool supportsNee(CpuShading const& shading) { return shading.material->supportsNee(*shading.hit); }
    bool reflectionOnly(CpuShading const& shading) { return shading.material->reflectionOnly(); }
    bool dispersive(CpuHit const& hit) { return hit.material && hit.material->dispersive(); }
    void setDispersionWavelength(float micrometres) { prism::SetDispersionWavelength(micrometres); }
    bool provenOpaque(CpuHit const& hit) { return hit.material->provenOpaque(); }
    bool thinTransmissive(CpuHit const& hit) { return hit.material && hit.material->thinTransmissive(); }

    // Manifold next-event estimation runs (CpuSceneState::mnee).
    bool mnee = false;
    bool mneeEnabled() const { return mnee; }
    // The boxes around MNEE's glass (MneeGlassBoxes); null: none known.
    prism::device::MneeGlassBounds const* mneeGlass = nullptr;
    // Whether the segment of `ray` (tnear to tfar) meets a box around MNEE's
    // glass, or the boxes are unknown or may have moved (a blurring render).
    bool mneeMayMeetGlass(::PathRay const& ray) const
    {
        if (!mneeGlass || !mneeGlass->complete || motion) return true;
        const float o[3] = {ray.ray.origin.x, ray.ray.origin.y, ray.ray.origin.z};
        const float d[3] = {ray.ray.direction.x, ray.ray.direction.y, ray.ray.direction.z};
        for (std::array<float, 6> const& box : mneeGlass->boxes) {
            float t0 = ray.ray.tnear;
            float t1 = ray.ray.tfar;
            for (int a = 0; a < 3 && t0 <= t1; ++a) {
                if (d[a] == 0.0f) {
                    if (o[a] < box[a] || o[a] > box[3 + a]) t1 = -INFINITY;
                    continue;
                }
                const float inv = 1.0f / d[a];
                float enter = (box[a] - o[a]) * inv;
                float leave = (box[3 + a] - o[a]) * inv;
                if (enter > leave) std::swap(enter, leave);
                t0 = std::max(t0, enter);
                t1 = std::min(t1, leave);
            }
            if (t0 <= t1) return true;
        }
        return false;
    }
    // Material::smoothGlassIor of the hit's material (0: not smooth glass).
    float smoothGlassIor(CpuHit const& hit) const { return hit.material ? hit.material->smoothGlassIor() : 0.0f; }
    // The hit's surface to first order (mnee.h): triangles by their
    // barycentrics, from the interpolated vertex positions and normals of the
    // placement, oriented as the hit's shading normal. Analytic spheres have
    // none (MNEE leaves glass spheres to the path tracer). On a blurring path
    // a moving placement's transform, and a deforming one's vertices and
    // normals, are those at the path's time, where prepareHit put the hit (as
    // a GPU pass, which places the scene at its instant).
    MneeFrame surfaceFrame(CpuHit const& hit) const
    {
        if (!hit.surface.valid || sphereGeometry(int(hit.surface.instance))) return invalidMneeFrame();
        CpuPlacement const* known = placement(hit.surface.instance);
        const SceneManager::HitPlacement facts = known ? known->hit : scene->hitPlacement(hit.surface.instance);
        if (!facts.geometry || facts.geometry->type != RTC_GEOMETRY_TYPE_TRIANGLE || !facts.interpolation)
            return invalidMneeFrame();
        prism::motion::MovingPlacement const* moving = motion ? motion->find(int(hit.surface.instance)) : nullptr;
        std::optional<SceneManager::PlacementTransform> movingTransform;
        SceneManager::PlacementTransform const* transform = facts.transform;
        if (moving && !moving->transform.empty()) {
            movingTransform.emplace(SceneManager::MovingTransformAt(*moving, time));
            transform = &*movingTransform;
        }
        float p[3], pu[3], pv[3], n[3], nu[3], nv[3];
        rtcInterpolate1(facts.interpolation, hit.surface.primitive, hit.surface.bary_u, hit.surface.bary_v,
                        RTC_BUFFER_TYPE_VERTEX, 0, p, pu, pv, 3);
        rtcInterpolate1(facts.interpolation, hit.surface.primitive, hit.surface.bary_u, hit.surface.bary_v,
                        RTC_BUFFER_TYPE_VERTEX_ATTRIBUTE, 0, n, nu, nv, 3);
        if (moving && moving->deformed && !moving->deformed->spheres &&
            !DeformedFrame(*moving->deformed, static_cast<Mesh const&>(*facts.geometry), hit, pu, pv, n, nu, nv))
            return invalidMneeFrame();
        auto apply = [](std::array<float, 9> const& m, const float* v) {
            return float3(v[0] * m[0] + v[1] * m[3] + v[2] * m[6], v[0] * m[1] + v[1] * m[4] + v[2] * m[7],
                          v[0] * m[2] + v[1] * m[5] + v[2] * m[8]);
        };
        MneeFrame f;
        float3 normal, du, dv;
        if (transform) {
            f.dpdu = apply(transform->tangent, pu);
            f.dpdv = apply(transform->tangent, pv);
            normal = apply(transform->normal, n);
            du = apply(transform->normal, nu);
            dv = apply(transform->normal, nv);
        } else {
            f.dpdu = float3(pu[0], pu[1], pu[2]);
            f.dpdv = float3(pv[0], pv[1], pv[2]);
            normal = float3(n[0], n[1], n[2]);
            du = float3(nu[0], nu[1], nu[2]);
            dv = float3(nv[0], nv[1], nv[2]);
        }
        const float len = length(normal);
        if (!(len > 0.0f) || !std::isfinite(len)) return invalidMneeFrame();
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
    // A deforming triangle's position derivatives (pu, pv) and normal with
    // its derivatives (n, nu, nv) at the path's time, in prototype space:
    // the steps' vertices and normals interpolated in time (the vertex
    // normals renormalised, as GpuMotion places them). Normals that do not
    // move keep the static mesh's. False: the steps do not cover the triangle.
    bool DeformedFrame(prism::motion::DeformedSteps const& deformed, Mesh const& mesh, CpuHit const& hit, float* pu,
                       float* pv, float* n, float* nu, float* nv) const
    {
        const size_t base = size_t(hit.surface.primitive) * 3;
        if (base + 2 >= mesh.indices.size()) return false;
        size_t k = 0;
        float f = 0.0f;
        prism::motion::StepWeights(deformed.steps, time, &k, &f);
        const size_t k1 = std::min<size_t>(k + 1, deformed.steps - 1);
        float const* a = deformed.positions(unsigned(k));
        float const* b = deformed.positions(unsigned(k1));
        if (!a || !b) return false;
        float3 corner[3], normal[3];
        for (int c = 0; c < 3; ++c) {
            const size_t v = mesh.indices[base + size_t(c)];
            if (v >= deformed.elements) return false;
            corner[c] = float3(a[3 * v] + f * (b[3 * v] - a[3 * v]), a[3 * v + 1] + f * (b[3 * v + 1] - a[3 * v + 1]),
                               a[3 * v + 2] + f * (b[3 * v + 2] - a[3 * v + 2]));
            if (!deformed.normals.empty()) {
                auto const& na = deformed.normals[k];
                auto const& nb = deformed.normals[k1];
                if (v >= na.size() || v >= nb.size()) return false;
                Float3 m = (1.0f - f) * na[v] + f * nb[v];
                if (dot(m, m) > 0.0f) m = m.normalize();
                normal[c] = float3(m.x(), m.y(), m.z());
            }
        }
        const float3 du = corner[1] - corner[0], dv = corner[2] - corner[0];
        pu[0] = du.x, pu[1] = du.y, pu[2] = du.z;
        pv[0] = dv.x, pv[1] = dv.y, pv[2] = dv.z;
        if (!deformed.normals.empty()) {
            const float u = hit.surface.bary_u, w = hit.surface.bary_v;
            const float3 m = normal[0] * (1.0f - u - w) + normal[1] * u + normal[2] * w;
            const float3 mu = normal[1] - normal[0], mv = normal[2] - normal[0];
            n[0] = m.x, n[1] = m.y, n[2] = m.z;
            nu[0] = mu.x, nu[1] = mu.y, nu[2] = mu.z;
            nv[0] = mv.x, nv[1] = mv.y, nv[2] = mv.z;
        }
        return true;
    }
    // Both faces of the hit emissive triangle emit (LightTable::emitters).
    bool emitterTwoSided(CpuHit const& hit) const
    {
        if (!lights || !hit.material) return false;
        auto found = lights->emitters.find(hit.material);
        return found != lights->emitters.end() && found->second.twoSided;
    }
    // Whether manifold next-event estimation connects to the hit emissive
    // triangle: constant emission, or varying through a diffuse EDF.
    bool emitterMnee(CpuHit const& hit) const
    {
        return hit.material && (!hit.material->variesEmission() || hit.material->diffuseEmission());
    }

    // The caustic pass (shaders/integrator/caustic.h): the hit material's
    // smooth lobes (Material::smoothLobes, smoothRefractionIor, noCutout).
    bool causticSmoothLobes(CpuHit const& hit) const { return hit.material && hit.material->smoothLobes(); }
    float causticIor(CpuHit const& hit) const { return hit.material ? hit.material->smoothRefractionIor() : 0.0f; }
    bool causticNoCutout(CpuHit const& hit) const { return !hit.material || hit.material->noCutout(); }
    // An emissive triangle the pass traces light paths from (constant emission).
    bool emitterCaustic(CpuHit const& hit) const { return hit.material && !hit.material->variesEmission(); }
    // The lights the pass traces from (LightTable::causticAlias).
    uint causticLightCount() const { return lights ? uint(lights->causticAlias.size()) : 0u; }
    float4 causticAlias(uint i) const { return lights->causticAlias[i]; }
    // The pass's film: the pixels traced this round and the light paths' sums.
    CausticFilm* causticFilm = nullptr;
    bool causticTraced(uint pixel) const { return causticFilm && causticFilm->traced(pixel); }
    void causticSplat(uint pixel, float3 value)
    {
        if (causticFilm) causticFilm->add(pixel, value, rng.next());
    }
    // The wall's BSDF sampled towards -hit.surface.d at xi, as a path's vertex
    // samples it (perturbNormal, prepare).
    BsdfSample thinSample(CpuHit const& hit, float4 xi)
    {
        const CpuShading shading = prepare(hit);
        return sample(shading, xi);
    }
    float cutoutOpacity(CpuHit const& hit)
    {
        profiling::Scope timer(profiling::Cutout);
        RayHit rh = ToRayHit(hit.surface);
        rh.primvarMesh = hit.primvarMesh;
        rh.instancePrimvars = hit.instancePrimvars;
        rh.objectSpace = hit.objectSpace;
        for (int i = 0; i < 4; ++i) rh.bary_derivatives[i] = hit.baryDerivatives[i];
        rh.animation_time = animationTime;
        rh.curve = hit.curve;
        return hit.material->cutoutOpacity(rh);
    }

    float3 environmentRadiance(float3 direction, float angular)
    {
        profiling::Scope timer(profiling::Environment);
        return FromFloat3(scene->environment->radiance(
            ToFloat3(direction), prism::DirectionFootprint{angular, scene->textureFiltering}));
    }

    EnvironmentLightSample sampleEnvironment(float4 u, float angular)
    {
        profiling::Scope timer(profiling::Environment);
        const float point[4] = {u.x, u.y, u.z, u.w};
        const ::EnvironmentSample s = scene->environment->sampleDirectionUniform(
            point, prism::DirectionFootprint{angular, scene->textureFiltering});
        const EnvironmentLightSample result = {FromFloat3(s.wi), FromFloat3(s.radiance), s.pdf};
        return result;
    }

    float environmentPdf(float3 direction)
    {
        profiling::Scope timer(profiling::Environment);
        return scene->environment->directionPdf(ToFloat3(direction));
    }

    bool lightLobes() { return lobes; }
    // The approximate preview (PathTracer::approx).
    bool approximate = false;
    bool approximatePreview() { return approximate; }
    // PRISM_TMP: comparison switches (PRISM_TMP_PREVIEW_*, cpu_device.cpp).
    uint32_t approximateShadows = 1u;
    bool approximatePastSharp = false;
    uint32_t approximateShadowSamples() { return approximateShadows; }
    bool approximateGuidePastSharp() { return approximatePastSharp; }
    EnvironmentLobes environmentLobes(float3 direction, float angular)
    {
        profiling::Scope timer(profiling::Environment);
        Color3 diffuse, specular;
        EnvironmentRadianceLobes(scene->environment, ToFloat3(direction),
                                 prism::DirectionFootprint{angular, scene->textureFiltering}, &diffuse, &specular);
        const EnvironmentLobes result = {FromFloat3(diffuse), FromFloat3(specular)};
        return result;
    }

    uint lightCount() { return lights ? uint(lights->records.size()) : 0u; }
    uint analyticLightCount() { return lights ? lights->analyticCount : 0u; }
    // (A light table with moving lights takes CpuMovingLightsBackend.)
    LightRecord light(uint i) { return lights->records[i]; }
    float4 lightAlias(uint i) { return lights->alias[i]; }
    float3 lightTexture(uint texture, float2 st)
    {
        if (!lights || texture >= lights->textures.size()) return float3(1.0f);
        // As the GPU devices sample it: bilinear over the whole image,
        // clamped to the edge texels.
        return FromFloat3(lights->textures[texture]->sampleBilinearClamped(st.x, st.y));
    }
    uint lightLinkMask(CpuHit const& hit) { return linkMasks(hit).first; }
    uint shadowLinkMask(CpuHit const& hit) { return linkMasks(hit).second; }
    std::pair<uint32_t, uint32_t> linkMasks(CpuHit const& hit) const
    {
        if (!scene->lightLinking) return {~0u, ~0u};
        if (CpuPlacement const* p = placement(hit.surface.instance)) return p->linkMasks;
        auto found = scene->placement_link_masks.find(int(hit.surface.instance));
        return found == scene->placement_link_masks.end() ? std::pair<uint32_t, uint32_t>{0u, 0u}
                                                          : found->second;
    }

    float emitterPdfArea(CpuHit const& hit)
    {
        if (!lights || !hit.material) return 0.0f;
        // PRISM_MOTION_LIGHTS=bsdf: moving emitters are not in the table.
        if (motion && motion->movingIds.contains(int(hit.surface.instance))) return 0.0f;
        if (!lights->varyingEmitters.empty()) {
            CpuPlacement const* p = placement(hit.surface.instance);
            std::vector<float> const* densities = nullptr;
            if (p) densities = p->varyingEmitter;
            else if (auto found = lights->varyingEmitters.find(int(hit.surface.instance));
                     found != lights->varyingEmitters.end())
                densities = &found->second;
            if (densities && hit.surface.primitive < densities->size()) {
                const float density = (*densities)[hit.surface.primitive];
                if (density != 0.0f) return density < 0.0f && !hit.surface.front_face ? 0.0f : std::abs(density);
            }
        }
        if (lights->emitters.empty()) return 0.0f;
        auto found = lights->emitters.find(hit.material);
        if (found == lights->emitters.end()) return 0.0f;
        if (!found->second.twoSided && !hit.surface.front_face) return 0.0f;
        if (CpuPlacement const* p = placement(hit.surface.instance)) return p->triangle ? found->second.pdfArea : 0.0f;
        auto geometry = scene->geometry.find(int(hit.surface.instance));
        if (geometry == scene->geometry.end() || !geometry->second ||
            geometry->second->type != RTC_GEOMETRY_TYPE_TRIANGLE)
            return 0.0f;
        return found->second.pdfArea;
    }
    bool varyingEmitters() const { return lights && !lights->varyingEmitters.empty(); }

    uint emitterSphere(CpuHit const& hit)
    {
        if (!lights || lights->sphereEmitters.empty()) return kNoEmitterSphere;
        std::vector<uint32_t> const* spheres = nullptr;
        if (CpuPlacement const* p = placement(hit.surface.instance)) spheres = p->sphereEmitters;
        else if (auto found = lights->sphereEmitters.find(int(hit.surface.instance));
                 found != lights->sphereEmitters.end())
            spheres = &found->second;
        if (!spheres || hit.surface.primitive >= spheres->size()) return kNoEmitterSphere;
        return (*spheres)[hit.surface.primitive];
    }

    // The emission of a varying-emission triangle at the light sample: the
    // material at the hit `ray` makes there.
    float3 emitterRadiance(LightRecord const& light, float2 barycentrics, ::PathRay const& ray, float distance)
    {
        profiling::Scope timer(profiling::Emission);
        using namespace light_table_detail;
        const int placement = int(asuint(light.p0.w));
        auto found = scene->geometry.find(placement);
        if (found == scene->geometry.end() || !found->second || !found->second->geom) return float3(0.0f);
        auto* mesh = dynamic_cast<Mesh*>(found->second);
        if (!mesh || size_t(light.info.z) * 3 + 2 >= mesh->indices.size()) return float3(0.0f);
        float const* vertices = static_cast<float const*>(
            rtcGetGeometryBufferData(found->second->geom, RTC_BUFFER_TYPE_VERTEX, 0));
        if (!vertices) return float3(0.0f);
        EmitterTriangle triangle;
        triangle.placement = placement;
        triangle.primitive = light.info.z;
        triangle.instanced = scene->intersection_geometry.contains(placement);
        const unsigned* idx = &mesh->indices[3 * size_t(light.info.z)];
        Float3 a(vertices[3 * idx[0]], vertices[3 * idx[0] + 1], vertices[3 * idx[0] + 2]);
        Float3 b(vertices[3 * idx[1]], vertices[3 * idx[1] + 1], vertices[3 * idx[1] + 2]);
        Float3 c(vertices[3 * idx[2]], vertices[3 * idx[2] + 1], vertices[3 * idx[2] + 2]);
        // A moving emitter (a blurring render): at the path's time.
        prism::motion::Layer const* layer = motion && lights->layer && motion->find(placement) ? motion : nullptr;
        if (layer) {
            Float3 local[3], world[3];
            if (MovingTriangle(*scene, *layer, placement, light.info.z, false, time, local, world)) {
                a = local[0];
                b = local[1];
                c = local[2];
            }
        }
        triangle.objectNormal = cross(b - a, c - a);
        triangle.material = PrimitiveMaterial(*scene, placement, found->second, light.info.z, triangle.instanced);
        if (!triangle.material) return float3(0.0f);
        RayHit hit = EmitterHit(*scene, triangle, barycentrics.x, barycentrics.y, ToFloat3(ray.ray.origin),
                                ToFloat3(ray.ray.direction), distance, ToFootprint(ray.footprint), layer, time);
        hit.animation_time = animationTime;
        return FromFloat3(NonNegative(triangle.material->emittedRadiance(hit)));
    }

    // A preview's depth limit (TraceOverrides::depthLimit; 0: the scene's).
    int depthLimit = 0;
    int maxDepth() { return depthLimit > 0 ? std::min(depthLimit, scene->max_depth) : scene->max_depth; }
    int rouletteDepth() { return scene->rr_min_depth; }
    bool environmentMis() { return scene->environmentSampling; }

#if PRISM_FEATURE_VOLUMES
    // CpuSceneState::volumes (null: none).
    CpuVolumes const* volumes = nullptr;
    uint volumeCount() const { return volumes ? volumes->volumeCount : 0u; }
    uint volumeEmissionCount() const { return volumes ? uint(volumes->records.size()) - volumes->volumeCount : 0u; }
    VolumeRecord volume(uint i) const { return volumes->records[i]; }
    float volumeDensity(uint i, float3 index) const
    {
        return max(0.0f, volumeGridSampleIndex(volumes->buffers[i], 0u, index));
    }
    float volumeMajorant(uint i, uint cell) const { return volumes->majorants[i][cell]; }
    bool volumeStepsLeft(uint steps) const { return steps <= kVolumeMaxSteps; }
    float3 volumeTable(uint i, uint node, uint column) const
    {
        float const* entry = volumes->tables[i] + size_t(node) * 6u + size_t(column) * 3u;
        return float3(entry[0], entry[1], entry[2]);
    }
    void volumeStepCap() const { volumes->set->stepCaps.fetch_add(1u, std::memory_order_relaxed); }
    void volumeMajorantMiss() const { volumes->set->majorantMisses.fetch_add(1u, std::memory_order_relaxed); }
    void volumeEventCap() const { volumes->set->eventCaps.fetch_add(1u, std::memory_order_relaxed); }
    int maxVolumeDepth() const { return scene->max_volume_depth; }
#endif

    static prism::RayFootprint ToFootprint(::RayFootprint const& f)
    {
        prism::RayFootprint r;
        r.dOdx = ToFloat3(f.dOdx);
        r.dOdy = ToFloat3(f.dOdy);
        r.dDdx = ToFloat3(f.dDdx);
        r.dDdy = ToFloat3(f.dDdy);
        r.width = f.width;
        r.spread = f.spread;
        r.exact = f.exact;
        return r;
    }

    static ::RayFootprint FromFootprint(prism::RayFootprint const& f)
    {
        const ::RayFootprint r = {FromFloat3(f.dOdx), FromFloat3(f.dOdy), FromFloat3(f.dDdx), FromFloat3(f.dDdy),
                                f.width, f.spread, f.exact};
        return r;
    }

    static SurfaceHit FromRayHit(RayHit const& rh)
    {
        SurfaceHit hit;
        hit.valid = rh.geomid != int(RTC_INVALID_GEOMETRY_ID);
        hit.p = FromFloat3(rh.p);
        hit.o = FromFloat3(rh.o);
        hit.d = FromFloat3(rh.d);
        hit.n = FromFloat3(rh.n);
        hit.n_g = FromFloat3(rh.n_g);
        hit.tangent = FromFloat3(rh.tangent);
        hit.bitangent_sign = rh.bitangent_sign;
        hit.u = rh.u;
        hit.v = rh.v;
        hit.front_face = rh.front_face;
        hit.t = rh.t;
        hit.instance = uint(rh.geomid);
        hit.primitive = uint(rh.primid);
        hit.offsetError = hit.valid ? hitOffsetError(hit.o, hit.t, 0.0f) : 0.0f;
        hit.ray_footprint = FromFootprint(rh.ray_footprint);
        hit.texture_footprint = {rh.texture_footprint.dudx, rh.texture_footprint.dvdx, rh.texture_footprint.dudy,
                                 rh.texture_footprint.dvdy, rh.texture_footprint.valid,
                                 rh.texture_footprint.fallback,
                                 rh.texture_footprint.filtering == prism::TextureFiltering::Filtered};
        hit.dpdx = FromFloat3(rh.dpdx);
        hit.dpdy = FromFloat3(rh.dpdy);
        hit.bary_u = rh.bary_u;
        hit.bary_v = rh.bary_v;
        hit.vertex0 = hit.vertex1 = hit.vertex2 = 0u;
        hit.prototype = 0u;
        hit.instanceRecord = 0xffffffffu;
        return hit;
    }

    static RayHit ToRayHit(SurfaceHit const& hit)
    {
        RTCRayHit miss{};
        miss.hit.geomID = RTC_INVALID_GEOMETRY_ID;
        RayHit rh(miss);
        rh.p = ToFloat3(hit.p);
        rh.o = ToFloat3(hit.o);
        rh.d = ToFloat3(hit.d);
        rh.n = ToFloat3(hit.n);
        rh.n_g = ToFloat3(hit.n_g);
        rh.n_s = Float3(0.0f);
        rh.tangent = ToFloat3(hit.tangent);
        rh.bitangent_sign = hit.bitangent_sign;
        rh.u = hit.u;
        rh.v = hit.v;
        rh.front_face = hit.front_face;
        rh.t = hit.t;
        rh.geomid = int(hit.instance);
        rh.prototypeid = int(hit.instance);
        rh.primid = int(hit.primitive);
        rh.instid = int(RTC_INVALID_GEOMETRY_ID);
        rh.ray_footprint = ToFootprint(hit.ray_footprint);
        rh.texture_footprint.dudx = hit.texture_footprint.dudx;
        rh.texture_footprint.dvdx = hit.texture_footprint.dvdx;
        rh.texture_footprint.dudy = hit.texture_footprint.dudy;
        rh.texture_footprint.dvdy = hit.texture_footprint.dvdy;
        rh.texture_footprint.valid = hit.texture_footprint.valid;
        rh.texture_footprint.fallback = hit.texture_footprint.fallback;
        rh.texture_footprint.filtering = hit.texture_footprint.filtered
            ? prism::TextureFiltering::Filtered : prism::TextureFiltering::Bilinear;
        rh.dpdx = ToFloat3(hit.dpdx);
        rh.dpdy = ToFloat3(hit.dpdy);
        rh.bary_u = hit.bary_u;
        rh.bary_v = hit.bary_v;
        return rh;
    }
};

using CpuPathTracer = PathTracer<CpuBackend, CpuHit, CpuShading>;

// A blurring render whose light table holds moving lights
// (LightTable::moving): they are placed at the path's time, the same for
// light samples and hits, so MIS weighs both strategies at one instant. Its
// own path tracer instantiation, so renders without moving lights run the
// static backend's code unchanged.
struct CpuMovingLightsBackend : CpuBackend {
    // The first kMovedCache records placed once per sample, and the
    // transform the path last asked for.
    static constexpr uint kMovedCache = 16;
    LightRecord moved[kMovedCache];
    uint32_t movedSet = 0;
    light_table_detail::PlacementAtTime placement;

    LightRecord light(uint i)
    {
        if (lights->movingOf[i] < 0) return lights->records[i];
        if (i >= kMovedCache) return MovedLightRecord(*lights, *scene, i, time, &placement);
        if (!(movedSet & (1u << i))) {
            moved[i] = MovedLightRecord(*lights, *scene, i, time, &placement);
            movedSet |= 1u << i;
        }
        return moved[i];
    }
    float4 lightAlias(uint i)
    {
        if (lights->movingShaping.empty()) return lights->alias[i];
        return MovedAliasEntry(*lights, i, time, &placement);
    }
    // A hit on a moving emitter: its record's density at the path's time.
    float emitterPdfArea(CpuHit const& hit)
    {
        if (!lights || !hit.material) return 0.0f;
        auto found = lights->movingEmitters.find(int(hit.surface.instance));
        if (found == lights->movingEmitters.end()) return CpuBackend::emitterPdfArea(hit);
        if (hit.surface.primitive >= found->second.size()) return 0.0f;
        const uint32_t index = found->second[hit.surface.primitive];
        if (index == ~0u) return 0.0f;
        const LightRecord record = MovedLightRecord(*lights, *scene, index, time, &placement);
        if (!(record.v.w > 0.0f)) return 0.0f;
        if ((record.info.y & kLightTwoSided) == 0u && !hit.surface.front_face) return 0.0f;
        return record.n.w / record.v.w;
    }
};

using CpuMovingLightsPathTracer = PathTracer<CpuMovingLightsBackend, CpuHit, CpuShading>;

// `cameraToWorld`: the camera's transform at the sample's time (a blurring
// render's), or null: camera.cameraToWorld.
inline CameraParams ToCameraParams(prism::CameraRayParameters const& camera,
                                   prism::Matrix4d const* cameraToWorld = nullptr)
{
    CameraParams params;
    prism::Matrix4d const& toWorld = cameraToWorld ? *cameraToWorld : camera.cameraToWorld;
    for (int r = 0; r < 4; ++r) {
        params.inverseProjection[r] = float4(float(camera.inverseProjection[r][0]),
            float(camera.inverseProjection[r][1]), float(camera.inverseProjection[r][2]),
            float(camera.inverseProjection[r][3]));
        params.cameraToWorld[r] = float4(float(toWorld[r][0]), float(toWorld[r][1]),
            float(toWorld[r][2]), float(toWorld[r][3]));
    }
    params.nearClip = camera.nearClip;
    params.farClip = camera.farClip;
    params.apertureRadius = float(camera.apertureRadius);
    params.focusDistance = float(camera.focusDistance);
    params.orthographic = camera.orthographic;
    return params;
}

} // namespace prism::device
