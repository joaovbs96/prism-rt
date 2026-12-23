// Cubic curve segments traced as curves (cubic_curves.h).
#include "scene/cubic_curves.h"
#include "motion/motion.h"

#include "integrator/cpp/hlsl_math.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace prism::curves {

namespace {

#include "integrator/round_cubic.h"

struct Point {
    double v[4] = {0, 0, 0, 0};  // x, y, z, radius
};
Point Mix(double a, Point const& p, double b, Point const& q, double c, Point const& r)
{
    Point out;
    for (int i = 0; i < 4; ++i) out.v[i] = a * p.v[i] + b * q.v[i] + c * r.v[i];
    return out;
}

double Element(BufferView const& view, size_t i, uint32_t c)
{
    const size_t stride = view.strideBytes ? view.strideBytes : view.elementBytes();
    auto const* bytes = static_cast<unsigned char const*>(view.data) + i * stride;
    switch (view.type) {
    case DataType::Float64: { double v; std::memcpy(&v, bytes + 8 * c, 8); return v; }
    case DataType::Int32: { int32_t v; std::memcpy(&v, bytes + 4 * c, 4); return double(v); }
    case DataType::UInt32: { uint32_t v; std::memcpy(&v, bytes + 4 * c, 4); return double(v); }
    default: { float v; std::memcpy(&v, bytes + 4 * c, 4); return double(v); }
    }
}

// The Bezier control points of four control points of `basis`.
std::array<Point, 4> ToBezier(CurvesDesc::Basis basis, Point const* p)
{
    switch (basis) {
    case CurvesDesc::Basis::Bspline:
        return {Mix(1 / 6.0, p[0], 4 / 6.0, p[1], 1 / 6.0, p[2]), Mix(2 / 3.0, p[1], 1 / 3.0, p[2], 0, p[2]),
                Mix(1 / 3.0, p[1], 2 / 3.0, p[2], 0, p[2]), Mix(1 / 6.0, p[1], 4 / 6.0, p[2], 1 / 6.0, p[3])};
    case CurvesDesc::Basis::CatmullRom:
        return {p[1], Mix(-1 / 6.0, p[0], 1.0, p[1], 1 / 6.0, p[2]), Mix(1 / 6.0, p[1], 1.0, p[2], -1 / 6.0, p[3]), p[2]};
    default: return {p[0], p[1], p[2], p[3]};
    }
}

RoundCubic Segment(CubicCurves const& curves, size_t segment)
{
    RoundCubic c;
    std::memcpy(&c, &curves.controls[4 * size_t(curves.segments[segment])], sizeof c);
    return c;
}

// The direction from a to b, null along the one from c to d.
std::array<float, 3> CornerDirection(float const* a, float const* b, float const* c, float const* d)
{
    const float3 e(b[0] - a[0], b[1] - a[1], b[2] - a[2]), f(d[0] - c[0], d[1] - c[1], d[2] - c[2]);
    const float3 n = cross(e, f);
    if (dot(e, f) > 0.0f && dot(n, n) < 1e-6f * dot(e, e) * dot(f, f)) return {0.0f, 0.0f, 0.0f};
    return {e.x, e.y, e.z};
}

void Bounds(RTCBoundsFunctionArguments const* args)
{
    auto const& curves = *static_cast<CubicCurves const*>(args->geometryUserPtr);
    const std::array<float, 6> b = curves.bounds(args->primID);
    *args->bounds_o = {b[0], b[1], b[2], 0.0f, b[3], b[4], b[5], 0.0f};
}

RoundCubicHit Intersect(CubicCurves const& curves, unsigned box, RTCRay const& ray)
{
    const size_t segment = box / curves.boxes;
    const uint32_t part = box % curves.boxes;
    const float3 origin(ray.org_x, ray.org_y, ray.org_z), direction(ray.dir_x, ray.dir_y, ray.dir_z);
    float const* g = &curves.guards[4 * curves.guard(box)];
    if (!roundCubicNear(origin, direction, float4(g[0], g[1], g[2], g[3]), float4(g[4], g[5], g[6], g[7]), ray.tnear,
                        ray.tfar)) {
        RoundCubicHit none{};
        none.t = -1.0f;
        return none;
    }
    const std::array<float, 3> before = curves.directionBefore(segment), after = curves.directionAfter(segment);
    const uint ends = (curves.joinedBefore(segment) ? kRoundCubicBefore : 0u) |
        (curves.joinedAfter(segment) ? kRoundCubicAfter : 0u);
    return roundCubicIntersect(origin, direction, Segment(curves, segment), float(part) / float(curves.boxes),
                               float(part + 1) / float(curves.boxes), curves.capsules, curves.solves, ends,
                               float3(before[0], before[1], before[2]), float3(after[0], after[1], after[2]), ray.tnear,
                               ray.tfar, false);
}

// Whether `ray` meets the box's part of the curve: ends it there and fills `hit`.
template <class Arguments>
bool FindHit(Arguments const& args, RTCRay& ray, RTCHit& hit)
{
    auto const& curves = *static_cast<CubicCurves const*>(args.geometryUserPtr);
    const RoundCubicHit h = Intersect(curves, args.primID, ray);
    if (h.t < 0.0f) return false;
    // The correction may end in another box of the segment.
    const float at = h.u * float(curves.boxes);
    const uint32_t part = std::min(uint32_t(at), curves.boxes - 1);
    ray.tfar = h.t;
    hit.Ng_x = h.ng.x;
    hit.Ng_y = h.ng.y;
    hit.Ng_z = h.ng.z;
    hit.u = at - float(part);
    hit.v = 0.0f;
    hit.primID = args.primID - args.primID % curves.boxes + part;
    hit.geomID = args.geomID;
    hit.instID[0] = args.context->instID[0];
    return true;
}

void Intersected(RTCIntersectFunctionNArguments const* args)
{
    if (args->valid[0] == 0) return;
    auto* rayhit = reinterpret_cast<RTCRayHit*>(args->rayhit);
    FindHit(*args, rayhit->ray, rayhit->hit);
}

void Occluded(RTCOccludedFunctionNArguments const* args)
{
    OccludedByCubic(args, nullptr);
}

} // namespace

