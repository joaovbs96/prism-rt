// Hits of the GPU backend (gpu_backend.hlsl, which includes this file):
// SceneManager::prepareHit and prepareFootprint.

#pragma once

SurfaceHit gpu_empty_hit(PathRay ray)
{
    SurfaceHit h;
    h.valid = false;
    h.o = ray.ray.origin;
    h.d = ray.ray.direction;
    h.p = h.o;
    h.n = (float3)0.0f;
    h.n_g = (float3)0.0f;
    h.tangent = (float3)0.0f;
    h.bitangent_sign = 1.0f;
    h.u = 0.0f;
    h.v = 0.0f;
    h.front_face = false;
    h.t = ray.ray.tfar;
    h.instance = 0u;
    h.offsetError = 0.0f;
    h.primitive = 0u;
    h.ray_footprint = ray.footprint;
    h.texture_footprint.dudx = 0.0f;
    h.texture_footprint.dvdx = 0.0f;
    h.texture_footprint.dudy = 0.0f;
    h.texture_footprint.dvdy = 0.0f;
    h.texture_footprint.valid = false;
    h.texture_footprint.fallback = false;
    h.texture_footprint.filtered = false;
    h.dpdx = (float3)0.0f;
    h.dpdy = (float3)0.0f;
    h.bary_u = 0.0f;
    h.bary_v = 0.0f;
    h.vertex0 = 0u;
    h.vertex1 = 0u;
    h.vertex2 = 0u;
    h.prototype = 0xffffffffu;
    h.instanceRecord = 0xffffffffu;
    return h;
}

#if PRISM_FEATURE_CURVES
// A hit on a curve piece, from its prototype (gpu_curve_hit sets it): also
// in a material's callable shader, whose payload carries the prototype.
bool gpu_on_curve(SurfaceHit hit)
{
    return hit.prototype != 0xffffffffu && gpu_prototype(hit.prototype).info.x == kProtoCurves;
}
#endif

float3 gpu_plane_differential(SurfaceHit hit, float3 dO, float3 dD, float predicted)
{
    float3 o = hit.o + dO;
    float3 d = hit.d + dD;
    float denominator = dot(d, hit.n_g);
    if (abs(denominator) < 1.0e-6f) return (float3)0.0f;
    float distance = dot(hit.p - o, hit.n_g) / denominator;
    float3 value = o + distance * d - hit.p;
    float len = length(value);
    if (!isfinite(len) || len > predicted * 8.0f) return (float3)0.0f;
    return value;
}

// `dp` in the edges of a triangle, dp = e1 x + e2 y (SceneManager::BaryDerivatives).
// False for a degenerate triangle.
bool gpu_edge_steps(float3 dp, float3 e1, float3 e2, out float2 steps)
{
    const float a = dot(e1, e1);
    const float b = dot(e1, e2);
    const float c = dot(e2, e2);
    const float determinant = a * c - b * b;
    steps = (float2)0.0f;
    if (!(determinant > 1.0e-7f * a * c) || !isfinite(determinant)) return false;
    const float x = dot(dp, e1);
    const float y = dot(dp, e2);
    steps = float2(c * x - b * y, a * y - b * x) / determinant;
    return isfinite(steps.x) && isfinite(steps.y);
}

