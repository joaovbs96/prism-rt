#pragma once

// Curves as Embree round linear curves (rounded cones between the refined
// vertices of curve_conversion.h) or as cubic segments (cubic_curves.h), with
// what hit preparation reads of them.

#include "scene/cubic_curves.h"
#include "scene/curve_conversion.h"
#include "scene/geometry.h"
#include "core/ray.h"

#include <algorithm>
#include <cmath>

class CurveGeometry final : public Geometry {
public:
    explicit CurveGeometry(prism::curves::RefinedCurves curves,
                           std::shared_ptr<prism::curves::CubicCurves const> cubics = nullptr)
        : data(std::move(curves)), cubic(std::move(cubics))
    {
        type = RTC_GEOMETRY_TYPE_ROUND_LINEAR_CURVE;
        // The primvar lookups of the shading code read triangles: one (a, b, b)
        // per piece, at barycentrics (piece u, 0), interpolates along the piece.
        primvarTable.indices.reserve(3 * data.pieces.size());
        for (uint32_t first : data.pieces) primvarTable.indices.insert(primvarTable.indices.end(), {first, first + 1, first + 1});
        primvarTable.primvarStride = data.primvarStride;
        primvarTable.primvarValues = data.primvarValues;
        for (auto const& primvar : data.primvars)
            primvarTable.primvars.push_back({primvar.name, primvar.components, primvar.offset, -1});
        for (auto const& primvar : data.primvars)
            if (primvar.name == "st" && primvar.components >= 2) stOffset = primvar.offset;
        updateAABB();
    }
    ~CurveGeometry() override
    {
        delete primvarTable.transform;
        primvarTable.transform = nullptr;
    }

    unsigned int setupEmbree(RTCDevice& device, RTCScene& scene) override
    {
        if (cubic) {
            geom = cubic->embreeGeometry(device);
            if (cubic->embree) {
                rtcSetGeometryIntersectFilterFunction(geom, LeavingFilter);
                rtcSetGeometryOccludedFilterFunction(geom, LeavingFilter);
            }
            vertex_count = int(data.vertices.size() / 4);
            rtcCommitGeometry(geom);
            geomid = rtcAttachGeometry(scene, geom);
            return geomid;
        }
        geom = rtcNewGeometry(device, type);
        const size_t vertices = data.vertices.size() / 4;
        auto* v = static_cast<float*>(rtcSetNewGeometryBuffer(geom, RTC_BUFFER_TYPE_VERTEX, 0, RTC_FORMAT_FLOAT4,
                                                              4 * sizeof(float), vertices));
        std::copy(data.vertices.begin(), data.vertices.end(), v);
        auto* index = static_cast<unsigned*>(rtcSetNewGeometryBuffer(geom, RTC_BUFFER_TYPE_INDEX, 0, RTC_FORMAT_UINT,
                                                                     sizeof(unsigned), data.pieces.size()));
        std::copy(data.pieces.begin(), data.pieces.end(), index);
        vertex_count = int(vertices);
        rtcSetGeometryIntersectFilterFunction(geom, LeavingFilter);
        rtcSetGeometryOccludedFilterFunction(geom, LeavingFilter);
        rtcCommitGeometry(geom);
        geomid = rtcAttachGeometry(scene, geom);
        return geomid;
    }

    // Placements bind the materials (SceneManager::binding).
    Material* getMaterial(unsigned int, unsigned int) override { return material; }

    void applyTransform() override {}

    void updateAABB() override
    {
        std::vector<Float3> bounds;
        bounds.reserve(data.vertices.size() / 2);
        for (size_t i = 0; i + 3 < data.vertices.size(); i += 4) {
            const Float3 p(data.vertices[i], data.vertices[i + 1], data.vertices[i + 2]);
            const float r = data.vertices[i + 3];
            bounds.push_back(p - Float3(r));
            bounds.push_back(p + Float3(r));
        }
        for (size_t i = 0; cubic && i < cubic->segments.size() * cubic->boxes; ++i) {
            const std::array<float, 6> b = cubic->bounds(i);
            bounds.push_back(Float3(b[0], b[1], b[2]));
            bounds.push_back(Float3(b[3], b[4], b[5]));
        }
        if (!bounds.empty()) bounding_box.update(bounds);
    }

    size_t pieceCount() const { return data.pieces.size(); }