void OccludedByCubic(RTCOccludedFunctionNArguments const* args, RTCFilterFunctionN filter)
{
    if (args->valid[0] == 0) return;
    auto* ray = reinterpret_cast<RTCRay*>(args->ray);
    const float end = ray->tfar;
    RTCHit hit{};
    if (!FindHit(*args, *ray, hit)) return;
    int valid = -1;
    const RTCFilterFunctionNArguments found{&valid, args->geometryUserPtr, args->context,
                                            reinterpret_cast<RTCRayN*>(ray), reinterpret_cast<RTCHitN*>(&hit), 1};
    if (filter) filter(&found);
    ray->tfar = valid ? -INFINITY : end;
}

std::array<float, 3> CubicCurves::directionBefore(size_t segment) const
{
    float const* c = &controls[4 * size_t(segments[segment])];
    return joinedBefore(segment) ? CornerDirection(c - 4, c, c, c + 4) : std::array<float, 3>{};
}

std::array<float, 3> CubicCurves::directionAfter(size_t segment) const
{
    float const* c = &controls[4 * size_t(segments[segment]) + 12];
    return joinedAfter(segment) ? CornerDirection(c, c + 4, c - 4, c) : std::array<float, 3>{};
}

std::array<float, 4> CubicCurves::point(size_t segment, float u) const
{
    const float4 p = roundCubicPoint(Segment(*this, segment), u);
    return {p.x, p.y, p.z, std::max(0.0f, p.w)};
}

std::array<float, 4> CubicCurves::derivative(size_t segment, float u) const
{
    const float4 p = roundCubicDerivative(Segment(*this, segment), u);
    return {p.x, p.y, p.z, p.w};
}

