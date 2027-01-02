// Linear curves as Embree round linear curves (linear_curves.h).
#include "scene/linear_curves.h"

#include "integrator/cpp/hlsl_math.h"
#include "scene/curve_conversion.h"

#include <cstring>
#include <limits>

namespace prism::curves {

namespace {

#include "integrator/round_cone.h"

} // namespace

void LeavingFilter(RTCFilterFunctionNArguments const* args)
{
    auto const& curves = *static_cast<ConvertedCurves const*>(args->geometryUserPtr);
    auto vertex = [&](uint32_t index) {
        float4 v;
        std::memcpy(&v, &curves.vertices[4 * size_t(index)], sizeof v);
        return v;
    };
    for (unsigned i = 0; i < args->N; ++i) {
        if (args->valid[i] == 0) continue;
        const float3 origin(RTCRayN_org_x(args->ray, args->N, i), RTCRayN_org_y(args->ray, args->N, i),
                            RTCRayN_org_z(args->ray, args->N, i));
        const float3 direction(RTCRayN_dir_x(args->ray, args->N, i), RTCRayN_dir_y(args->ray, args->N, i),
                               RTCRayN_dir_z(args->ray, args->N, i));
        const size_t piece = RTCHitN_primID(args->hit, args->N, i);
        const uint32_t a = curves.pieces[piece];
        const bool left = piece > 0 && curves.pieces[piece - 1] + 1 == a;
        const bool right = piece + 1 < curves.pieces.size() && curves.pieces[piece + 1] == a + 1;
        const float4 v0 = vertex(a), v1 = vertex(a + 1);
        const RoundConeHit hit = roundConeIntersect(origin, direction, v0, v1, left ? vertex(a - 1) : v0,
                                                    right ? vertex(a + 2) : v1, left, right,
                                                    RTCRayN_tnear(args->ray, args->N, i),
                                                    std::numeric_limits<float>::infinity(), true);
        if (hit.t < 0.0f) {
            // Only Embree finds it, at a joint or at the silhouette. A ray that starts on the
            // piece, to the error of Embree's distance, goes into the tube. Embree also lets a
            // piece begin early by a fixed amount, much of a very short one's length.
            const float3 ng(RTCHitN_Ng_x(args->hit, args->N, i), RTCHitN_Ng_y(args->hit, args->N, i),
                            RTCHitN_Ng_z(args->hit, args->N, i));
            const float3 dP(v1.x - v0.x, v1.y - v0.y, v1.z - v0.z);
            const float radius = max(v0.w, v1.w);
            const float error = min(3.0e-7f * dot(dP, dP) / radius, 0.25f * radius);
            const float height = -RTCRayN_tfar(args->ray, args->N, i) * dot(direction, normalize(ng));
            const float3 p = origin + RTCRayN_tfar(args->ray, args->N, i) * direction - float3(v0.x, v0.y, v0.z);
            if (height <= error || dot(p, dP) + v0.w * (v1.w - v0.w) < -1.0e-3f * dot(dP, dP)) args->valid[i] = 0;
            continue;
        }
        if (roundConePasses(hit.t, direction, hit.ng, v0, v1, hit.u)) {
            args->valid[i] = 0;
            continue;
        }
        RTCHitN_u(args->hit, args->N, i) = hit.u;
        RTCHitN_v(args->hit, args->N, i) = hit.t - RTCRayN_tfar(args->ray, args->N, i);
        RTCHitN_Ng_x(args->hit, args->N, i) = hit.ng.x;
        RTCHitN_Ng_y(args->hit, args->N, i) = hit.ng.y;
        RTCHitN_Ng_z(args->hit, args->N, i) = hit.ng.z;
    }
}

} // namespace prism::curves