// SceneManager::prepareFootprint; `curveDpdu`, `curveDpdv`: a curve hit's
// prototype-space derivatives (CurveGeometry::Axes).
void gpu_prepare_footprint(inout SurfaceHit hit, GpuPrototype proto, GpuInstance inst,
                                        uint localPrimitive, float3 curveDpdu, float3 curveDpdv)
{
    float predicted = max(1.0e-8f, hit.ray_footprint.width + max(0.0f, hit.t) * hit.ray_footprint.spread);
    if (hit.ray_footprint.exact) {
        hit.dpdx = gpu_plane_differential(hit, hit.ray_footprint.dOdx, hit.ray_footprint.dDdx, predicted);
        hit.dpdy = gpu_plane_differential(hit, hit.ray_footprint.dOdy, hit.ray_footprint.dDdy, predicted);
    }
    if (isZero(hit.dpdx) || isZero(hit.dpdy)) {
        float3 axis = abs(hit.n_g.x) < 0.8f ? float3(1.0f, 0.0f, 0.0f) : float3(0.0f, 1.0f, 0.0f);
        float3 x = normalize(cross(axis, hit.n_g));
        float3 y = normalize(cross(hit.n_g, x));
        hit.dpdx = predicted * x;
        hit.dpdy = predicted * y;
        hit.texture_footprint.fallback = true;
    }

    float3 dpdu = (float3)0.0f;
    float3 dpdv = (float3)0.0f;
    bool spherePole = false;
    // A triangle's edges, and the steps of its texture coordinates along them.
    float3 e1 = (float3)0.0f;
    float3 e2 = (float3)0.0f;
    float2 st1 = (float2)0.0f;
    float2 st2 = (float2)0.0f;
    if (proto.info.x == kProtoTriangles) {
        if (proto.info2.x != 0u) {
            uint base = 3u * (proto.info.z + localPrimitive);
            uint i0 = proto.info.y + gpu_index(base);
            uint i1 = proto.info.y + gpu_index(base + 1u);
            uint i2 = proto.info.y + gpu_index(base + 2u);
            e1 = gpu_position(i1) - gpu_position(i0);
            e2 = gpu_position(i2) - gpu_position(i0);
            float2 t0 = gpu_texcoord(proto, i0);
            float2 t1 = gpu_texcoord(proto, i1);
            float2 t2 = gpu_texcoord(proto, i2);
            float du1 = t1.x - t0.x;
            float dv1 = t1.y - t0.y;
            float du2 = t2.x - t0.x;
            float dv2 = t2.y - t0.y;
            st1 = float2(du1, dv1);
            st2 = float2(du2, dv2);
            float determinant = du1 * dv2 - du2 * dv1;
            if (abs(determinant) > 1.0e-12f) {
                float inverse = 1.0f / determinant;
                dpdu = inverse * (dv2 * e1 - dv1 * e2);
                dpdv = inverse * (-du2 * e1 + du1 * e2);
            }
        }
    }
#if PRISM_FEATURE_SPHERES
    else if (proto.info.x == kProtoSpheres) {
        float4 sphere = gpu_sphere(proto.info.z + localPrimitive);
        float radius = sphere.w;
        if (!(radius > 0.0f) || !isfinite(radius)) {
            spherePole = true;
        } else {
            float theta = kPi - 2.0f * kPi * hit.u;
            float phi = kPi * hit.v;
            float sinPhi = sin(phi);
            float cosPhi = cos(phi);
            spherePole = abs(sinPhi) < 1.0e-4f;
            dpdu = 2.0f * kPi * radius * float3(sinPhi * sin(theta), 0.0f, -sinPhi * cos(theta));
            dpdv = kPi * radius * float3(cosPhi * cos(theta), -sinPhi, cosPhi * sin(theta));
        }
    }
#endif
#if PRISM_FEATURE_CURVES
    else if (proto.info.x == kProtoCurves) {
        dpdu = curveDpdu;
        dpdv = curveDpdv;
    }
#endif
    if ((inst.info.y & kInstancePlacement) != 0u) {
        dpdu = gpu_transform(dpdu, inst.tangentColumns[0], inst.tangentColumns[1], inst.tangentColumns[2]);
        dpdv = gpu_transform(dpdv, inst.tangentColumns[0], inst.tangentColumns[1], inst.tangentColumns[2]);
    }
    float a = dot(dpdu, dpdu);
    float b = dot(dpdu, dpdv);
    float c = dot(dpdv, dpdv);
    float determinant = a * c - b * b;
    hit.texture_footprint.filtered = gpu_filtered();
    if (determinant > 1.0e-20f && isfinite(determinant)) {
        float x = dot(hit.dpdx, dpdu);
        float y = dot(hit.dpdx, dpdv);
        hit.texture_footprint.dudx = (c * x - b * y) / determinant;
        hit.texture_footprint.dvdx = (a * y - b * x) / determinant;
        x = dot(hit.dpdy, dpdu);
        y = dot(hit.dpdy, dpdv);
        hit.texture_footprint.dudy = (c * x - b * y) / determinant;
        hit.texture_footprint.dvdy = (a * y - b * x) / determinant;
        hit.texture_footprint.valid =
            isfinite(hit.texture_footprint.dudx) && isfinite(hit.texture_footprint.dvdx) &&
            isfinite(hit.texture_footprint.dudy) && isfinite(hit.texture_footprint.dvdy);
    }
    if (!hit.texture_footprint.valid && proto.info.x == kProtoTriangles) {
        // Coordinates that are constant over the triangle or run along a line
        // have no dP/du and dP/dv, but known steps. Without coordinates all are 0.
        if ((inst.info.y & kInstancePlacement) != 0u) {
            e1 = gpu_transform(e1, inst.tangentColumns[0], inst.tangentColumns[1], inst.tangentColumns[2]);
            e2 = gpu_transform(e2, inst.tangentColumns[0], inst.tangentColumns[1], inst.tangentColumns[2]);
        }
        float2 x = (float2)0.0f;
        float2 y = (float2)0.0f;
        if (proto.info2.x == 0u || (gpu_edge_steps(hit.dpdx, e1, e2, x) && gpu_edge_steps(hit.dpdy, e1, e2, y))) {
            const float2 dx = st1 * x.x + st2 * x.y;
            const float2 dy = st1 * y.x + st2 * y.y;
            hit.texture_footprint.dudx = dx.x;
            hit.texture_footprint.dvdx = dx.y;
            hit.texture_footprint.dudy = dy.x;
            hit.texture_footprint.dvdy = dy.y;
            hit.texture_footprint.valid = isfinite(dx.x + dx.y + dy.x + dy.y);
        }
    }
    if (spherePole) {
        float meridianScale = sqrt(max(c, 1.0e-12f));
        float dv = min(1.0f, predicted / meridianScale);
        hit.texture_footprint.dudx = 0.5f;
        hit.texture_footprint.dvdx = dv;
        hit.texture_footprint.dudy = 0.5f;
        hit.texture_footprint.dvdy = dv;
        hit.texture_footprint.valid = true;
        hit.texture_footprint.fallback = true;
    } else if (!hit.texture_footprint.valid) {
        float scale = sqrt(max(max(a, c), 1.0e-12f));
        float rho = min(1.0f, predicted / scale);
        hit.texture_footprint.dudx = rho;
        hit.texture_footprint.dvdx = 0.0f;
        hit.texture_footprint.dudy = 0.0f;
        hit.texture_footprint.dvdy = rho;
        hit.texture_footprint.valid = true;
        hit.texture_footprint.fallback = true;
    }
}