std::array<float, 6> CubicBounds(float const* c, uint32_t part, uint32_t parts)
{
    const double begin = double(part) / parts, end = double(part + 1) / parts;
    const double widest = std::max({std::abs(c[3]), std::abs(c[7]), std::abs(c[11]), std::abs(c[15])});
    std::array<float, 6> out;
    for (int axis = 0; axis < 3; ++axis)
        for (int side = 0; side < 2; ++side) {
            // The extremes of position -+ radius, a cubic.
            const double sign = side == 0 ? -1.0 : 1.0;
            double q[4], scale = 0.0;
            for (int j = 0; j < 4; ++j) {
                q[j] = double(c[4 * j + axis]) + sign * std::abs(double(c[4 * j + 3]));
                scale = std::max(scale, std::abs(q[j]));
            }
            const double a1 = 3 * (q[1] - q[0]), a2 = 3 * (q[2] - 2 * q[1] + q[0]), a3 = q[3] - q[0] - 3 * (q[2] - q[1]);
            auto value = [&](double u) { return q[0] + u * (a1 + u * (a2 + u * a3)); };
            double best = sign * std::max(sign * value(begin), sign * value(end));
            auto consider = [&](double u) {
                if (u > begin && u < end) best = sign * std::max(sign * best, sign * value(u));
            };
            const double disc = a2 * a2 - 3 * a3 * a1;
            if (disc >= 0) {
                const double s = -(a2 + (a2 >= 0 ? 1.0 : -1.0) * std::sqrt(disc));
                if (a3 != 0) consider(s / (3 * a3));
                if (s != 0) consider(a1 / s);
            }
            // Padded for the rounding of the intersector's roots.
            out[size_t(axis + 3 * side)] = float(best + sign * (1e-4 * widest + 1e-6 * scale));
        }
    return out;
}

// How far the curve's spheres in box `part` of `parts` reach from the chord
// between the box's ends.
float ChordReach(float const* c, uint32_t part, uint32_t parts)
{
    // A cubic's second derivative is largest at an end; an arc leaves its chord
    // by at most h^2 / 8 of it.
    double axis = 0.0, radius = 0.0, size = 0.0, widest = 0.0;
    for (const double u : {double(part) / parts, double(part + 1) / parts}) {
        double square = 0.0;
        for (int i = 0; i < 4; ++i) {
            const double w = 6 * ((1 - u) * (double(c[8 + i]) - 2.0 * c[4 + i] + c[i]) +
                                  u * (double(c[12 + i]) - 2.0 * c[8 + i] + c[4 + i]));
            const double p = std::abs((1 - u) * (1 - u) * (1 - u) * c[i] + 3 * u * (1 - u) * (1 - u) * c[4 + i] +
                                      3 * u * u * (1 - u) * c[8 + i] + u * u * u * c[12 + i]);
            if (i < 3) square += w * w;
            else radius = std::max(radius, std::abs(w));
            (i < 3 ? size : widest) = std::max(i < 3 ? size : widest, p);
        }
        axis = std::max(axis, std::sqrt(square));
    }
    // Padded as the bounds are.
    return float(1.0001 * widest + (axis + radius) / (8.0 * parts * parts) + 1e-6 * size);
}

RTCGeometry CubicCurves::embreeGeometry(RTCDevice device) const
{
    if (embree) {
        RTCGeometry geometry = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_ROUND_BEZIER_CURVE);
        rtcSetSharedGeometryBuffer(geometry, RTC_BUFFER_TYPE_VERTEX, 0, RTC_FORMAT_FLOAT4, controls.data(), 0,
                                   4 * sizeof(float), controls.size() / 4);
        rtcSetSharedGeometryBuffer(geometry, RTC_BUFFER_TYPE_INDEX, 0, RTC_FORMAT_UINT, segments.data(), 0,
                                   sizeof(uint32_t), segments.size());
        return geometry;
    }
    RTCGeometry geometry = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_USER);
    rtcSetGeometryUserPrimitiveCount(geometry, unsigned(segments.size() * boxes));
    rtcSetGeometryUserData(geometry, const_cast<CubicCurves*>(this));
    rtcSetGeometryBoundsFunction(geometry, Bounds, nullptr);
    rtcSetGeometryIntersectFunction(geometry, Intersected);
    rtcSetGeometryOccludedFunction(geometry, Occluded);
    return geometry;
}