    // The radius at a hit on piece `piece`, `u` along it.
    float radiusAt(unsigned piece, float u) const
    {
        if (piece >= data.pieces.size()) return 0.0f;
        const size_t a = data.pieces[piece];
        const float t = std::clamp(u, 0.0f, 1.0f);
        if (cubic) return cubic->point(piece / cubic->boxes, segmentU(piece, t))[3];
        return (1.0f - t) * data.vertices[4 * a + 3] + t * data.vertices[4 * a + 7];
    }

    // The prototype-space surface derivatives of a hit (dP/du along the whole
    // curve, dP/dv around it), for the texture footprint.
    struct Axes {
        Float3 dpdu{0.0f}, dpdv{0.0f};
    };

    // Fills a hit's st (authored, else u along and v around the curve),
    // prototype-space tangent, primvar table and barycentrics. `localNormal`
    // is the hit's unit prototype-space normal, out of the tube.
    void prepareHit(RayHit& hit, Float3 const& localNormal, Axes* axes) const
    {
        const unsigned piece = unsigned(hit.primid);
        if (piece >= data.pieces.size()) return;
        const size_t a = data.pieces[piece], b = a + 1;
        const float t = std::clamp(hit.u, 0.0f, 1.0f);
        auto vec = [](std::vector<float> const& v, size_t i) { return Float3(v[3 * i], v[3 * i + 1], v[3 * i + 2]); };
        Float3 tangent = (1.0f - t) * vec(data.tangents, a) + t * vec(data.tangents, b);
        if (cubic) {
            const std::array<float, 4> d = cubic->derivative(piece / cubic->boxes, segmentU(piece, t));
            tangent = Float3(d[0], d[1], d[2]);
        }
        tangent = dot(tangent, tangent) > 0.0f ? tangent.normalize() : vec(data.tangents, a);
        Float3 frame = (1.0f - t) * vec(data.frames, a) + t * vec(data.frames, b);
        frame = frame - dot(frame, tangent) * tangent;
        frame = dot(frame, frame) > 1e-12f ? frame.normalize() : vec(data.frames, a);
        const Float3 side = cross(tangent, frame);
        const float angle = std::atan2(dot(localNormal, side), dot(localNormal, frame));
        float u = (1.0f - t) * data.curveU[a] + t * data.curveU[b];
        float v = 0.5f + angle * (0.5f / PI);
        hit.bary_u = t;
        hit.bary_v = 0.0f;
        hit.primvarMesh = &primvarTable;
        if (stOffset >= 0) {
            const float* s0 = &data.primvarValues[a * size_t(data.primvarStride) + size_t(stOffset)];
            const float* s1 = &data.primvarValues[b * size_t(data.primvarStride) + size_t(stOffset)];
            u = (1.0f - t) * s0[0] + t * s1[0];
            v = (1.0f - t) * s0[1] + t * s1[1];
        }
        hit.u = u;
        hit.v = v;
        hit.tangent = tangent;
        // v grows along cross(tangent, normal), against the shading frame's bitangent.
        hit.bitangent_sign = -1.0f;
        if (axes) {
            const float length = piece < data.pieceCurve.size() ? data.curveLengths[data.pieceCurve[piece]] : 0.0f;
            axes->dpdu = length * tangent;
            const Float3 around = cross(tangent, localNormal);
            axes->dpdv = (2.0f * PI * radiusAt(piece, t)) * around;
        }
    }

    prism::curves::RefinedCurves data;
    // Set: the pieces are its boxes.
    std::shared_ptr<prism::curves::CubicCurves const> cubic;
    // Not attached anywhere: the triangles of the primvar lookups (Mesh::interpolatePrimvar).
    Mesh primvarTable;
    Material* material = nullptr;

private:
    float segmentU(unsigned piece, float t) const
    {
        return (float(piece % cubic->boxes) + t) / float(cubic->boxes);
    }

    // Curves are thin: a ray that starts inside a tube (a transmission through
    // a fibre, a shadow ray to a light behind it) leaves it without a hit.
    // Embree reports those exits, with the outward normal along the ray.
    static void LeavingFilter(const RTCFilterFunctionNArguments* args)
    {
        for (unsigned i = 0; i < args->N; ++i) {
            if (args->valid[i] == 0) continue;
            const float d = RTCRayN_dir_x(args->ray, args->N, i) * RTCHitN_Ng_x(args->hit, args->N, i) +
                            RTCRayN_dir_y(args->ray, args->N, i) * RTCHitN_Ng_y(args->hit, args->N, i) +
                            RTCRayN_dir_z(args->ray, args->N, i) * RTCHitN_Ng_z(args->hit, args->N, i);
            if (d > 0.0f) args->valid[i] = 0;
        }
    }

    int stOffset = -1;
};