// A hit and the material of its primitive.
struct GpuHit {
    SurfaceHit surface;
    uint material;
    bool sphere;     // analytic sphere primitive
#if PRISM_FEATURE_CURVES
    bool curve;      // a curve piece: thin, outside the light table
#endif
    uint instanceIndex;
};

#if PRISM_FEATURE_CURVES
// CurveGeometry::prepareHit: the piece as triangle (a, b, b) for primvars, st,
// tangent and derivatives. `u`: along the piece, or along the cubic segment;
// `localNormal`: out of the tube.
void gpu_curve_hit(inout SurfaceHit hit, GpuPrototype proto, uint prototype, uint primitive, float u,
                   float3 localNormal, out float3 dpdu, out float3 dpdv)
{
    const float t = saturate(u);
    float curveLength, radius;
    float3 tangent, frame, firstFrame;
    hit.bary_u = t;
    hit.bary_v = 0.0f;
#if PRISM_FEATURE_CUBIC_CURVES
    if (proto.attributes.z != kAttributeAbsent) {
        const GpuCubicBox box = gpu_cubic_box(proto, primitive);
        const RoundCubic segment = gpu_cubic_segment(box);
        const float4 e0 = gpu_sphere(box.end);
        const float4 e1 = gpu_sphere(box.end + 1u);
        tangent = roundCubicDerivative(segment, t).xyz;
        firstFrame = e0.xyz;
        frame = (1.0f - t) * e0.xyz + t * e1.xyz;
        hit.u = (1.0f - t) * e0.w + t * e1.w;
        curveLength = box.record.z;
        radius = max(0.0f, roundCubicPoint(segment, t).w);
        hit.vertex0 = box.segment + box.curve;
        hit.vertex1 = hit.vertex0 + 1u;
        hit.vertex2 = hit.vertex1;
        if ((proto.attributes.z & kCubicQuadraticPrimvars) != 0u) {
            // A quadratic along each half of the segment.
            const uint second = t >= 0.5f ? 1u : 0u;
            const float s = 2.0f * t - float(second);
            hit.bary_u = 2.0f * s * (1.0f - s);
            hit.bary_v = s * s;
            hit.vertex0 = 4u * box.segment + box.curve + 2u * second;
            hit.vertex1 = hit.vertex0 + 1u;
            hit.vertex2 = hit.vertex0 + 2u;
        }
    } else
#endif
    {
        const float4 piece = gpu_sphere(proto.info.z + primitive);
        const uint a = asuint(piece.x);
        const uint b = a + 1u;
        const uint vertices = proto.info.z + proto.info.w;
        const uint tangents = vertices + proto.attributes.w;
        const uint frames = tangents + proto.attributes.w;
        const float4 ta = gpu_sphere(tangents + a);
        const float4 tb = gpu_sphere(tangents + b);
        tangent = (1.0f - t) * ta.xyz + t * tb.xyz;
        if (!(dot(tangent, tangent) > 0.0f)) tangent = ta.xyz;
        firstFrame = gpu_sphere(frames + a).xyz;
        frame = (1.0f - t) * firstFrame + t * gpu_sphere(frames + b).xyz;
        hit.u = (1.0f - t) * ta.w + t * tb.w;
        curveLength = piece.z;
        radius = (1.0f - t) * gpu_sphere(vertices + a).w + t * gpu_sphere(vertices + b).w;
        hit.vertex0 = a;
        hit.vertex1 = b;
        hit.vertex2 = b;
    }
    if (dot(tangent, tangent) > 0.0f) tangent = normalize(tangent);
    frame = frame - dot(frame, tangent) * tangent;
    frame = dot(frame, frame) > 1e-12f ? normalize(frame) : firstFrame;
    const float3 side = cross(tangent, frame);
    const float angle = atan2(dot(localNormal, side), dot(localNormal, frame));
    hit.v = 0.5f + angle * (0.5f / kPi);
    hit.prototype = prototype;
    if (proto.attributes.y != kAttributeAbsent && proto.info2.z > 0u) {
        const uint stride = gpu_primvar(proto.info2.y).info.w;
        const uint3 st = proto.info2.w + stride * uint3(hit.vertex0, hit.vertex1, hit.vertex2) + proto.attributes.y;
        const float3 weights = float3(1.0f - hit.bary_u - hit.bary_v, hit.bary_u, hit.bary_v);
        hit.u = weights.x * gpu_primvar_value(st.x) + weights.y * gpu_primvar_value(st.y) +
            weights.z * gpu_primvar_value(st.z);
        hit.v = weights.x * gpu_primvar_value(st.x + 1u) + weights.y * gpu_primvar_value(st.y + 1u) +
            weights.z * gpu_primvar_value(st.z + 1u);
    }
    hit.tangent = tangent;
    // v grows along cross(tangent, normal), against the shading frame's bitangent.
    hit.bitangent_sign = -1.0f;
    dpdu = curveLength * tangent;
    dpdv = (2.0f * kPi * radius) * cross(tangent, localNormal);
}
#endif

