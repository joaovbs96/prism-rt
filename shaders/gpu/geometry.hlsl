// GPU ray-query results and the analytic sphere test, shared by the GPU kernels.

#pragma once

// Committed result of a closest-hit ray query.
struct GpuRawHit {
    bool hit;
    uint instance;        // top-level instance index
    uint primitive;       // primitive index in the instance's prototype
    float t;
    float2 barycentrics;  // triangles: weights of the second and third vertex
    float3 objectOrigin;  // object-space ray (spheres)
    float3 objectDirection;
#if PRISM_FEATURE_CURVES
    float curveU;         // curves: along the piece, and the object-space normal (round_cone.h)
    float3 curveNormal;
#endif
};

// Embree's sphere-point test: the nearest root within [tmin, tmax], else the
// farther one. Returns a negative distance on a miss.
// As Embree computes it: the ray's closest approach to the centre, then half
// the chord from the squared radius less the squared distance of that
// closest point. The textbook quadratic (b * b - a * c) loses the
// discriminant to cancellation when the sphere is small against its
// distance (b * b and a * c are both near |o - center|^2): hit points then
// land inside or outside the sphere by more than the spawned rays' offset,
// and the paths that leave them hit the sphere again. How often depended
// on how the GPU compiler rounded that difference, so the compute kernel and
// the callable layout's raygen shader rendered such scenes differently, both
// darker than the CPU device.
float gpu_intersect_sphere(float3 origin, float3 direction, float4 sphere,
                                        float tmin, float tmax)
{
    const float a = dot(direction, direction);
    if (!(a > 0.0f)) return -1.0f;
    const float3 c0 = float3(sphere.x, sphere.y, sphere.z) - origin;
    const float projection = dot(c0, direction) / a;
    const float3 perpendicular = c0 - projection * direction;
    const float l2 = dot(perpendicular, perpendicular);
    const float r2 = sphere.w * sphere.w;
    if (!(l2 <= r2)) return -1.0f;
    const float chord = sqrt((r2 - l2) / a);
    const float t0 = projection - chord;
    const float t1 = projection + chord;
    if (t0 >= tmin && t0 <= tmax) return t0;
    if (t1 >= tmin && t1 <= tmax) return t1;
    return -1.0f;
}


#if PRISM_FEATURE_CURVES
#include "integrator/round_cone.h"
#if PRISM_FEATURE_CUBIC_CURVES
#include "integrator/round_cubic.h"

// A box of a curve prototype with cubic segments, and where its segment's data is
// in the spheres' array (kProtoCurves).
struct GpuCubicBox {
    uint part;         // of the segment's boxes
    float boxes;       // per segment
    float4 record;
    uint segment;      // CubicCurves' indices
    uint curve;
    uint guard;        // the box's first guard
    uint end;          // the segment's first end
    uint controls;     // the segment's first control point
};
GpuCubicBox gpu_cubic_box(GpuPrototype proto, uint primitive)
{
    const uint bits = proto.attributes.z & kCubicBoxBits;
    const uint segments = proto.info.w >> bits;
    GpuCubicBox box;
    box.segment = primitive >> bits;
    box.part = primitive - (box.segment << bits);
    box.boxes = float(1u << bits);
    box.record = gpu_sphere(proto.info.z + box.segment);
    const uint first = asuint(box.record.x);
    box.curve = first - 3u * box.segment;
    const uint guards = proto.info.z + segments;
    const uint ends = guards + proto.info.w + proto.attributes.w;
    box.guard = guards + primitive + box.curve;
    box.end = ends + box.segment + box.curve;
    box.controls = ends + segments + proto.attributes.w + first;
    return box;
}

RoundCubic gpu_cubic_segment(GpuCubicBox box)
{
    const uint c = box.controls;
    RoundCubic segment;
    segment.c0 = gpu_sphere(c);
    segment.c1 = gpu_sphere(c + 1u);
    segment.c2 = gpu_sphere(c + 2u);
    segment.c3 = gpu_sphere(c + 3u);
    return segment;
}
#endif