std::shared_ptr<CubicCurves const> ExactCurves(CurvesDesc const& desc, double defaultWidth, RefinedCurves& refined)
{
    char const* value = std::getenv("PRISM_EXACT_CURVES");
    if (!value || !*value) return nullptr;
    CubicCurves settings;
    settings.embree = std::strncmp(value, "embree", 6) == 0;
    if (!settings.embree && std::strncmp(value, "capsules", 8) != 0) return nullptr;
    unsigned boxes = settings.boxes, capsules = settings.capsules, solves = settings.solves;
    if (char const* numbers = std::strchr(value, ',')) std::sscanf(numbers, ",%u,%u,%u", &boxes, &capsules, &solves);
    settings.boxes = settings.embree ? 1u : std::clamp(boxes, 1u, 16u);
    settings.capsules = std::clamp(capsules, 1u, 64u);
    settings.solves = std::min(solves, 32u);
    return MakeCubicCurves(desc, defaultWidth, refined, std::move(settings));
}

std::shared_ptr<CubicCurves const> MakeCubicCurves(CurvesDesc const& desc, double defaultWidth, RefinedCurves& refined,
                                                   CubicCurves settings)
{
    // Curves Refine dropped shift the numbering: those descriptions stay refined.
    if (desc.type == CurvesDesc::Type::Linear || refined.droppedCurves > 0 || refined.pieces.empty()) return nullptr;
    auto out = std::make_shared<CubicCurves>(std::move(settings));
    BufferView const& points = desc.points[motion::NearestIndex(desc.points)].value;
    const bool indexed = !desc.curveIndices.empty();
    const bool hasWidths = !desc.widths.empty();
    const bool varying = hasWidths && desc.widthsInterpolation == Interpolation::Varying;
    auto radius = [&](size_t i) {
        const double r = 0.5 * Element(desc.widths, i, 0);
        return std::isfinite(r) && r > 0.0 ? r : 0.0;
    };

    RefinedCurves ends;  // the refined data at the boxes' ends
    ends.primvars = refined.primvars;
    ends.primvarStride = refined.primvarStride;
    ends.curveLengths = refined.curveLengths;
    ends.curves = refined.curves;
    ends.defaultWidths = refined.defaultWidths;
    ends.normalsIgnored = refined.normalsIgnored;
    ends.warnings = refined.warnings;
    const size_t stride = size_t(refined.primvarStride);
    size_t pointBase = 0, varyingBase = 0, refinedAt = 0;
    const size_t refinedCount = refined.vertices.size() / 4;
    for (size_t c = 0; c < desc.curveVertexCounts.count; ++c) {
        const size_t count = size_t(Element(desc.curveVertexCounts, c, 0));
        CurveLayout layout;
        if (!LayoutCurve(desc.type, desc.basis, desc.wrap, uint32_t(count), &layout)) return nullptr;
        auto control = [&](size_t j) {
            const size_t index = indexed ? size_t(Element(desc.curveIndices, pointBase + j, 0)) : pointBase + j;
            Point p;
            for (uint32_t k = 0; k < 3; ++k) p.v[k] = Element(points, index, k);
            if (!hasWidths) p.v[3] = 0.5 * defaultWidth;
            else if (!varying)
                p.v[3] = radius(desc.widthsInterpolation == Interpolation::Vertex ? index
                                : desc.widthsInterpolation == Interpolation::Uniform ? c : 0);
            return p;
        };
        std::vector<Point> wrapped;
        for (int64_t index : layout.points) {
            if (index >= 0) wrapped.push_back(control(size_t(index)));
            else if (index == CurveLayout::kPhantomFirst) wrapped.push_back(Mix(2, control(0), -1, control(1), 0, Point{}));
            else wrapped.push_back(Mix(2, control(count - 1), -1, control(count - 2), 0, Point{}));
        }
        const uint32_t firstControl = uint32_t(out->controls.size() / 4);
        for (uint32_t s = 0; s < layout.segments; ++s) {
            std::array<Point, 4> bezier = ToBezier(desc.basis, &wrapped[size_t(s) * layout.step]);
            if (varying) {
                const double r0 = radius(varyingBase + s);
                const double r1 = radius(varyingBase + (desc.wrap == CurvesDesc::Wrap::Periodic ? (s + 1) % layout.varyingCount : s + 1));
                for (int j = 0; j < 4; ++j) bezier[size_t(j)].v[3] = r0 + (r1 - r0) * j / 3.0;
            }
            out->segments.push_back(firstControl + 3 * s);
            for (int j = s == 0 ? 0 : 1; j < 4; ++j)
                for (double v : bezier[size_t(j)].v) out->controls.push_back(float(v));
        }
        pointBase += count;
        varyingBase += layout.varyingCount;

        // The curve's refined vertices end where the parameter starts again.
        size_t refinedEnd = refinedAt + 1;
        while (refinedEnd < refinedCount && refined.curveU[refinedEnd] > refined.curveU[refinedEnd - 1]) ++refinedEnd;
        const uint32_t vertices = layout.segments * out->boxes;
        const uint32_t base = uint32_t(ends.curveU.size());
        const size_t firstSegment = out->segments.size() - layout.segments;
        size_t k = refinedAt;
        float reachBefore = 0.0f;
        for (uint32_t i = 0; i <= vertices; ++i) {
            const float curveU = float(i) / float(vertices);
            while (k + 2 < refinedEnd && refined.curveU[k + 1] < curveU) ++k;
            const size_t next = std::min(k + 1, refinedEnd - 1);
            const float span = refined.curveU[next] - refined.curveU[k];
            const float f = span > 0.0f ? std::clamp((curveU - refined.curveU[k]) / span, 0.0f, 1.0f) : 0.0f;
            const uint32_t segment = std::min(i / out->boxes, layout.segments - 1);
            const float u = float(i - segment * out->boxes) / float(out->boxes);
            const std::array<float, 4> p = out->point(firstSegment + segment, u);
            const std::array<float, 4> d = out->derivative(firstSegment + segment, u);
            float const* bezier = &out->controls[4 * size_t(out->segments[firstSegment + segment])];
            const float reach = i < vertices ? ChordReach(bezier, i % out->boxes, out->boxes) : 0.0f;
            out->guards.insert(out->guards.end(), {p[0], p[1], p[2], std::max(reachBefore, reach)});
            reachBefore = reach;
            float3 tangent(d[0], d[1], d[2]);
            float const* t = &refined.tangents[3 * (f < 0.5f ? k : next)];
            tangent = dot(tangent, tangent) > 0.0f ? normalize(tangent) : float3(t[0], t[1], t[2]);
            float const *f0 = &refined.frames[3 * k], *f1 = &refined.frames[3 * next];
            float3 frame = float3(1.0f - f) * float3(f0[0], f0[1], f0[2]) + float3(f) * float3(f1[0], f1[1], f1[2]);
            frame = frame - float3(dot(frame, tangent)) * tangent;
            frame = dot(frame, frame) > 1e-12f ? normalize(frame) : float3(f0[0], f0[1], f0[2]);
            ends.tangents.insert(ends.tangents.end(), {tangent.x, tangent.y, tangent.z});
            ends.frames.insert(ends.frames.end(), {frame.x, frame.y, frame.z});
            ends.curveU.push_back(curveU);
            for (size_t v = 0; v < stride; ++v)
                ends.primvarValues.push_back((1.0f - f) * refined.primvarValues[k * stride + v] +
                                             f * refined.primvarValues[next * stride + v]);
            if (i < vertices) {
                ends.pieces.push_back(base + i);
                ends.pieceCurve.push_back(uint32_t(c));
            }
        }
        refinedAt = refinedEnd;
    }
    if (refinedAt != refinedCount) return nullptr;
    refined = std::move(ends);
    return out;
}

} // namespace prism::curves