// SceneManager::prepareHit: RayHit construction and the placement handling
// of an intersection of `ray`.
GpuHit gpu_hit_from_raw(GpuRawHit raw, PathRay ray)
{
    GpuHit result;
    result.material = 0u;
    result.sphere = false;
#if PRISM_FEATURE_CURVES
    result.curve = false;
#endif
    result.instanceIndex = 0u;
    SurfaceHit hit = gpu_empty_hit(ray);
    if (!raw.hit) {
        result.surface = hit;
        return result;
    }
    GpuInstance inst = gpu_instance(raw.instance);
    GpuPrototype proto = gpu_prototype(inst.info.x);
    bool placement = (inst.info.y & kInstancePlacement) != 0u;
    bool flip = (inst.info.y & kInstanceFlip) != 0u;
#if PRISM_FEATURE_SPHERES || PRISM_FEATURE_CURVES
    uint type = proto.info.x;
#else
    uint type = kProtoTriangles; // the scene has no analytic spheres or curves
#endif
    uint localPrimitive = raw.primitive;

    hit.valid = true;
    hit.t = raw.t;
    hit.p = hit.o + hit.t * hit.d;
    hit.instance = inst.info.w;
    hit.primitive = localPrimitive;
    result.material = gpu_primitive_material(inst.info.z + localPrimitive) & kPrimitiveMaterialMask;
    result.sphere = type == kProtoSpheres;
#if PRISM_FEATURE_CURVES
    result.curve = type == kProtoCurves;
#endif
    result.instanceIndex = raw.instance;
    hit.instanceRecord = raw.instance;

    // Geometric normal in the prototype's space (Embree conventions).
    float3 ng = (float3)0.0f;
    uint i0 = 0u;
    uint i1 = 0u;
    uint i2 = 0u;
    float4 sphere = float4(0.0f, 0.0f, 0.0f, 0.0f);
    hit.offsetError = hitOffsetError(hit.o, hit.t, 0.0f);
    if (type == kProtoSpheres) {
        sphere = gpu_sphere(proto.info.z + localPrimitive);
        hit.offsetError = hitOffsetError(hit.o, hit.t, abs(sphere.w));
        ng = raw.objectOrigin + raw.t * raw.objectDirection - float3(sphere.x, sphere.y, sphere.z);
    }
#if PRISM_FEATURE_CURVES
    else if (type == kProtoCurves) {
        // The intersection's normal; its radius scales the error (CpuBackend::Prepared).
        const float t = saturate(raw.curveU);
        float radius;
#if PRISM_FEATURE_CUBIC_CURVES
        if (proto.attributes.z != kAttributeAbsent)
            radius = max(0.0f, roundCubicPoint(gpu_cubic_segment(gpu_cubic_box(proto, localPrimitive)), t).w);
        else
#endif
        {
            const uint a = asuint(gpu_sphere(proto.info.z + localPrimitive).x);
            const uint vertices = proto.info.z + proto.info.w;
            radius = (1.0f - t) * gpu_sphere(vertices + a).w + t * gpu_sphere(vertices + a + 1u).w;
        }
        hit.offsetError = hitOffsetError(hit.o, hit.t, radius);
        ng = raw.curveNormal;
    }
#endif
    else {
        uint base = 3u * (proto.info.z + raw.primitive);
        i0 = proto.info.y + gpu_index(base);
        i1 = proto.info.y + gpu_index(base + 1u);
        i2 = proto.info.y + gpu_index(base + 2u);
        float3 p0 = gpu_position(i0);
        float3 e1 = gpu_position(i1) - p0;
        float3 e2 = gpu_position(i2) - p0;
        ng = cross(e1, e2);
        // The hardware's triangle test works on the vertices relative to the
        // ray's origin: for a ray leaving the triangle, its rounding error is
        // a few float steps of the triangle's size, not of the hit point's
        // coordinates. On a large triangle (a ground plane thousands of units
        // wide, seen from near its middle) that exceeded the offset of the hit
        // point's own error, and shadow and continuation rays met the triangle
        // they left: light samples were lost and paths bounced again.
#ifdef PRISM_SLIVER_RAY_OFFSET
        // Metal's test loses precision in proportion to the triangle's length
        // over its height: beyond 32 to 1 the offset grows with that ratio.
        const float longest = max(max(dot(e1, e1), dot(e2, e2)), dot(e2 - e1, e2 - e1));
        const float sliver = clamp(longest / (32.0f * max(length(ng), 1e-30f)), 1.0f, 128.0f);
#endif
        if (placement) {
            e1 = gpu_transform(e1, inst.tangentColumns[0], inst.tangentColumns[1], inst.tangentColumns[2]);
            e2 = gpu_transform(e2, inst.tangentColumns[0], inst.tangentColumns[1], inst.tangentColumns[2]);
        }
        const float3 span = max(max(abs(e1), abs(e2)), abs(e2 - e1));
#ifdef PRISM_SLIVER_RAY_OFFSET
        hit.offsetError += (sliver / 1048576.0f) * max(max(span.x, span.y), span.z);
#else
        hit.offsetError += (1.0f / 1048576.0f) * max(max(span.x, span.y), span.z);
#endif
    }
    float3 localNormal = ng;
    if (placement) {
        ng = gpu_transform(ng, inst.normalColumns[0], inst.normalColumns[1], inst.normalColumns[2]);
        if (flip) ng = -ng;
    }

    // RayHit
    hit.n = normalize(ng);
    hit.front_face = dot(hit.d, hit.n) < 0.0f;
    hit.n = hit.front_face ? hit.n : -hit.n;
    hit.n_g = hit.n;
    hit.u = raw.barycentrics.x;
    hit.v = raw.barycentrics.y;
    if (type == kProtoTriangles) {
        float u = raw.barycentrics.x;
        float v = raw.barycentrics.y;
        hit.bary_u = u;
        hit.bary_v = v;
        hit.vertex0 = i0;
        hit.vertex1 = i1;
        hit.vertex2 = i2;
        hit.prototype = inst.info.x;
        float w = 1.0f - u - v;
        float3 n = w * gpu_vertex_normal(proto, i0) + u * gpu_vertex_normal(proto, i1) + v * gpu_vertex_normal(proto, i2);
        float2 uv = gpu_texcoord(proto, i0) * w + gpu_texcoord(proto, i1) * u + gpu_texcoord(proto, i2) * v;
        float4 tangent = gpu_tangent(proto, i0) * w + gpu_tangent(proto, i1) * u + gpu_tangent(proto, i2) * v;
        hit.n = normalize(n);
        hit.n = hit.front_face ? hit.n : -hit.n;
        hit.u = uv.x;
        hit.v = uv.y;
        hit.tangent = gpu_xyz(tangent);
        hit.bitangent_sign = tangent.w < 0.0f ? -1.0f : 1.0f;
    } else if (type == kProtoSpheres) {
        // Texture coordinates must not change when viewed from inside.
        float3 outward = placement ? normalize(localNormal) : (hit.front_face ? hit.n : -hit.n);
        float theta = atan2(outward.z, outward.x);
        float phi = acos(outward.y);
        hit.u = 1.0f - ((theta + kPi) / (2.0f * kPi));
        hit.v = phi / kPi;
        hit.tangent = float3(outward.z, 0.0f, -outward.x);
        hit.bitangent_sign = -1.0f;
    }
    float3 curveDpdu = (float3)0.0f;
    float3 curveDpdv = (float3)0.0f;
#if PRISM_FEATURE_CURVES
    if (type == kProtoCurves)
        gpu_curve_hit(hit, proto, inst.info.x, localPrimitive, raw.curveU, normalize(localNormal), curveDpdu,
                      curveDpdv);
#endif

    if (placement) {
        if (type == kProtoTriangles)
            hit.n = normalize(gpu_transform(hit.n, inst.normalColumns[0], inst.normalColumns[1],
                                            inst.normalColumns[2]));
        if (!isZero(hit.tangent))
            hit.tangent = normalize(gpu_transform(hit.tangent, inst.tangentColumns[0],
                                                  inst.tangentColumns[1], inst.tangentColumns[2]));
        if (flip) hit.n = -hit.n;
        if ((inst.info.y & kInstanceMirrored) != 0u) hit.bitangent_sign *= -1.0f;
    }
    gpu_prepare_footprint(hit, proto, inst, localPrimitive, curveDpdu, curveDpdv);
    result.surface = hit;
    return result;
}

// SceneManager::cast_ray: intersection plus RayHit construction.
GpuHit gpu_intersect(PathRay ray, uint mask) { return gpu_hit_from_raw(gpu_trace(ray.ray, mask), ray); }