// Piece `primitive` of a curve prototype (kProtoCurves) against an
// object-space ray; a cubic segment's box gives the u along the segment.
// Curves are thin: as in the CPU device's Embree filter, a ray starting inside
// a tube leaves it without a hit (exit roots dropped).
RoundConeHit gpu_intersect_curve(GpuPrototype proto, uint primitive, float3 origin, float3 direction, float tmin,
                                 float tmax)
{
#if PRISM_FEATURE_CUBIC_CURVES
    if (proto.attributes.z != kAttributeAbsent) {
        RoundConeHit result;
        result.t = -1.0f;
        result.u = 0.0f;
        result.ng = float3(0.0f, 0.0f, 0.0f);
        // Most boxes a ray enters hold the curve elsewhere.
        const GpuCubicBox box = gpu_cubic_box(proto, primitive);
        if (!roundCubicNear(origin, direction, gpu_sphere(box.guard), gpu_sphere(box.guard + 1u), tmin, tmax))
            return result;
        const uint flags = asuint(box.record.y);
        const RoundCubic segment = gpu_cubic_segment(box);
        float3 before = float3(0.0f, 0.0f, 0.0f), after = before;
        if ((flags & kCurveLeft) != 0u) before = segment.c0.xyz - gpu_sphere(box.controls - 1u).xyz;
        if ((flags & kCurveRight) != 0u) after = gpu_sphere(box.controls + 4u).xyz - segment.c3.xyz;
        const RoundCubicHit cubic = roundCubicIntersect(
            origin, direction, segment, float(box.part) / box.boxes, float(box.part + 1u) / box.boxes,
            (proto.attributes.z >> kCubicCapsulesShift) & 0xffu, (proto.attributes.z >> kCubicSolvesShift) & 0xffu,
            flags & (kRoundCubicBefore | kRoundCubicAfter), before, after, tmin, tmax, false);
        result.t = cubic.t;
        result.u = cubic.u;
        result.ng = cubic.ng;
        return result;
    }
#endif
    const float4 piece = gpu_sphere(proto.info.z + primitive);
    const uint a = asuint(piece.x);
    const uint flags = asuint(piece.y);
    const uint vertices = proto.info.z + proto.info.w;
    const bool left = (flags & kCurveLeft) != 0u;
    const bool right = (flags & kCurveRight) != 0u;
    const float4 v0 = gpu_sphere(vertices + a);
    const float4 v1 = gpu_sphere(vertices + a + 1u);
    const float4 vL = left ? gpu_sphere(vertices + a - 1u) : v0;
    const float4 vR = right ? gpu_sphere(vertices + a + 2u) : v1;
    return roundConeIntersect(origin, direction, v0, v1, vL, vR, left, right, tmin, tmax, false);
}
#endif

// prism:geometry:honorDoubleSided in the traversal hardware
// (PRISM_HARDWARE_CULLING, set by the host): every query culls back-facing
// triangles, except in the instances that disable it (double-sided ones, and
// those the shader culls itself below); the host flips the facing of
// instances whose front face, as gpu_intersect decides it, is the
// object-space back face.
#ifndef PRISM_HARDWARE_CULLING
#define PRISM_HARDWARE_CULLING 0
#endif
#if PRISM_FEATURE_CULLING && PRISM_HARDWARE_CULLING
#define PRISM_TRACE_FLAGS RAY_FLAG_CULL_BACK_FACING_TRIANGLES
#define PRISM_OCCLUSION_FLAGS (RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_BACK_FACING_TRIANGLES)
#else
#define PRISM_TRACE_FLAGS RAY_FLAG_NONE
#define PRISM_OCCLUSION_FLAGS RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH
#endif

