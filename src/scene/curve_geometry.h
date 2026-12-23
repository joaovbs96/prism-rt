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
#include <memory>

class CurveGeometry final : public Geometry {
public:
    // `cubics`: what Refine filled beside `curves`, else null.
    explicit CurveGeometry(prism::curves::RefinedCurves curves,
                           std::shared_ptr<prism::curves::CubicCurves const> cubics = nullptr)
        : data(std::move(curves)), cubic(std::move(cubics))
    {
        type = RTC_GEOMETRY_TYPE_ROUND_LINEAR_CURVE;
        // The primvar lookups of the shading code read triangles: one (a, b, b)
        // per piece, at barycentrics (piece u, 0), interpolates along the piece.
        const size_t pieces = data.primvars.empty() ? 0 : pieceCount();
        primvarTable.indices.reserve(3 * pieces);
        for (size_t i = 0; i < pieces; ++i) {
            const bool quadratic = cubic && cubic->halves == 2;
            const uint32_t first = !cubic ? data.pieces[i]
                : uint32_t(cubic->value(i / cubic->halves) + 2 * (i % cubic->halves));
            primvarTable.indices.insert(primvarTable.indices.end(), {first, first + 1, first + (quadratic ? 2u : 1u)});
        }
        primvarTable.primvarStride = data.primvarStride;
        primvarTable.primvarValues = std::move(data.primvarValues);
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
            if (!cubicGroups) cubicGroups = std::make_unique<prism::curves::CubicGroups>(cubic);
            geom = cubicGroups->embreeGeometry(device);
            vertex_count = int(cubic->controls.size() / 4);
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
        for (size_t i = 0; cubic && i < cubic->segments.size(); ++i) {
            const std::array<float, 6> b = prism::curves::CubicBounds(&cubic->controls[4 * size_t(cubic->segments[i])], 0, 1);
            bounds.push_back(Float3(b[0], b[1], b[2]));
            bounds.push_back(Float3(b[3], b[4], b[5]));
        }
        if (!bounds.empty()) bounding_box.update(bounds);
    }

    size_t pieceCount() const { return cubic ? cubic->segments.size() * cubic->halves : data.pieces.size(); }

    // The radius at a prepared hit (prepareHit).
    float radiusAt(RayHit const& hit) const
    {
        const unsigned piece = unsigned(hit.primid);
        if (piece >= pieceCount()) return 0.0f;
        if (cubic) {
            const float t = cubic->halves == 2 ? 0.5f * hit.bary_u + hit.bary_v : hit.bary_u;
            return cubic->point(piece / cubic->halves, segmentU(piece, t))[3];
        }
        const size_t a = data.pieces[piece];
        return (1.0f - hit.bary_u) * data.vertices[4 * a + 3] + hit.bary_u * data.vertices[4 * a + 7];
    }

    // The bytes of the curves' own arrays that rendering needs.
    size_t bytes() const
    {
        if (cubic)
            return 4 * (cubic->controls.size() + cubic->segments.size() + cubic->ends.size()) +
                (cubicGroups ? sizeof(prism::curves::CubicGroups::Group) * cubicGroups->groups.size() : 0);
        return 4 * (4 * data.curveU.size() + data.pieces.size());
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
        if (piece >= pieceCount()) return;
        const float t = std::clamp(hit.u, 0.0f, 1.0f);
        auto vec = [](std::vector<float> const& v, size_t i) { return Float3(v[i], v[i + 1], v[i + 2]); };
        Float3 tangent, frame, firstFrame;
        float u, length;
        hit.bary_u = t;
        hit.bary_v = 0.0f;
        if (cubic) {
            const size_t segment = piece / cubic->halves, end = 4 * cubic->end(segment);
            const float s = segmentU(piece, t);
            const std::array<float, 4> d = cubic->derivative(segment, s);
            tangent = Float3(d[0], d[1], d[2]);
            firstFrame = vec(cubic->ends, end);
            frame = (1.0f - s) * firstFrame + s * vec(cubic->ends, end + 4);
            u = (1.0f - s) * cubic->ends[end + 3] + s * cubic->ends[end + 7];
            length = data.curveLengths[cubic->curve(segment)];
            if (cubic->halves == 2) {
                hit.bary_u = 2.0f * t * (1.0f - t);
                hit.bary_v = t * t;
            }
        } else {
            const size_t a = data.pieces[piece], b = a + 1;
            tangent = (1.0f - t) * vec(data.tangents, 3 * a) + t * vec(data.tangents, 3 * b);
            firstFrame = vec(data.frames, 3 * a);
            frame = (1.0f - t) * firstFrame + t * vec(data.frames, 3 * b);
            u = (1.0f - t) * data.curveU[a] + t * data.curveU[b];
            length = piece < data.pieceCurve.size() ? data.curveLengths[data.pieceCurve[piece]] : 0.0f;
            if (!(dot(tangent, tangent) > 0.0f)) tangent = vec(data.tangents, 3 * a);
        }
        if (dot(tangent, tangent) > 0.0f) tangent = tangent.normalize();
        frame = frame - dot(frame, tangent) * tangent;
        frame = dot(frame, frame) > 1e-12f ? frame.normalize() : firstFrame;
        const Float3 side = cross(tangent, frame);
        const float angle = std::atan2(dot(localNormal, side), dot(localNormal, frame));
        float v = 0.5f + angle * (0.5f / PI);
        hit.primvarMesh = &primvarTable;
        if (stOffset >= 0) {
            const float weights[3] = {1.0f - hit.bary_u - hit.bary_v, hit.bary_u, hit.bary_v};
            u = v = 0.0f;
            for (size_t k = 0; k < 3; ++k) {
                float const* st = &primvarTable.primvarValues[primvarTable.indices[3 * piece + k] *
                                                                  size_t(data.primvarStride) + size_t(stOffset)];
                u += weights[k] * st[0];
                v += weights[k] * st[1];
            }
        }
        hit.u = u;
        hit.v = v;
        hit.tangent = tangent;
        // v grows along cross(tangent, normal), against the shading frame's bitangent.
        hit.bitangent_sign = -1.0f;
        if (axes) {
            axes->dpdu = length * tangent;
            const Float3 around = cross(tangent, localNormal);
            axes->dpdv = (2.0f * PI * radiusAt(hit)) * around;
        }
    }

    prism::curves::RefinedCurves data;
    // Set: the curves; `data` then has their lengths and the primvars' names.
    std::shared_ptr<prism::curves::CubicCurves const> cubic;
    std::unique_ptr<prism::curves::CubicGroups const> cubicGroups;  // what Embree traces of them
    // Not attached anywhere: the triangles of the primvar lookups (Mesh::interpolatePrimvar).
    Mesh primvarTable;
    Material* material = nullptr;

private:
    float segmentU(unsigned piece, float t) const
    {
        return (float(piece % cubic->halves) + t) / float(cubic->halves);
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
