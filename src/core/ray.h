#pragma once

#include <embree4/rtcore.h>

#include <cmath>

#include "math_utils.h"
#include "core/math_types.h"
#include "core/object_space.h"
#include "rng.h"
#include "texture/texture_service.h"

namespace prism {

struct RayFootprint {
    Float3 dOdx{0.0f}, dOdy{0.0f};
    Float3 dDdx{0.0f}, dDdy{0.0f};
    float width = 0.0f;
    float spread = 0.0f;
    bool exact = false;
};

struct TextureFootprint {
    float dudx = 0.0f, dvdx = 0.0f;
    float dudy = 0.0f, dvdy = 0.0f;
    bool valid = false;
    bool fallback = false;
    TextureFiltering filtering = TextureFiltering::Bilinear;
};

struct DirectionFootprint {
    float angularRadius = 0.0f;
    TextureFiltering filtering = TextureFiltering::Bilinear;
};

namespace motion { struct Layer; }

// A triangle hit's corner attributes, read straight from the mesh's arrays
// (the buffers its Embree geometry shares): the three corners' normal (three
// floats), texture coordinate (two) and tangent (four, w the handedness).
struct TriangleCorners {
    float const* normal[3];
    float const* uv[3];
    float const* tangent[3];
};

// One attribute at barycentrics (u, v) in the operation order of Embree's
// triangle interpolation, (1 - u - v) p0 + (u p1 + v p2), unfused, so the
// result matches rtcInterpolate0's.
inline void LerpCorners(float const* const p[3], float u, float v, float* out, int count)
{
    const float w = 1.0f - u - v;
    for (int c = 0; c < count; ++c) out[c] = w * p[0][c] + (u * p[1][c] + v * p[2][c]);
}

struct PathRay {
    RTCRay ray{};
    RayFootprint footprint{};
    // A blurring render's motion layer (src/motion/motion_layer.h): the ray
    // is traced through it at ray.time. Null: the static scene.
    motion::Layer const* motion = nullptr;
};

} // namespace prism