// prism:geometry:honorDoubleSided: whether a candidate triangle is a culled back face:
// its instance and primitive are marked (kInstanceCullBackFaces,
// kPrimitiveCullBackFace) and the ray does not see its front face, as
// gpu_intersect decides front_face (the geometric normal in world space,
// flipped with the instance's orientation).
bool gpu_culled_triangle(uint instanceIndex, uint primitive, float3 direction)
{
#if !PRISM_FEATURE_CULLING
    return false;
#else
    const GpuInstance inst = gpu_instance(instanceIndex);
    if ((inst.info.y & kInstanceCullBackFaces) == 0u) return false;
    if ((gpu_primitive_material(inst.info.z + primitive) & kPrimitiveCullBackFace) == 0u) return false;
    const GpuPrototype proto = gpu_prototype(inst.info.x);
    if (proto.info.x != kProtoTriangles) return false;
    const uint base = 3u * (proto.info.z + primitive);
    const float3 p0 = gpu_position(proto.info.y + gpu_index(base));
    const float3 p1 = gpu_position(proto.info.y + gpu_index(base + 1u));
    const float3 p2 = gpu_position(proto.info.y + gpu_index(base + 2u));
    float3 ng = cross(p1 - p0, p2 - p0);
    if ((inst.info.y & kInstancePlacement) != 0u) {
        ng = float3(dot(ng, inst.normalColumns[0].xyz), dot(ng, inst.normalColumns[1].xyz),
                    dot(ng, inst.normalColumns[2].xyz));
        if ((inst.info.y & kInstanceFlip) != 0u) ng = -ng;
    }
    return !(dot(direction, normalize(ng)) < 0.0f);
#endif
}

// Closest hit among the instances selected by `mask`.
GpuRawHit gpu_trace(Ray ray, uint mask)
{
    RaytracingAccelerationStructure scene = sceneStructure();
    RayDesc desc;
    desc.Origin = ray.origin;
    desc.Direction = ray.direction;
    desc.TMin = ray.tnear;
    // An empty interval (a medium scatter distance below the transport
    // epsilon) misses, as in Embree; ray queries require TMin <= TMax.
    const bool empty = !(ray.tnear <= ray.tfar);
    desc.TMax = empty ? ray.tnear : ray.tfar;
    RayQuery<PRISM_TRACE_FLAGS> query;
    query.TraceRayInline(scene, PRISM_TRACE_FLAGS, empty ? 0u : mask, desc);
#if PRISM_FEATURE_CURVES
    // The committed curve hit's attributes, from its intersection.
    float curveU = 0.0f;
    float3 curveNormal = float3(0.0f, 0.0f, 0.0f);
#endif
    while (query.Proceed()) {
#if PRISM_FEATURE_SPHERES || PRISM_FEATURE_CURVES
        if (query.CandidateType() == CANDIDATE_PROCEDURAL_PRIMITIVE) {
            GpuInstance inst = gpu_instance(query.CandidateInstanceIndex());
            GpuPrototype proto = gpu_prototype(inst.info.x);
#if PRISM_FEATURE_CURVES
            if (proto.info.x == kProtoCurves) {
                const RoundConeHit curve = gpu_intersect_curve(
                    proto, query.CandidatePrimitiveIndex(), query.CandidateObjectRayOrigin(),
                    query.CandidateObjectRayDirection(), query.RayTMin(), query.CommittedRayT());
                if (curve.t >= 0.0f) {
                    query.CommitProceduralPrimitiveHit(curve.t);
                    curveU = curve.u;
                    curveNormal = curve.ng;
                }
            } else
#endif
            {
#if PRISM_FEATURE_SPHERES
            float4 sphere = gpu_sphere(proto.info.z + query.CandidatePrimitiveIndex());
            float t = gpu_intersect_sphere(query.CandidateObjectRayOrigin(),
                                           query.CandidateObjectRayDirection(), sphere,
                                           query.RayTMin(), query.CommittedRayT());
            if (t >= 0.0f) query.CommitProceduralPrimitiveHit(t);
#endif
            }
        } else
#endif
        if (!gpu_culled_triangle(query.CandidateInstanceIndex(), query.CandidatePrimitiveIndex(),
                                        ray.direction)) {
            query.CommitNonOpaqueTriangleHit();
        }
    }
    GpuRawHit hit;
    hit.hit = false;
    hit.instance = 0u;
    hit.primitive = 0u;
    hit.t = ray.tfar;
    hit.barycentrics = float2(0.0f, 0.0f);
    hit.objectOrigin = float3(0.0f, 0.0f, 0.0f);
    hit.objectDirection = float3(0.0f, 0.0f, 0.0f);
#if PRISM_FEATURE_CURVES
    hit.curveU = curveU;
    hit.curveNormal = curveNormal;
#endif
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
        hit.hit = true;
        hit.instance = query.CommittedInstanceIndex();
        hit.primitive = query.CommittedPrimitiveIndex();
        hit.t = query.CommittedRayT();
        hit.barycentrics = query.CommittedTriangleBarycentrics();
    }
#if PRISM_FEATURE_SPHERES || PRISM_FEATURE_CURVES
    else if (query.CommittedStatus() == COMMITTED_PROCEDURAL_PRIMITIVE_HIT) {
        hit.hit = true;
        hit.instance = query.CommittedInstanceIndex();
        hit.primitive = query.CommittedPrimitiveIndex();
        hit.t = query.CommittedRayT();
        hit.objectOrigin = query.CommittedObjectRayOrigin();
        hit.objectDirection = query.CommittedObjectRayDirection();
#if PRISM_FEATURE_CUBIC_CURVES
        // The hit may lie in another box of the candidate's segment.
        if (curveU < 0.0f || curveU > 1.0f) {
            const float other = curveU < 0.0f ? floor(curveU) : ceil(curveU) - 1.0f;
            hit.primitive = uint(int(hit.primitive) + int(other));
            hit.curveU = curveU - other;
        }
#endif
    }
#endif
    return hit;
}


// Any hit among the opaque instances: the query ends at the first one.
bool gpu_occluded_by_opaque(Ray ray)
{
    PRISM_COST_START(costOccluded);
    RayDesc desc;
    desc.Origin = ray.origin;
    desc.Direction = ray.direction;
    desc.TMin = ray.tnear;
    const bool empty = !(ray.tnear <= ray.tfar);
    desc.TMax = empty ? ray.tnear : ray.tfar;
    RayQuery<PRISM_OCCLUSION_FLAGS> query;
    query.TraceRayInline(sceneStructure(), PRISM_OCCLUSION_FLAGS, empty ? 0u : kMaskOpaque, desc);
    while (query.Proceed()) {
#if PRISM_FEATURE_SPHERES || PRISM_FEATURE_CURVES
        if (query.CandidateType() == CANDIDATE_PROCEDURAL_PRIMITIVE) {
            GpuInstance inst = gpu_instance(query.CandidateInstanceIndex());
            GpuPrototype proto = gpu_prototype(inst.info.x);
#if PRISM_FEATURE_CURVES
            if (proto.info.x == kProtoCurves) {
                const RoundConeHit curve = gpu_intersect_curve(
                    proto, query.CandidatePrimitiveIndex(), query.CandidateObjectRayOrigin(),
                    query.CandidateObjectRayDirection(), query.RayTMin(), query.CommittedRayT());
                if (curve.t >= 0.0f) query.CommitProceduralPrimitiveHit(curve.t);
            } else
#endif
            {
#if PRISM_FEATURE_SPHERES
            float4 sphere = gpu_sphere(proto.info.z + query.CandidatePrimitiveIndex());
            float t = gpu_intersect_sphere(query.CandidateObjectRayOrigin(), query.CandidateObjectRayDirection(),
                                           sphere, query.RayTMin(), query.CommittedRayT());
            if (t >= 0.0f) query.CommitProceduralPrimitiveHit(t);
#endif
            }
        } else
#endif
        if (!gpu_culled_triangle(query.CandidateInstanceIndex(), query.CandidatePrimitiveIndex(),
                                        ray.direction)) {
            query.CommitNonOpaqueTriangleHit();
        }
    }
    PRISM_COST_ADD(kCostShadowTrace, costOccluded);
    PRISM_COST_COUNT(kCountShadowTraces);
    return query.CommittedStatus() != COMMITTED_NOTHING;
}