class RayHit {
    public:
        RayHit(RTCRayHit e_rayhit, RTCGeometry* geom = nullptr,
               RTCGeometryType type = RTC_GEOMETRY_TYPE_TRIANGLE,
               Float3 const* localAnalyticNormal = nullptr,
               prism::TriangleCorners const* corners = nullptr) {
            o = Float3(e_rayhit.ray.org_x, e_rayhit.ray.org_y, e_rayhit.ray.org_z);
            d = Float3(e_rayhit.ray.dir_x, e_rayhit.ray.dir_y, e_rayhit.ray.dir_z);
            geomid = e_rayhit.hit.geomID;
            prototypeid = e_rayhit.hit.geomID;
            instid = e_rayhit.hit.instID[0];
            t = e_rayhit.ray.tfar;
            if (geomid == RTC_INVALID_GEOMETRY_ID) {
                // Miss rays have no valid attributes (and tfar may be infinite).
                p = o;
                n = n_s = Float3(0.0f);
                primid = RTC_INVALID_GEOMETRY_ID;
                u = v = 0.0f;
                front_face = false;
                return;
            }
            // make sure the normal vector is normalized
            n = Float3(e_rayhit.hit.Ng_x, e_rayhit.hit.Ng_y, e_rayhit.hit.Ng_z).normalize();
            o = Float3(e_rayhit.ray.org_x, e_rayhit.ray.org_y, e_rayhit.ray.org_z);
            d = Float3(e_rayhit.ray.dir_x, e_rayhit.ray.dir_y, e_rayhit.ray.dir_z);
            t = e_rayhit.ray.tfar;
            p = o + t * d;
            geomid = e_rayhit.hit.geomID;
            primid = e_rayhit.hit.primID;
            u = e_rayhit.hit.u;
            v = e_rayhit.hit.v;

            // check if normal is front facing
            front_face = dot(d, n) < 0;
            n = front_face ? n : -n;

            // keep the geometric normal before n becomes the shading normal
            n_g = n;

            // geometry specific interpolation
            if (geomid != RTC_INVALID_GEOMETRY_ID){
                if (type == RTC_GEOMETRY_TYPE_TRIANGLE) {
                    Float3 m_normal;
                    Float2 m_uv;
                    float m_tangent[4]; // xyz = dP/du, w = handedness

                    // u, v are still barycentrics here — used by all three
                    // interpolations, then overwritten with texture UVs.
                    // Triangle meshes always register slots 0, 1 and 2
                    // (see Mesh::setupEmbree / Mesh::computeTangents).
                    // `corners`: the same buffers, read directly.
                    if (corners) {
                        prism::LerpCorners(corners->normal, u, v, reinterpret_cast<float*>(&m_normal), 3);
                        prism::LerpCorners(corners->uv, u, v, reinterpret_cast<float*>(&m_uv), 2);
                        prism::LerpCorners(corners->tangent, u, v, m_tangent, 4);
                    } else {
                        rtcInterpolate0(*geom, primid, u, v, RTC_BUFFER_TYPE_VERTEX_ATTRIBUTE, 0, reinterpret_cast<float*>(&m_normal), 3);
                        rtcInterpolate0(*geom, primid, u, v, RTC_BUFFER_TYPE_VERTEX_ATTRIBUTE, 1, reinterpret_cast<float*>(&m_uv), 2);
                        rtcInterpolate0(*geom, primid, u, v, RTC_BUFFER_TYPE_VERTEX_ATTRIBUTE, 2, m_tangent, 4);
                    }

                    n = m_normal.normalize();
                    n = front_face ? n : -n;
                    bary_u = u;
                    bary_v = v;
                    u = m_uv.u();
                    v = m_uv.v();
                    tangent = Float3(m_tangent[0], m_tangent[1], m_tangent[2]);
                    bitangent_sign = m_tangent[3] < 0.0f ? -1.0f : 1.0f;
                } else if (type == RTC_GEOMETRY_TYPE_SPHERE_POINT) {
                    // Texture coordinates must not change when viewed from inside.
                    // Instanced analytic geometry reports its normal in the
                    // prototype's local space.  SceneManager supplies that
                    // untransformed normal after using the world-space normal
                    // for front-face classification.
                    Float3 outward = localAnalyticNormal
                        ? localAnalyticNormal->normalize()
                        : (front_face ? n : -n);
                    float theta = std::atan2f(outward.z(), outward.x());
                    float phi = std::acosf(outward.y());

                    u = 1.0 - ((theta + PI) / (2.0f * PI));
                    v = phi / PI;

                    // dP/du for this uv mapping is (z, 0, -x), taken on the
                    // outward normal. Zero at the poles -> fallback frame.
                    tangent = Float3(outward.z(), 0.0f, -outward.x());
                    bitangent_sign = -1.0f; // v grows downward from +Y pole
                }
            }
        }

        Float3 p;
        Float3 o;
        Float3 d;
        Float3 n;
        Float3 n_g = Float3(0.0f);
        Float3 n_s;
        Float3 tangent = Float3(0.0f); // dP/du; zero = none, use fallback
        float bitangent_sign = 1.0f;   // uv handedness (glTF TANGENT.w)
        float u, v;
        bool front_face;
        float t;
        // Triangle barycentrics and the mesh, for named primvar lookups.
        float bary_u = 0.0f, bary_v = 0.0f;
        // Their screen differentials (d bary_u/dx, d bary_v/dx, d bary_u/dy,
        // d bary_v/dy) from dpdx and dpdy, for the derivatives of named
        // primvars (zero: none).
        float bary_derivatives[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        const void* primvarMesh = nullptr;
        // The placement's InstancePrimvars (geometry.h), if any.
        const void* instancePrimvars = nullptr;
        // The placement's object space (MDL state::coordinate_object).
        prism::ObjectSpace objectSpace;
        int geomid, primid, instid;
        int prototypeid = RTC_INVALID_GEOMETRY_ID;
        prism::RayFootprint ray_footprint;
        prism::TextureFootprint texture_footprint;
        Float3 dpdx = Float3(0.0f), dpdy = Float3(0.0f);
        // MDL state::animation_time: the sample's time in seconds from the
        // frame time (0 without motion blur).
        float animation_time = 0.0f;
        // A curve hit: n_g is the tube's normal, tangent the fibre axis
        // (materials with a hair BSDF scatter with it there).
        bool curve = false;
};

inline RTCRay initialize_ray(Float3 o, Float3 d){
    RTCRay ray{};
    ray.org_x  = o.x(); ray.org_y = o.y(); ray.org_z = o.z();
    ray.dir_x  = d.x(); ray.dir_y = d.y(); ray.dir_z = d.z();
    ray.tnear  = 0.001f;
    ray.tfar   = std::numeric_limits<float>::infinity();
    ray.mask = -1;
    return ray;
}
